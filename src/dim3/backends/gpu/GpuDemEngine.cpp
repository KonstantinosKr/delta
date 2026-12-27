#ifdef DELTA_ENABLE_GPU

#include "dim3/backends/gpu/GpuDemEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

#include "core/ContactParams.h"
#include "core/data/Structure.h"
#include "dim3/backends/gpu/GpuContactKernels.h"
#include "dim3/contact/detection/convexity.h"
#include "dim3/contact/forces/forces.h"

namespace {

/* Reconstruct unique vertices and triangle indices from a triangle soup. */
void dedupeSoup(const std::vector<iREAL>& xs, const std::vector<iREAL>& ys,
                const std::vector<iREAL>& zs, std::vector<iREAL>& vertices,
                std::vector<int>& triangles, std::vector<int>& firstPoint)
{
	vertices.clear();
	triangles.clear();
	firstPoint.clear();
	const int nt = static_cast<int>(std::min(xs.size(), std::min(ys.size(), zs.size()))) / 3;
	std::map<std::array<iREAL, 3>, int> vertexIds;
	for (int t = 0; t < nt; ++t)
	{
		int tri[3];
		for (int k = 0; k < 3; ++k)
		{
			const int point = 3 * t + k;
			const std::array<iREAL, 3> key = {{xs[point], ys[point], zs[point]}};
			std::map<std::array<iREAL, 3>, int>::iterator it = vertexIds.find(key);
			int id;
			if (it == vertexIds.end())
			{
				id = static_cast<int>(vertices.size() / 3);
				vertexIds.insert(std::make_pair(key, id));
				vertices.push_back(key[0]);
				vertices.push_back(key[1]);
				vertices.push_back(key[2]);
				firstPoint.push_back(point);
			}
			else
			{
				id = it->second;
			}
			tri[k] = id;
		}
		triangles.push_back(tri[0]);
		triangles.push_back(tri[1]);
		triangles.push_back(tri[2]);
	}
}

/* Keep strict convex-hull corners from the boundary vertex list; identical to
 * serial Engine's helper so the device GJK support set matches serial. */
void extremeHullPoints(const std::vector<iREAL>& vertices,
                       const std::vector<int>& triangles,
                       const std::vector<int>& hullVertices,
                       const std::vector<int>& firstPoint,
                       std::vector<int>& out)
{
	out.clear();
	const int nv = static_cast<int>(vertices.size() / 3);
	const int nt = static_cast<int>(triangles.size() / 3);
	if (nv <= 0 || nt <= 0) {return;}
	typedef std::array<iREAL, 3> P3;
	std::vector<std::vector<P3> > incidentNormals(nv);
	for (int t = 0; t < nt; ++t)
	{
		const P3 a = {{vertices[3 * triangles[3 * t]],
		               vertices[3 * triangles[3 * t] + 1],
		               vertices[3 * triangles[3 * t] + 2]}};
		const P3 b = {{vertices[3 * triangles[3 * t + 1]],
		               vertices[3 * triangles[3 * t + 1] + 1],
		               vertices[3 * triangles[3 * t + 1] + 2]}};
		const P3 c = {{vertices[3 * triangles[3 * t + 2]],
		               vertices[3 * triangles[3 * t + 2] + 1],
		               vertices[3 * triangles[3 * t + 2] + 2]}};
		const P3 u = {{b[0] - a[0], b[1] - a[1], b[2] - a[2]}};
		const P3 v = {{c[0] - a[0], c[1] - a[1], c[2] - a[2]}};
		P3 n = {{u[1] * v[2] - u[2] * v[1],
		         u[2] * v[0] - u[0] * v[2],
		         u[0] * v[1] - u[1] * v[0]}};
		const iREAL len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (!(len > 1e-300)) {continue;}
		for (int d = 0; d < 3; ++d) {n[d] /= len;}
		for (int k = 0; k < 3; ++k)
		{
			std::vector<P3>& list = incidentNormals[triangles[3 * t + k]];
			bool duplicate = false;
			for (std::size_t i = 0; i < list.size(); ++i)
			{
				const iREAL dot = list[i][0] * n[0] + list[i][1] * n[1] + list[i][2] * n[2];
				if (dot > 1.0 - 1e-9) {duplicate = true; break;}
			}
			if (!duplicate) {list.push_back(n);}
		}
	}
	for (std::size_t hi = 0; hi < hullVertices.size(); ++hi)
	{
		const int v = hullVertices[hi];
		if (v < 0 || v >= nv) {continue;}
		const std::vector<P3>& ns = incidentNormals[v];
		if (ns.size() < 3) {continue;}
		bool rank3 = false;
		for (std::size_t i = 0; i < ns.size() && !rank3; ++i)
			for (std::size_t j = i + 1; j < ns.size() && !rank3; ++j)
			{
				const P3 cross = {{ns[i][1] * ns[j][2] - ns[i][2] * ns[j][1],
				                   ns[i][2] * ns[j][0] - ns[i][0] * ns[j][2],
				                   ns[i][0] * ns[j][1] - ns[i][1] * ns[j][0]}};
				const iREAL area = cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2];
				if (!(area > 1e-18)) {continue;}
				for (std::size_t k = 0; k < ns.size(); ++k)
				{
					const iREAL triple = cross[0] * ns[k][0] + cross[1] * ns[k][1] + cross[2] * ns[k][2];
					if (std::fabs(triple) > 1e-9) {rank3 = true; break;}
				}
			}
		if (rank3 && v < static_cast<int>(firstPoint.size())) {out.push_back(firstPoint[v]);}
	}
	if (out.empty())
	{
		for (std::size_t i = 0; i < hullVertices.size(); ++i)
		{
			const int v = hullVertices[i];
			if (v >= 0 && v < static_cast<int>(firstPoint.size())) {out.push_back(firstPoint[v]);}
		}
	}
}

delta::gpu::GpuContactParams makeContactParams()
{
	const delta::core::ContactParams& p = delta::contact::forces::params();
	delta::gpu::GpuContactParams out;
	out.kn = p.resolvedNormalStiffness();
	out.damping = p.resolvedDampingRatio();
	out.kt = p.resolvedTangentialStiffness();
	out.muStatic = p.resolvedStaticFriction();
	out.muDynamic = p.resolvedDynamicFriction();
	out.muRolling = p.rollingFriction;
	out.stabilityFraction = p.stabilityFraction;
	out.persistentLaw =
		(p.frictionLaw == delta::core::ContactLaw::PersistentTangentialSpring) ? 1 : 0;
	return out;
}

}  // namespace

namespace delta {
namespace gpu {

GpuDemEngine::GpuDemEngine(
	std::vector<delta::world::structure::Object> particles,
	const std::array<iREAL, 6>& boundary,
	const delta::core::data::Meta::Simulation& meta)
	: _n(0),
	  _pairCount(0),
	  _model(0),
	  _geomCount(0),
	  _contactCapacity(0),
	  _contactCount(0),
	  _contactPairCount(0),
	  _prevCount(0),
	  _configuredDt(meta.dt),
	  _dtCurrent(meta.dt),
	  _maxForce(0.0),
	  _resolveContacts(meta.resolveContacts),
	  _deviceDataActive(false),
	  _boundary(boundary),
	  _gravity({{0.0, 0.0, 0.0}})
{
	using CM = delta::core::data::Meta::CollisionModel;
	if (meta.modelScheme == CM::Sphere) {_model = 0;}
	else if (meta.modelScheme == CM::Convex) {_model = 1;}
	else if (meta.modelScheme == CM::BruteForce) {_model = 2;}
	else
	{
		throw std::invalid_argument(
			"gpu backend supports --collision-model sphere|convex|bruteforce only");
	}

	bool anyMesh = false;
	bool anySphere = false;
	for (std::size_t i = 0; i < particles.size(); ++i)
	{
		if (particles[i].hasMesh()) {anyMesh = true;} else {anySphere = true;}
	}
	if (_model == 0 && anyMesh)
	{
		throw std::invalid_argument(
			"gpu backend with --collision-model sphere is sphere-only: use convex or bruteforce for mesh bodies");
	}
	if (_model != 0 && anyMesh && anySphere)
	{
		throw std::invalid_argument(
			"gpu backend does not yet support mixed sphere/mesh scenes");
	}
	if (meta.gravity)
	{
		_gravity = meta.gravityVector;
	}

	delta::core::data::Structure structure(particles);
	_records = structure.getAll();
	_n = static_cast<int>(_records.size());

	const long long pairCountLL = (static_cast<long long>(_n) * (_n - 1)) / 2;
	if (pairCountLL > std::numeric_limits<int>::max())
	{
		throw std::length_error("gpu backend: particle count exceeds pair index range");
	}
	_pairCount = static_cast<int>(pairCountLL);

	_p.resize(static_cast<std::size_t>(_n));
	_geom.clear();
	for (int i = 0; i < _n; ++i)
	{
		delta::core::data::ParticleRecord& r = _records[static_cast<std::size_t>(i)];
		GpuParticle& p = _p[static_cast<std::size_t>(i)];
		for (int d = 0; d < 3; ++d)
		{
			p.centre[d] = r._centre[d];
			p.com[d] = r._centreOfMass[d];
			p.linear[d] = r._linearVelocity[d];
			p.angular[d] = r._angularVelocity[d];
			p.refAngular[d] = r._refAngularVelocity[d];
		}
		for (int k = 0; k < 9; ++k) {p.orientation[k] = r._orientation[k];}
		p.radius = r.getRad();
		p.diameter = r.getDiameter();
		p.epsilon = r.getEpsilon();
		p.halo = r.getHaloDiameter();
		p.mass = r.getMass();
		p.invMass = (std::isfinite(p.mass) && p.mass > 0.0) ? (1.0 / p.mass) : 0.0;
		const std::array<iREAL, 9> inertia = r.getInertia();
		const std::array<iREAL, 9> inverse = r.getInverse();
		for (int k = 0; k < 9; ++k)
		{
			p.inertia[k] = inertia[k];
			p.invInertia[k] = inverse[k];
		}
		for (int d = 0; d < 3; ++d)
		{
			p.linearNext[d] = p.linear[d];
			p.refAngularNext[d] = p.refAngular[d];
		}
		p.forceMagnitude = 0.0;
		p.wallImpulse = 0.0;
		p.globalId = r.getGlobalParticleID();
		p.friction = r.getIsFriction() ? 1 : 0;
		p.isObstacle = r.getIsObstacle() ? 1 : 0;
		p.isMesh = 0;
		p.isConvex = 0;
		p.triOffset = 0;
		p.triCount = 0;
		p.hullOffset = 0;
		p.hullCount = 0;
		p.windingSign = 1.0;

		if (r.getIsMesh() && r.getNumberOfTriangles() > 0)
		{
			const std::vector<iREAL>& xs =
				(r._refxCoordinates.size() == r._xCoordinates.size()) ? r._refxCoordinates : r._xCoordinates;
			const std::vector<iREAL>& ys =
				(r._refyCoordinates.size() == r._yCoordinates.size()) ? r._refyCoordinates : r._yCoordinates;
			const std::vector<iREAL>& zs =
				(r._refzCoordinates.size() == r._zCoordinates.size()) ? r._refzCoordinates : r._zCoordinates;
			const int nv = static_cast<int>(std::min(xs.size(), std::min(ys.size(), zs.size())));
			p.isMesh = 1;
			p.triOffset = static_cast<int>(_geom.size());
			p.triCount = (nv / 3) * 3;
			for (int j = 0; j < p.triCount; ++j)
			{
				GpuPoint gp;
				gp.p[0] = xs[j] - r._refCentreOfMass[0];
				gp.p[1] = ys[j] - r._refCentreOfMass[1];
				gp.p[2] = zs[j] - r._refCentreOfMass[2];
				_geom.push_back(gp);
			}
			{
				double vol6 = 0.0;
				for (int t = 0; t + 2 < p.triCount; t += 3)
				{
					const GpuPoint& a = _geom[static_cast<std::size_t>(p.triOffset + t)];
					const GpuPoint& b = _geom[static_cast<std::size_t>(p.triOffset + t + 1)];
					const GpuPoint& c = _geom[static_cast<std::size_t>(p.triOffset + t + 2)];
					const double bx = b.p[1]*c.p[2] - b.p[2]*c.p[1];
					const double by = b.p[2]*c.p[0] - b.p[0]*c.p[2];
					const double bz = b.p[0]*c.p[1] - b.p[1]*c.p[0];
					vol6 += a.p[0]*bx + a.p[1]*by + a.p[2]*bz;
				}
				p.windingSign = (std::fabs(vol6) > 1e-18) ? ((vol6 > 0.0) ? 1.0 : -1.0) : 0.0;
			}

			std::vector<iREAL> vertices;
			std::vector<int> triangles;
			std::vector<int> firstPoint;
			dedupeSoup(xs, ys, zs, vertices, triangles, firstPoint);
			const delta::contact::detection::ConvexMeshInfo info =
				delta::contact::detection::classifyConvexMesh(vertices, triangles);
			if (info.convex && !info.degenerate && !info.hullVertices.empty())
			{
				std::vector<int> hullPoints;
				extremeHullPoints(vertices, triangles, info.hullVertices, firstPoint, hullPoints);
				if (!hullPoints.empty())
				{
					p.hullOffset = static_cast<int>(_geom.size());
					for (std::size_t h = 0; h < hullPoints.size(); ++h)
					{
						const int point = hullPoints[h];
						if (point < 0 || point + 2 >= static_cast<int>(xs.size())) {continue;}
						GpuPoint gp;
						gp.p[0] = xs[point] - r._refCentreOfMass[0];
						gp.p[1] = ys[point] - r._refCentreOfMass[1];
						gp.p[2] = zs[point] - r._refCentreOfMass[2];
						_geom.push_back(gp);
					}
					p.hullCount = static_cast<int>(_geom.size()) - p.hullOffset;
					p.isConvex = (p.hullCount >= 3) ? 1 : 0;
				}
			}
		}
	}
	if (_geom.empty())
	{
		GpuPoint dummy;
		dummy.p[0] = dummy.p[1] = dummy.p[2] = 0.0;
		_geom.push_back(dummy);
	}
	_geomCount = static_cast<int>(_geom.size());

	_pairI.reserve(static_cast<std::size_t>(_pairCount));
	_pairJ.reserve(static_cast<std::size_t>(_pairCount));
	for (int i = 0; i < _n; ++i)
		for (int j = i + 1; j < _n; ++j)
		{
			_pairI.push_back(i);
			_pairJ.push_back(j);
		}

	const long long capByPairs =
		static_cast<long long>(_pairCount) * kGpuMaxContactsPerPair;
	const long long denseCap =
		std::max(1024LL, static_cast<long long>(_n) * 64LL);
	const long long capLL = std::min(capByPairs, denseCap);
	_contactCapacity = (_pairCount > 0) ? static_cast<int>(std::max(1LL, capLL)) : 1;

	_offset.assign(static_cast<std::size_t>(_pairCount), 0);
	_pairContactCount.assign(static_cast<std::size_t>(_pairCount), 0);
	_c.resize(static_cast<std::size_t>(_contactCapacity));
	_prev.resize(static_cast<std::size_t>(_contactCapacity));
	_contactGidLow.assign(static_cast<std::size_t>(_contactCapacity), 0);
	_contactGidHigh.assign(static_cast<std::size_t>(_contactCapacity), 0);

	enterDeviceData();
}

GpuDemEngine::~GpuDemEngine()
{
	if (_deviceDataActive) { exitDeviceData(); }
}

void GpuDemEngine::enterDeviceData()
{
	if (_deviceDataActive) {return;}
	GpuParticle* parts = _p.data();
	GpuPoint* geom = _geom.data();
	GpuContact* contacts = _c.data();
	GpuPrevContact* prev = _prev.data();
	int* pairI = _pairI.data();
	int* pairJ = _pairJ.data();
	int* pairContactCount = _pairContactCount.data();
	int* offset = _offset.data();
	int* contactGidLow = _contactGidLow.data();
	int* contactGidHigh = _contactGidHigh.data();

	if (_n > 0)
	{
		#pragma omp target enter data map(tofrom: parts[0:_n])
	}
	#pragma omp target enter data map(to: geom[0:_geomCount])
	if (_pairCount > 0)
	{
		#pragma omp target enter data map(to: pairI[0:_pairCount], pairJ[0:_pairCount], \
			pairContactCount[0:_pairCount], offset[0:_pairCount])
	}
	#pragma omp target enter data map(to: prev[0:_contactCapacity]) \
		map(alloc: contacts[0:_contactCapacity], contactGidLow[0:_contactCapacity], \
			contactGidHigh[0:_contactCapacity])
	_deviceDataActive = true;
}

void GpuDemEngine::exitDeviceData()
{
	if (!_deviceDataActive) {return;}
	GpuParticle* parts = _p.data();
	GpuPoint* geom = _geom.data();
	GpuContact* contacts = _c.data();
	GpuPrevContact* prev = _prev.data();
	int* pairI = _pairI.data();
	int* pairJ = _pairJ.data();
	int* pairContactCount = _pairContactCount.data();
	int* offset = _offset.data();
	int* contactGidLow = _contactGidLow.data();
	int* contactGidHigh = _contactGidHigh.data();

	if (_n > 0)
	{
		#pragma omp target exit data map(from: parts[0:_n])
	}
	#pragma omp target exit data map(delete: geom[0:_geomCount])
	if (_pairCount > 0)
	{
		#pragma omp target exit data map(delete: pairI[0:_pairCount], pairJ[0:_pairCount], \
			pairContactCount[0:_pairCount], offset[0:_pairCount])
	}
	#pragma omp target exit data map(from: prev[0:_contactCapacity]) \
		map(delete: contacts[0:_contactCapacity], contactGidLow[0:_contactCapacity], \
			contactGidHigh[0:_contactCapacity])
	_deviceDataActive = false;
}

void GpuDemEngine::ensureContactCapacity(int needed)
{
	if (needed <= _contactCapacity) {return;}
	exitDeviceData();
	int newCap = (_contactCapacity > 0) ? (_contactCapacity * 2) : 1024;
	while (newCap < needed) {newCap *= 2;}
	_contactCapacity = newCap;
	_c.resize(static_cast<std::size_t>(_contactCapacity));
	_prev.resize(static_cast<std::size_t>(_contactCapacity));
	_contactGidLow.resize(static_cast<std::size_t>(_contactCapacity));
	_contactGidHigh.resize(static_cast<std::size_t>(_contactCapacity));
	enterDeviceData();
}

void GpuDemEngine::step()
{
	if (_n <= 0) {return;}
	if (_configuredDt > 0.0) {_dtCurrent = _configuredDt;}
	if (_resolveContacts) {_contactPairCount = 0;}
	const double dtDetect = _dtCurrent;
	const GpuContactParams prm = makeContactParams();

	GpuParticle* parts = _p.data();
	const GpuPoint* geom = _geom.data();
	GpuContact* contacts = _c.data();
	GpuPrevContact* prev = _prev.data();
	int* pairI = _pairI.data();
	int* pairJ = _pairJ.data();
	int* pairContactCount = _pairContactCount.data();
	int* offset = _offset.data();
	int* contactGidLow = _contactGidLow.data();
	int* contactGidHigh = _contactGidHigh.data();
	const int n = _n;
	const int pairCount = _pairCount;
	const int capacity = _contactCapacity;
	const int geomCount = _geomCount;
	const int model = _model;

	if (_resolveContacts && pairCount > 0)
	{
		/* Pass 1: device narrowphase counts contacts per pair. */
		#pragma omp target parallel for map(present, alloc: parts[0:n], geom[0:geomCount], \
			pairI[0:pairCount], pairJ[0:pairCount], pairContactCount[0:pairCount])
		for (int pidx = 0; pidx < pairCount; ++pidx)
		{
			const int i = pairI[pidx];
			const int j = pairJ[pidx];
			GpuNarrowContact tmp[kGpuMaxContactsPerPair];
			const double epsSum = parts[i].epsilon + parts[j].epsilon;
			pairContactCount[pidx] = device::narrowPhasePair(
				parts[i], parts[j], geom, model, epsSum, tmp, kGpuMaxContactsPerPair);
		}
		#pragma omp target update from(pairContactCount[0:pairCount])
		int totalContacts = 0;
		for (int pidx = 0; pidx < pairCount; ++pidx)
		{
			offset[pidx] = totalContacts;
			totalContacts += pairContactCount[pidx];
		}
		if (totalContacts > capacity)
		{
			ensureContactCapacity(totalContacts);
			contacts = _c.data();
			prev = _prev.data();
			contactGidLow = _contactGidLow.data();
			contactGidHigh = _contactGidHigh.data();
		}
		_contactCount = totalContacts;

		if (totalContacts > 0)
		{
			#pragma omp target update to(offset[0:pairCount])

			/* Pass 2: rerun the deterministic narrowphase and write compact
			 * contact records plus per-contact global-id keys.
			 * shortcut: narrowphase runs twice to avoid a pairCount*K staging
			 * buffer; use staging/device scan if narrowphase dominates. */
			#pragma omp target parallel for map(present, alloc: parts[0:n], geom[0:geomCount], \
				pairI[0:pairCount], pairJ[0:pairCount], offset[0:pairCount], \
				pairContactCount[0:pairCount], contacts[0:capacity], \
				contactGidLow[0:capacity], contactGidHigh[0:capacity])
			for (int pidx = 0; pidx < pairCount; ++pidx)
			{
				const int cnt = pairContactCount[pidx];
				if (cnt <= 0) {continue;}
				const int i = pairI[pidx];
				const int j = pairJ[pidx];
				GpuNarrowContact tmp[kGpuMaxContactsPerPair];
				const double epsSum = parts[i].epsilon + parts[j].epsilon;
				const int got = device::narrowPhasePair(
					parts[i], parts[j], geom, model, epsSum, tmp, kGpuMaxContactsPerPair);
				const int slot = offset[pidx];
				const int writeCount = got < cnt ? got : cnt;
				for (int k = 0; k < writeCount; ++k)
				{
					GpuContact& c = contacts[slot + k];
					c.pairIndex = pidx;
					for (int d = 0; d < 3; ++d)
					{
						c.point[d] = 0.5 * (tmp[k].P[d] + tmp[k].Q[d]);
						c.normal[d] = tmp[k].normal[d];
						c.t1[d] = (d == 0) ? 1.0 : 0.0;
						c.t2[d] = (d == 1) ? 1.0 : 0.0;
					}
					c.depth = tmp[k].depth;
					c.friction = (parts[i].friction && parts[j].friction) ? 1 : 0;
					c.featureTypeA = tmp[k].featureTypeA;
					c.featureIndexA = tmp[k].featureIndexA;
					c.triangleA = tmp[k].triangleA;
					c.featureTypeB = tmp[k].featureTypeB;
					c.featureIndexB = tmp[k].featureIndexB;
					c.triangleB = tmp[k].triangleB;
					c.manifoldCount = (tmp[k].manifoldCount > 0) ? tmp[k].manifoldCount : 1;
					c.xi0 = 0.0;
					c.xi1 = 0.0;
					c.normalForce = 0.0;
					c.slipping = 0;
					contactGidLow[slot + k] =
						(parts[i].globalId < parts[j].globalId) ? parts[i].globalId : parts[j].globalId;
					contactGidHigh[slot + k] =
						(parts[i].globalId < parts[j].globalId) ? parts[j].globalId : parts[i].globalId;
				}
			}

			/* Explicit stability cap over active contacts, matching Engine. */
			double dtBound = std::numeric_limits<double>::infinity();
			if (prm.kn > 0.0 && prm.stabilityFraction > 0.0)
			{
				#pragma omp target parallel for map(tofrom: dtBound) \
					map(present, alloc: parts[0:n], pairI[0:pairCount], pairJ[0:pairCount], \
						contacts[0:capacity]) reduction(min: dtBound)
				for (int k = 0; k < totalContacts; ++k)
				{
					const int pidx = contacts[k].pairIndex;
					const int i = pairI[pidx];
					const int j = pairJ[pidx];
					const double invA = parts[i].invMass;
					const double invB = parts[j].invMass;
					const double invSum = invA + invB;
					if (!(invSum > 0.0)) {continue;}
					const double mEff = 1.0 / invSum;
					const double localBound =
						prm.stabilityFraction * std::sqrt(mEff / prm.kn);
					if (std::isfinite(localBound) && localBound < dtBound)
					{
						dtBound = localBound;
					}
				}
			}
			double dt = dtDetect;
			if (std::isfinite(dtBound) && dtBound > 0.0 && dtBound < dt)
			{
				dt = dtBound;
			}
			_dtCurrent = dt;

			const int prevCount = _prevCount;
			#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
				pairJ[0:pairCount], offset[0:pairCount], pairContactCount[0:pairCount], \
				contacts[0:capacity], prev[0:capacity])
			for (int pidx = 0; pidx < pairCount; ++pidx)
			{
				const int cnt = pairContactCount[pidx];
				if (cnt <= 0) {continue;}
				const int start = offset[pidx];
				const int i = pairI[pidx];
				const int j = pairJ[pidx];
				int prevStart = 0;
				int prevEnd = 0;
				if (prevCount > 0)
				{
					int lo = 0, hi = prevCount;
					while (lo < hi)
					{
						const int mid = (lo + hi) / 2;
						if (prev[mid].pairIndex < pidx) {lo = mid + 1;}
						else {hi = mid;}
					}
					prevStart = lo;
					prevEnd = prevStart;
					while (prevEnd < prevCount && prev[prevEnd].pairIndex == pidx)
						prevEnd++;
				}
				int consumed[kGpuMaxContactsPerPair];
				for (int k = 0; k < kGpuMaxContactsPerPair; ++k) {consumed[k] = 0;}

				const double scale = (parts[i].halo > parts[j].halo) ? parts[i].halo : parts[j].halo;
				double base = 0.05 * scale;
				if (!(base > 1e-6)) {base = 1e-6;}
				double motion = 0.0;
				if (dtDetect > 0.0)
				{
					const double sa = std::sqrt(device::dot3(parts[i].linear, parts[i].linear));
					const double sb = std::sqrt(device::dot3(parts[j].linear, parts[j].linear));
					const double saW = std::sqrt(device::dot3(parts[i].angular, parts[i].angular));
					const double sbW = std::sqrt(device::dot3(parts[j].angular, parts[j].angular));
					const double surfaceMotion =
						((sa > sb) ? sa : sb) + 0.5 * scale * (saW + sbW);
					motion = surfaceMotion * dtDetect;
				}
				const double threshold = base + 2.0 * motion;

				for (int kk = 0; kk < cnt; ++kk)
				{
					GpuContact& ct = contacts[start + kk];
					const bool swapped = (parts[i].globalId > parts[j].globalId) ||
						(parts[i].globalId == parts[j].globalId && i > j);
					const int localLow = swapped ? j : i;
					const int localHigh = swapped ? i : j;

					double nRaw[3];
					for (int d = 0; d < 3; ++d)
						nRaw[d] = swapped ? -ct.normal[d] : ct.normal[d];
					double unitN[3];
					device::normalize3(nRaw, unitN);

					int best = -1;
					double bestDist = threshold;
					if (prevEnd > prevStart)
					{
						for (int p = prevStart; p < prevEnd; ++p)
						{
							const int slot = p - prevStart;
							if (slot < 0 || slot >= kGpuMaxContactsPerPair || consumed[slot]) {continue;}
							const GpuPrevContact& pc = prev[p];
							if (pc.featureTypeA != ct.featureTypeA ||
							    pc.featureIndexA != ct.featureIndexA ||
							    pc.triangleA != ct.triangleA ||
							    pc.featureTypeB != ct.featureTypeB ||
							    pc.featureIndexB != ct.featureIndexB ||
							    pc.triangleB != ct.triangleB) {continue;}
							const double nd = device::dot3(pc.canonicalNormal, unitN);
							if (!(nd > 0.0)) {continue;}
							const double ddx = pc.point[0] - ct.point[0];
							const double ddy = pc.point[1] - ct.point[1];
							const double ddz = pc.point[2] - ct.point[2];
							const double dist = std::sqrt(ddx*ddx + ddy*ddy + ddz*ddz);
							if (dist <= bestDist)
							{
								bestDist = dist;
								best = p;
							}
						}
					}

					double xi0 = 0.0, xi1 = 0.0;
					double oldT1[3] = {1.0, 0.0, 0.0};
					double oldT2[3] = {0.0, 1.0, 0.0};
					double oldNF = 0.0;
					int oldSlipping = 0;
					bool oldActive = false;
					if (best >= 0)
					{
						const GpuPrevContact& pc = prev[best];
						consumed[best - prevStart] = 1;
						xi0 = pc.xi0;
						xi1 = pc.xi1;
						for (int d = 0; d < 3; ++d)
						{
							oldT1[d] = pc.t1[d];
							oldT2[d] = pc.t2[d];
						}
						oldNF = pc.normalForce;
						oldSlipping = pc.slipping ? 1 : 0;
						oldActive = (pc.active != 0);
					}
					if (!oldActive)
					{
						xi0 = 0.0;
						xi1 = 0.0;
						oldNF = 0.0;
						oldSlipping = 0;
						device::tangentBasis(unitN, oldT1, oldT2);
					}

					const GpuParticle& low = parts[localLow];
					const GpuParticle& high = parts[localHigh];
					double rA[3] = {ct.point[0] - low.com[0],
					                ct.point[1] - low.com[1],
					                ct.point[2] - low.com[2]};
					double rB[3] = {ct.point[0] - high.com[0],
					                ct.point[1] - high.com[1],
					                ct.point[2] - high.com[2]};
					double wA[3], wB[3];
					device::cross3(low.angular, rA, wA);
					device::cross3(high.angular, rB, wB);
					double vA[3] = {wA[0] + low.linear[0],
					                wA[1] + low.linear[1],
					                wA[2] + low.linear[2]};
					double vB[3] = {wB[0] + high.linear[0],
					                wB[1] + high.linear[1],
					                wB[2] + high.linear[2]};
					double vij[3] = {vB[0] - vA[0],
					                 vB[1] - vA[1],
					                 vB[2] - vA[2]};
					const double closing = device::dot3(vij, unitN);
					const double ma = device::reducedMassOf(low.mass, high.mass);
					const int manifoldCount = (ct.manifoldCount > 0) ? ct.manifoldCount : 1;
					const double fn = device::normalForce(ct.depth, ma, closing, prm, manifoldCount);

					double t1[3], t2[3];
					device::tangentBasis(unitN, t1, t2);

					double oldWorld[3] = {0.0, 0.0, 0.0};
					if (oldActive)
					{
						for (int d = 0; d < 3; ++d)
							oldWorld[d] = xi0 * oldT1[d] + xi1 * oldT2[d];
					}
					double nxi0 = device::dot3(oldWorld, t1);
					double nxi1 = device::dot3(oldWorld, t2);

					double vrel[3] = {vA[0] - vB[0],
					                  vA[1] - vB[1],
					                  vA[2] - vB[2]};
					const double vn = device::dot3(vrel, unitN);
					double vt[3] = {vrel[0] - unitN[0] * vn,
					                vrel[1] - unitN[1] * vn,
					                vrel[2] - unitN[2] * vn};
					nxi0 += device::dot3(vt, t1) * dt;
					nxi1 += device::dot3(vt, t2) * dt;

					const double kt = prm.kt / static_cast<double>(manifoldCount);
					const double muStatic = (ct.friction != 0) ? prm.muStatic : 0.0;
					const double muDynamic = (ct.friction != 0) ? prm.muDynamic : 0.0;
					const double mag = std::sqrt(nxi0 * nxi0 + nxi1 * nxi1);
					int slipping = oldSlipping;
					double cap = 0.0;
					if (kt > 0.0)
					{
						if (!slipping)
						{
							const double staticCap = (muStatic * fn) / kt;
							if (mag > staticCap) {slipping = 1;}
							else {cap = staticCap;}
						}
						if (slipping)
						{
							const double dynamicCap = (muDynamic * fn) / kt;
							if (mag <= dynamicCap)
							{
								slipping = 0;
								cap = (muStatic * fn) / kt;
							}
							else
							{
								cap = dynamicCap;
							}
						}
					}
					if (mag > cap && mag > 0.0)
					{
						const double sc = cap / mag;
						nxi0 *= sc;
						nxi1 *= sc;
					}

					ct.xi0 = nxi0;
					ct.xi1 = nxi1;
					for (int d = 0; d < 3; ++d)
					{
						ct.t1[d] = t1[d];
						ct.t2[d] = t2[d];
					}
					ct.normalForce = fn;
					ct.slipping = slipping;
				}
			}

			/* Stage this step's contacts as next step's previous cache. */
			#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
				pairJ[0:pairCount], contacts[0:capacity], prev[0:capacity])
			for (int k = 0; k < totalContacts; ++k)
			{
				const GpuContact& ct = contacts[k];
				const int pidx = ct.pairIndex;
				const int i = pairI[pidx];
				const int j = pairJ[pidx];
				const bool swapped = (parts[i].globalId > parts[j].globalId) ||
					(parts[i].globalId == parts[j].globalId && i > j);
				double nRaw[3];
				for (int d = 0; d < 3; ++d)
					nRaw[d] = swapped ? -ct.normal[d] : ct.normal[d];
				double unitN[3];
				device::normalize3(nRaw, unitN);
				GpuPrevContact& pc = prev[k];
				pc.pairIndex = pidx;
				for (int d = 0; d < 3; ++d)
				{
					pc.point[d] = ct.point[d];
					pc.canonicalNormal[d] = unitN[d];
					pc.t1[d] = ct.t1[d];
					pc.t2[d] = ct.t2[d];
				}
				pc.featureTypeA = ct.featureTypeA;
				pc.featureIndexA = ct.featureIndexA;
				pc.triangleA = ct.triangleA;
				pc.featureTypeB = ct.featureTypeB;
				pc.featureIndexB = ct.featureIndexB;
				pc.triangleB = ct.triangleB;
				pc.xi0 = ct.xi0;
				pc.xi1 = ct.xi1;
				pc.normalForce = ct.normalForce;
				pc.slipping = ct.slipping;
				pc.active = 1;
			}
			_prevCount = totalContacts;
			#pragma omp target update from(contactGidLow[0:totalContacts])
			#pragma omp target update from(contactGidHigh[0:totalContacts])
			std::set<std::pair<int, int> > uniquePairs;
			for (int k = 0; k < totalContacts; ++k)
			{
				uniquePairs.insert(std::make_pair(
					_contactGidLow[static_cast<std::size_t>(k)],
					_contactGidHigh[static_cast<std::size_t>(k)]));
			}
			_contactPairCount = static_cast<int>(uniquePairs.size());
		}
		else
		{
			_prevCount = 0;
			_contactPairCount = 0;
			_contactCount = 0;
		}
	}
	else if (_resolveContacts)
	{
		_prevCount = 0;
		_contactPairCount = 0;
		_contactCount = 0;
	}

	const double dt = _dtCurrent;
	if (_resolveContacts && _contactCount > 0)
	{
		#pragma omp target parallel for map(present, alloc: parts[0:n], \
			offset[0:pairCount], pairContactCount[0:pairCount], contacts[0:capacity])
		for (int pidx = 0; pidx < n; ++pidx)
		{
			double force[3] = {0.0, 0.0, 0.0};
			double torque[3] = {0.0, 0.0, 0.0};
			bool hadContact = false;

			for (int q = 0; q < n; ++q)
			{
				if (q == pidx) {continue;}
				const int i = (pidx < q) ? pidx : q;
				const int j = (pidx < q) ? q : pidx;
				const long long pairIdxLL =
					static_cast<long long>(i) * n -
					(static_cast<long long>(i) * (i + 1)) / 2 +
					(j - i - 1);
				const int pairIdx = static_cast<int>(pairIdxLL);
				const int cnt = pairContactCount[pairIdx];
				if (cnt <= 0) {continue;}
				const int start = offset[pairIdx];
				hadContact = true;
				const GpuParticle& self = parts[pidx];
				const GpuParticle& partner = parts[q];

				const bool pIsI = (pidx == i);
				const bool swapped = (parts[i].globalId > parts[j].globalId) ||
					(parts[i].globalId == parts[j].globalId && i > j);
				const int signForI = swapped ? -1 : 1;
				const int canonicalSign = pIsI ? signForI : -signForI;

				for (int kk = 0; kk < cnt; ++kk)
				{
					const GpuContact& ct = contacts[start + kk];
					double cpNormal[3];
					for (int d = 0; d < 3; ++d)
						cpNormal[d] = pIsI ? ct.normal[d] : -ct.normal[d];

					double z[3] = {ct.point[0] - self.com[0],
					               ct.point[1] - self.com[1],
					               ct.point[2] - self.com[2]};
					double vi[3] = {
						self.angular[1]*z[2] - self.angular[2]*z[1] + self.linear[0],
						self.angular[2]*z[0] - self.angular[0]*z[2] + self.linear[1],
						self.angular[0]*z[1] - self.angular[1]*z[0] + self.linear[2]};
					double zp[3] = {ct.point[0] - partner.com[0],
					                ct.point[1] - partner.com[1],
					                ct.point[2] - partner.com[2]};
					double vj[3] = {
						partner.angular[1]*zp[2] - partner.angular[2]*zp[1] + partner.linear[0],
						partner.angular[2]*zp[0] - partner.angular[0]*zp[2] + partner.linear[1],
						partner.angular[0]*zp[1] - partner.angular[1]*zp[0] + partner.linear[2]};
					double vij[3] = {vj[0] - vi[0], vj[1] - vi[1], vj[2] - vi[2]};

					const double ma = device::reducedMassOf(self.mass, partner.mass);
					const double velocity = device::dot3(vij, cpNormal);
					const int manifoldCount = (ct.manifoldCount > 0) ? ct.manifoldCount : 1;
					const double forc = device::normalForce(ct.depth, ma, velocity, prm, manifoldCount);
					double f[3] = {forc*cpNormal[0], forc*cpNormal[1], forc*cpNormal[2]};
					double friction[3] = {0.0, 0.0, 0.0};

					if (ct.friction)
					{
						if (prm.persistentLaw)
						{
							const double kt = prm.kt / static_cast<double>(manifoldCount);
							const double mu = (ct.slipping != 0) ? prm.muDynamic : prm.muStatic;
							double xiWorld[3];
							for (int d = 0; d < 3; ++d)
								xiWorld[d] = ct.xi0 * ct.t1[d] + ct.xi1 * ct.t2[d];
							const double sign = (canonicalSign < 0) ? -1.0 : 1.0;
							for (int d = 0; d < 3; ++d)
								friction[d] = -sign * kt * xiWorld[d];
							const double cap = mu * ((forc > 0.0) ? forc : 0.0);
							const double mag = std::sqrt(friction[0]*friction[0] +
								friction[1]*friction[1] + friction[2]*friction[2]);
							if (mag > cap && mag > 0.0)
							{
								const double sc = cap / mag;
								for (int d = 0; d < 3; ++d) {friction[d] *= sc;}
							}
						}
						else
						{
							double vAB[3] = {vi[0] - vj[0], vi[1] - vj[1], vi[2] - vj[2]};
							const double vn = device::dot3(vAB, cpNormal);
							double vt[3] = {vAB[0] - cpNormal[0]*vn,
							                vAB[1] - cpNormal[1]*vn,
							                vAB[2] - cpNormal[2]*vn};
							const double mu = prm.muDynamic;
							const double fn = (forc > 0.0) ? forc : 0.0;
							const double cap = mu * fn;
							for (int d = 0; d < 3; ++d)
								friction[d] = -vt[d] * mu * fn;
							const double mag = std::sqrt(friction[0]*friction[0] +
								friction[1]*friction[1] + friction[2]*friction[2]);
							if (mag > cap && mag > 0.0)
							{
								const double sc = cap / mag;
								for (int d = 0; d < 3; ++d) {friction[d] *= sc;}
							}
						}
					}

					force[0] += f[0] + friction[0];
					force[1] += f[1] + friction[1];
					force[2] += f[2] + friction[2];

					double arm[3] = {ct.point[0] - self.com[0],
					                 ct.point[1] - self.com[1],
					                 ct.point[2] - self.com[2]};
					torque[0] += arm[1]*(f[2] + friction[2]) - arm[2]*(f[1] + friction[1]);
					torque[1] += arm[2]*(f[0] + friction[0]) - arm[0]*(f[2] + friction[2]);
					torque[2] += arm[0]*(f[1] + friction[1]) - arm[1]*(f[0] + friction[0]);

					if (model == 0 && prm.muRolling > 0.0 && forc > 0.0 && !self.isMesh && !partner.isMesh)
					{
						double wRel[3] = {self.angular[0] - partner.angular[0],
						                  self.angular[1] - partner.angular[1],
						                  self.angular[2] - partner.angular[2]};
						const double w = std::sqrt(wRel[0]*wRel[0] +
							wRel[1]*wRel[1] + wRel[2]*wRel[2]);
						if (w > 1e-30)
						{
							const double radius = std::sqrt(arm[0]*arm[0] +
								arm[1]*arm[1] + arm[2]*arm[2]);
							const double tauRoll = prm.muRolling * radius * forc;
							for (int d = 0; d < 3; ++d)
								torque[d] -= (wRel[d] / w) * tauRoll;
						}
					}
				}
			}

			const double magnitude = std::sqrt(force[0]*force[0] +
				force[1]*force[1] + force[2]*force[2]);
			GpuParticle& me = parts[pidx];
			me.forceMagnitude = magnitude;
			if (!me.isObstacle && hadContact)
			{
				me.linearNext[0] = me.linear[0] + dt * (force[0] / me.mass);
				me.linearNext[1] = me.linear[1] + dt * (force[1] / me.mass);
				me.linearNext[2] = me.linear[2] + dt * (force[2] / me.mass);
				for (int d = 0; d < 3; ++d)
					me.refAngularNext[d] = me.refAngular[d];
				device::updateAngular(me.refAngularNext, me.orientation,
					me.inertia, me.invInertia, torque, dt);
			}
			else
			{
				for (int d = 0; d < 3; ++d)
				{
					me.linearNext[d] = me.linear[d];
					me.refAngularNext[d] = me.refAngular[d];
				}
			}
		}
	}
	else
	{
		#pragma omp target parallel for map(present, alloc: parts[0:n])
		for (int pidx = 0; pidx < n; ++pidx)
		{
			GpuParticle& me = parts[pidx];
			me.forceMagnitude = 0.0;
			for (int d = 0; d < 3; ++d)
			{
				me.linearNext[d] = me.linear[d];
				me.refAngularNext[d] = me.refAngular[d];
			}
		}
	}

	/* Position, boundary-wall response, orientation update. */
	const double gx = _gravity[0], gy = _gravity[1], gz = _gravity[2];
	const double bx0 = _boundary[0], by0 = _boundary[1], bz0 = _boundary[2];
	const double bx1 = _boundary[3], by1 = _boundary[4], bz1 = _boundary[5];
	#pragma omp target parallel for map(present, alloc: parts[0:n])
	for (int pidx = 0; pidx < n; ++pidx)
	{
		GpuParticle& me = parts[pidx];
		me.wallImpulse = 0.0;
		if (me.isObstacle) {continue;}

		const double vx0 = me.linearNext[0] + dt * gx;
		const double vy0 = me.linearNext[1] + dt * gy;
		const double vz0 = me.linearNext[2] + dt * gz;
		me.linear[0] = vx0;
		me.linear[1] = vy0;
		me.linear[2] = vz0;

		me.centre[0] += dt * vx0;
		me.centre[1] += dt * vy0;
		me.centre[2] += dt * vz0;
		me.com[0] += dt * vx0;
		me.com[1] += dt * vy0;
		me.com[2] += dt * vz0;

		const double lo[3] = {bx0, by0, bz0};
		const double hi[3] = {bx1, by1, bz1};
		const double grav[3] = {gx, gy, gz};
		for (int axis = 0; axis < 3; ++axis)
		{
			if (!(hi[axis] > lo[axis])) {continue;}
			const double halfExtent = 0.5 * (hi[axis] - lo[axis]);
			const double rr = (me.radius < halfExtent) ? me.radius : halfExtent;
			const double wallRestSpeed =
				std::fmax(1e-3, 2.0 * std::fabs(grav[axis]) * dt);
			if (me.centre[axis] - rr < lo[axis])
			{
				const double target = lo[axis] + rr;
				const double shift = target - me.centre[axis];
				me.centre[axis] = target;
				me.com[axis] += shift;
				if (me.linear[axis] < 0.0)
				{
					const double vIn = me.linear[axis];
					if (-vIn <= wallRestSpeed)
					{
						me.linear[axis] = 0.0;
					}
					else
					{
						const double impulse =
							me.mass * 1.5 * (-vIn) / dt;
						me.linear[axis] = -0.5 * vIn;
						if (impulse > me.wallImpulse) {me.wallImpulse = impulse;}
						for (int k = 0; k < 3; ++k)
							if (k != axis) {me.linear[k] *= 0.9;}
					}
				}
			}
			else if (me.centre[axis] + rr > hi[axis])
			{
				const double target = hi[axis] - rr;
				const double shift = target - me.centre[axis];
				me.centre[axis] = target;
				me.com[axis] += shift;
				if (me.linear[axis] > 0.0)
				{
					const double vIn = me.linear[axis];
					if (vIn <= wallRestSpeed)
					{
						me.linear[axis] = 0.0;
					}
					else
					{
						const double impulse =
							me.mass * 1.5 * vIn / dt;
						me.linear[axis] = -0.5 * vIn;
						if (impulse > me.wallImpulse) {me.wallImpulse = impulse;}
						for (int k = 0; k < 3; ++k)
							if (k != axis) {me.linear[k] *= 0.9;}
					}
				}
			}
		}

		for (int d = 0; d < 3; ++d) {me.refAngular[d] = me.refAngularNext[d];}
		const bool hasAngular = (me.refAngular[0] != 0.0) ||
			(me.refAngular[1] != 0.0) || (me.refAngular[2] != 0.0);
		if (hasAngular)
		{
			device::updateRotationMatrix(me.refAngular, me.orientation,
				me.angular, dt);
		}
	}

	double maxF = 0.0;
	#pragma omp target parallel for map(tofrom: maxF) map(present, alloc: parts[0:n]) \
		reduction(max: maxF)
	for (int pidx = 0; pidx < n; ++pidx)
	{
		if (parts[pidx].forceMagnitude > maxF) {maxF = parts[pidx].forceMagnitude;}
		if (parts[pidx].wallImpulse > maxF) {maxF = parts[pidx].wallImpulse;}
	}
	_maxForce = maxF;
}

std::vector<delta::core::data::ParticleRecord>& GpuDemEngine::getParticleRecords()
{
	if (_n > 0)
	{
		GpuParticle* parts = _p.data();
		#pragma omp target update from(parts[0:_n])
		for (int i = 0; i < _n; ++i)
		{
			const GpuParticle& p = _p[static_cast<std::size_t>(i)];
			delta::core::data::ParticleRecord& r = _records[static_cast<std::size_t>(i)];
			for (int d = 0; d < 3; ++d)
			{
				r._centre[d] = p.centre[d];
				r._centreOfMass[d] = p.com[d];
				r._linearVelocity[d] = p.linear[d];
				r._angularVelocity[d] = p.angular[d];
				r._refAngularVelocity[d] = p.refAngular[d];
			}
			for (int k = 0; k < 9; ++k) {r._orientation[k] = p.orientation[k];}
			if (p.isMesh && p.triCount > 0 &&
			    r._xCoordinates.size() >= static_cast<std::size_t>(p.triCount) &&
			    r._yCoordinates.size() >= static_cast<std::size_t>(p.triCount) &&
			    r._zCoordinates.size() >= static_cast<std::size_t>(p.triCount))
			{
				for (int j = 0; j < p.triCount; ++j)
				{
					device::V3 w;
					device::localToWorld(p, _geom[static_cast<std::size_t>(p.triOffset + j)], w);
					r._xCoordinates[static_cast<std::size_t>(j)] = w.v[0];
					r._yCoordinates[static_cast<std::size_t>(j)] = w.v[1];
					r._zCoordinates[static_cast<std::size_t>(j)] = w.v[2];
				}
			}
		}
	}
	return _records;
}

}  // namespace gpu
}  // namespace delta

#endif  // DELTA_ENABLE_GPU
