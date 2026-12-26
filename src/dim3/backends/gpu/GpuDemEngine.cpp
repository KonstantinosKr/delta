#ifdef DELTA_ENABLE_GPU

#include "dim3/backends/gpu/GpuDemEngine.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

#include "core/ContactParams.h"
#include "core/data/Structure.h"
#include "dim3/contact/forces/forces.h"

namespace {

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
	if (meta.modelScheme != delta::core::data::Meta::CollisionModel::Sphere)
	{
		throw std::invalid_argument(
			"gpu backend supports --collision-model sphere only");
	}
	for (std::size_t i = 0; i < particles.size(); ++i)
	{
		if (particles[i].hasMesh() || particles[i].getNumberOfTriangles() != 0)
		{
			throw std::invalid_argument(
				"gpu backend is sphere-only: mesh/obstacle triangle bodies are not supported");
		}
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
		throw std::length_error("gpu backend: sphere count exceeds pair index range");
	}
	_pairCount = static_cast<int>(pairCountLL);

	_p.resize(static_cast<std::size_t>(_n));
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
		for (int k = 0; k < 9; ++k) { p.orientation[k] = r._orientation[k]; }
		p.radius = r.getRad();
		p.diameter = r.getDiameter();
		p.epsilon = r.getEpsilon();
		p.halo = r.getHaloDiameter();
		p.mass = r.getMass();
		p.invMass = (std::isfinite(p.mass) && p.mass > 0.0) ? (1.0 / p.mass) : 0.0;
		const std::array<iREAL, 9> inertia = r.getInertia();
		const std::array<iREAL, 9> inverse = r.getInverse();
		p.inertia = inertia[0];
		p.invInertia = inverse[0];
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
	}

	_pairI.reserve(static_cast<std::size_t>(_pairCount));
	_pairJ.reserve(static_cast<std::size_t>(_pairCount));
	for (int i = 0; i < _n; ++i)
		for (int j = i + 1; j < _n; ++j)
		{
			_pairI.push_back(i);
			_pairJ.push_back(j);
		}

	_contactCapacity = 1024;
	const long long denseCap = static_cast<long long>(_n) * 64;
	if (denseCap > _contactCapacity)
	{
		_contactCapacity = (_pairCount < denseCap) ? _pairCount : static_cast<int>(denseCap);
	}
	if (_contactCapacity < 1) { _contactCapacity = 1; }

	_flag.assign(static_cast<std::size_t>(_pairCount), 0);
	_offset.assign(static_cast<std::size_t>(_pairCount), 0);
	_contactByPair.assign(static_cast<std::size_t>(_pairCount), -1);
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
	if (_deviceDataActive) { return; }
	GpuParticle* parts = _p.data();
	GpuContact* contacts = _c.data();
	GpuPrevContact* prev = _prev.data();
	int* pairI = _pairI.data();
	int* pairJ = _pairJ.data();
	unsigned char* flag = _flag.data();
	int* offset = _offset.data();
	int* contactByPair = _contactByPair.data();
	int* contactGidLow = _contactGidLow.data();
	int* contactGidHigh = _contactGidHigh.data();

	if (_n > 0)
	{
		#pragma omp target enter data map(tofrom: parts[0:_n])
	}
	if (_pairCount > 0)
	{
		#pragma omp target enter data map(to: pairI[0:_pairCount], pairJ[0:_pairCount]) \
			map(alloc: flag[0:_pairCount], offset[0:_pairCount], contactByPair[0:_pairCount])
	}
	#pragma omp target enter data map(alloc: contacts[0:_contactCapacity], prev[0:_contactCapacity], \
		contactGidLow[0:_contactCapacity], contactGidHigh[0:_contactCapacity])
	_deviceDataActive = true;
}

void GpuDemEngine::exitDeviceData()
{
	GpuParticle* parts = _p.data();
	GpuContact* contacts = _c.data();
	GpuPrevContact* prev = _prev.data();
	int* pairI = _pairI.data();
	int* pairJ = _pairJ.data();
	unsigned char* flag = _flag.data();
	int* offset = _offset.data();
	int* contactByPair = _contactByPair.data();
	int* contactGidLow = _contactGidLow.data();
	int* contactGidHigh = _contactGidHigh.data();

	if (_n > 0)
	{
		#pragma omp target exit data map(from: parts[0:_n])
	}
	if (_pairCount > 0)
	{
		#pragma omp target exit data map(delete: pairI[0:_pairCount], pairJ[0:_pairCount], \
			flag[0:_pairCount], offset[0:_pairCount], contactByPair[0:_pairCount])
	}
	#pragma omp target exit data map(delete: contacts[0:_contactCapacity], prev[0:_contactCapacity], \
		contactGidLow[0:_contactCapacity], contactGidHigh[0:_contactCapacity])
	_deviceDataActive = false;
}

void GpuDemEngine::step()
{
	if (_n <= 0) { return; }
	if (_configuredDt > 0.0) { _dtCurrent = _configuredDt; }
	if (_resolveContacts) { _contactPairCount = 0; }
	const double dtDetect = _dtCurrent;
	const GpuContactParams prm = makeContactParams();

	GpuParticle* parts = _p.data();
	GpuContact* contacts = _c.data();
	GpuPrevContact* prev = _prev.data();
	int* pairI = _pairI.data();
	int* pairJ = _pairJ.data();
	unsigned char* flag = _flag.data();
	int* offset = _offset.data();
	int* contactByPair = _contactByPair.data();
	int* contactGidLow = _contactGidLow.data();
	int* contactGidHigh = _contactGidHigh.data();
	const int n = _n;
	const int pairCount = _pairCount;
	const int capacity = _contactCapacity;

	if (_resolveContacts && pairCount > 0)
	{
		/* Pass 1: device broadphase (halo sphere overlap) + sphere narrowphase
		 * acceptance writes one flag per unordered pair; the compact contact
		 * order is then the deterministic pair order. */
		#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
			pairJ[0:pairCount], flag[0:pairCount], contactByPair[0:pairCount])
		for (int pidx = 0; pidx < pairCount; ++pidx)
		{
			const int i = pairI[pidx];
			const int j = pairJ[pidx];
			flag[pidx] = 0;
			contactByPair[pidx] = -1;
			const GpuParticle& a = parts[i];
			const GpuParticle& b = parts[j];

			const double reach = 0.5 * (a.halo + b.halo);
			if (!(reach >= 0.0)) { continue; }
			const double bdx = a.centre[0] - b.centre[0];
			const double bdy = a.centre[1] - b.centre[1];
			const double bdz = a.centre[2] - b.centre[2];
			if (!(bdx*bdx + bdy*bdy + bdz*bdz <= reach*reach)) { continue; }

			const double dx = b.centre[0] - a.centre[0];
			const double dy = b.centre[1] - a.centre[1];
			const double dz = b.centre[2] - a.centre[2];
			const double distance = std::sqrt(dx*dx + dy*dy + dz*dz);
			if (!(distance > 0.0)) { continue; }
			const double radiusA = a.diameter / 2.0;
			const double radiusB = b.diameter / 2.0;
			const double gap = distance - (radiusA + radiusB);
			const double acceptance = (a.epsilon + b.epsilon) - gap;
			if (acceptance < 0.0) { continue; }
			flag[pidx] = 1;
		}

		/* Compact in deterministic pair order. This tiny prefix scan is the one
		 * host-side orchestration step; particle state and contact work stay in
		 * device-resident arrays. shortcut: serial prefix scan on host; use a
		 * device scan when pairCount grows into many millions. */
		#pragma omp target update from(flag[0:pairCount])
		int count = 0;
		for (int pidx = 0; pidx < pairCount; ++pidx)
		{
			_offset[static_cast<std::size_t>(pidx)] = count;
			if (flag[static_cast<std::size_t>(pidx)]) { ++count; }
		}
		if (count > capacity)
		{
			throw std::runtime_error("gpu backend: contact buffer capacity exceeded");
		}
		_contactCount = count;
		if (count > 0)
		{
			#pragma omp target update to(offset[0:pairCount])

			/* Pass 2: write compact sphere contact records in pair order. */
			#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
				pairJ[0:pairCount], flag[0:pairCount], offset[0:pairCount], \
				contactByPair[0:pairCount], contacts[0:capacity], \
				contactGidLow[0:capacity], contactGidHigh[0:capacity])
			for (int pidx = 0; pidx < pairCount; ++pidx)
			{
				if (!flag[pidx]) { continue; }
				const int slot = offset[pidx];
				const int i = pairI[pidx];
				const int j = pairJ[pidx];
				const GpuParticle& a = parts[i];
				const GpuParticle& b = parts[j];
				const double dx = b.centre[0] - a.centre[0];
				const double dy = b.centre[1] - a.centre[1];
				const double dz = b.centre[2] - a.centre[2];
				const double distance = std::sqrt(dx*dx + dy*dy + dz*dz);
				const double nrm[3] = {-dx/distance, -dy/distance, -dz/distance};
				const double radiusA = a.diameter / 2.0;
				const double radiusB = b.diameter / 2.0;
				const double gap = distance - (radiusA + radiusB);
				const double xPA0 = a.centre[0] - radiusA * nrm[0];
				const double yPA0 = a.centre[1] - radiusA * nrm[1];
				const double zPA0 = a.centre[2] - radiusA * nrm[2];
				const double xPB0 = b.centre[0] + radiusB * nrm[0];
				const double yPB0 = b.centre[1] + radiusB * nrm[1];
				const double zPB0 = b.centre[2] + radiusB * nrm[2];

				GpuContact& c = contacts[slot];
				c.pairIndex = pidx;
				c.point[0] = (xPA0 + xPB0) / 2.0;
				c.point[1] = (yPA0 + yPB0) / 2.0;
				c.point[2] = (zPA0 + zPB0) / 2.0;
				c.normal[0] = nrm[0];
				c.normal[1] = nrm[1];
				c.normal[2] = nrm[2];
				c.depth = (gap < 0.0) ? -gap : 0.0;
				c.friction = (a.friction && b.friction) ? 1 : 0;
				c.xi0 = 0.0;
				c.xi1 = 0.0;
				c.t1[0] = 1.0; c.t1[1] = 0.0; c.t1[2] = 0.0;
				c.t2[0] = 0.0; c.t2[1] = 1.0; c.t2[2] = 0.0;
				c.normalForce = 0.0;
				c.previousNormalForce = 0.0;
				c.slipping = 0;
				contactGidLow[slot] = (a.globalId < b.globalId) ? a.globalId : b.globalId;
				contactGidHigh[slot] = (a.globalId < b.globalId) ? b.globalId : a.globalId;
				contactByPair[pidx] = slot;
			}

			/* Explicit stability cap over active contacts, matching Engine. */
			double dtBound = std::numeric_limits<double>::infinity();
			if (prm.kn > 0.0 && prm.stabilityFraction > 0.0)
			{
				#pragma omp target parallel for map(tofrom: dtBound) \
					map(present, alloc: parts[0:n], pairI[0:pairCount], pairJ[0:pairCount], \
						contacts[0:capacity]) reduction(min: dtBound)
				for (int k = 0; k < count; ++k)
				{
					const int pidx = contacts[k].pairIndex;
					const int i = pairI[pidx];
					const int j = pairJ[pidx];
					const double invA = parts[i].invMass;
					const double invB = parts[j].invMass;
					const double invSum = invA + invB;
					if (!(invSum > 0.0)) { continue; }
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

			/* Match previous-step contact state, then advance the persistent
			 * tangential spring / Coulomb stick-slip history using the capped dt. */
			const int prevCount = _prevCount;
			#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
				pairJ[0:pairCount], contacts[0:capacity], prev[0:capacity])
			for (int k = 0; k < count; ++k)
			{
				GpuContact& ct = contacts[k];
				const int pidx = ct.pairIndex;
				const int i = pairI[pidx];
				const int j = pairJ[pidx];
				const GpuParticle& pa = parts[i];
				const GpuParticle& pb = parts[j];
				const bool swapped = (pa.globalId > pb.globalId) ||
					(pa.globalId == pb.globalId && i > j);
				const int localLow = swapped ? j : i;
				const int localHigh = swapped ? i : j;

				double nRaw[3];
				for (int d = 0; d < 3; ++d)
					nRaw[d] = swapped ? -ct.normal[d] : ct.normal[d];
				double unitN[3];
				device::normalize3(nRaw, unitN);

				double xi0 = 0.0, xi1 = 0.0;
				double oldT1[3] = {1.0, 0.0, 0.0};
				double oldT2[3] = {0.0, 1.0, 0.0};
				double oldNF = 0.0, oldPrevNF = 0.0;
				int oldSlipping = 0;
				bool oldActive = false;
				bool matched = false;

				if (prevCount > 0)
				{
					int lo = 0, hi = prevCount - 1;
					int found = -1;
					while (lo <= hi)
					{
						const int mid = (lo + hi) / 2;
						const int midPair = prev[mid].pairIndex;
						if (midPair == pidx) { found = mid; break; }
						if (midPair < pidx) { lo = mid + 1; }
						else { hi = mid - 1; }
					}
					if (found >= 0)
					{
						const GpuPrevContact& pc = prev[found];
						const double nd = device::dot3(pc.canonicalNormal, unitN);
						if (nd > 0.0)
						{
							const double scale =
								(pa.halo > pb.halo) ? pa.halo : pb.halo;
							double base = 0.05 * scale;
							if (!(base > 1e-6)) { base = 1e-6; }
							double motion = 0.0;
							if (dtDetect > 0.0)
							{
								const double sa = std::sqrt(device::dot3(pa.linear, pa.linear));
								const double sb = std::sqrt(device::dot3(pb.linear, pb.linear));
								const double saW = std::sqrt(device::dot3(pa.angular, pa.angular));
								const double sbW = std::sqrt(device::dot3(pb.angular, pb.angular));
								const double surfaceMotion =
									((sa > sb) ? sa : sb) +
									0.5 * scale * (saW + sbW);
								motion = surfaceMotion * dtDetect;
							}
							const double threshold = base + 2.0 * motion;
							const double ddx = pc.point[0] - ct.point[0];
							const double ddy = pc.point[1] - ct.point[1];
							const double ddz = pc.point[2] - ct.point[2];
							const double dist = std::sqrt(ddx*ddx + ddy*ddy + ddz*ddz);
							if (dist <= threshold)
							{
								matched = true;
								xi0 = pc.xi0;
								xi1 = pc.xi1;
								for (int d = 0; d < 3; ++d)
								{
									oldT1[d] = pc.t1[d];
									oldT2[d] = pc.t2[d];
								}
								oldNF = pc.normalForce;
								oldPrevNF = pc.previousNormalForce;
								oldSlipping = pc.slipping ? 1 : 0;
								oldActive = (pc.active != 0);
							}
						}
					}
				}
				if (!matched)
				{
					xi0 = 0.0;
					xi1 = 0.0;
					oldNF = 0.0;
					oldPrevNF = 0.0;
					oldSlipping = 0;
					oldActive = false;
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
				const double fn = device::normalForce(ct.depth, ma, closing, prm);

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

				const double kt = prm.kt;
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
						if (mag > staticCap) { slipping = 1; }
						else { cap = staticCap; }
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
					const double scale = cap / mag;
					nxi0 *= scale;
					nxi1 *= scale;
				}

				ct.xi0 = nxi0;
				ct.xi1 = nxi1;
				for (int d = 0; d < 3; ++d)
				{
					ct.t1[d] = t1[d];
					ct.t2[d] = t2[d];
				}
				ct.previousNormalForce = oldNF;
				ct.normalForce = fn;
				ct.slipping = slipping;
			}

			/* Stage this step's contacts/states as next step's previous cache. */
			#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
				pairJ[0:pairCount], contacts[0:capacity], prev[0:capacity])
			for (int k = 0; k < count; ++k)
			{
				const GpuContact& ct = contacts[k];
				const int pidx = ct.pairIndex;
				const int i = pairI[pidx];
				const int j = pairJ[pidx];
				const GpuParticle& pa = parts[i];
				const GpuParticle& pb = parts[j];
				const bool swapped = (pa.globalId > pb.globalId) ||
					(pa.globalId == pb.globalId && i > j);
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
				pc.depth = ct.depth;
				pc.friction = ct.friction;
				pc.xi0 = ct.xi0;
				pc.xi1 = ct.xi1;
				pc.normalForce = ct.normalForce;
				pc.previousNormalForce = ct.previousNormalForce;
				pc.slipping = ct.slipping;
				pc.active = 1;
			}
			_prevCount = count;
			#pragma omp target update from(contactGidLow[0:count])
			#pragma omp target update from(contactGidHigh[0:count])
			std::set<std::pair<int, int> > uniquePairs;
			for (int k = 0; k < count; ++k)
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
		}
	}

	const double dt = _dtCurrent;
	if (_resolveContacts && _contactCount > 0)
	{
		/* Per-particle force/torque accumulation in ascending partner order,
		 * matching Engine::deriveForces and its partner snapshot semantics. */
		#pragma omp target parallel for map(present, alloc: parts[0:n], pairI[0:pairCount], \
			pairJ[0:pairCount], contactByPair[0:pairCount], contacts[0:capacity])
		for (int pidx = 0; pidx < n; ++pidx)
		{
			double force[3] = {0.0, 0.0, 0.0};
			double torque[3] = {0.0, 0.0, 0.0};
			bool hadContact = false;

			for (int q = 0; q < n; ++q)
			{
				if (q == pidx) { continue; }
				const int i = (pidx < q) ? pidx : q;
				const int j = (pidx < q) ? q : pidx;
				const long long pairIdxLL =
					static_cast<long long>(i) * n -
					(static_cast<long long>(i) * (i + 1)) / 2 +
					(j - i - 1);
				const int slot = contactByPair[static_cast<std::size_t>(pairIdxLL)];
				if (slot < 0) { continue; }
				hadContact = true;
				const GpuContact& ct = contacts[slot];
				const GpuParticle& self = parts[pidx];
				const GpuParticle& partner = parts[q];

				const bool pIsI = (pidx == i);
				double cpNormal[3];
				for (int d = 0; d < 3; ++d)
					cpNormal[d] = pIsI ? ct.normal[d] : -ct.normal[d];
				const bool swapped = (parts[i].globalId > parts[j].globalId) ||
					(parts[i].globalId == parts[j].globalId && i > j);
				const int signForI = swapped ? -1 : 1;
				const int canonicalSign = pIsI ? signForI : -signForI;

				double z[3] = {ct.point[0] - self.com[0],
				               ct.point[1] - self.com[1],
				               ct.point[2] - self.com[2]};
				double vi[3] = {
					self.angular[1]*z[2] - self.angular[2]*z[1] + self.linear[0],
					self.angular[2]*z[0] - self.angular[0]*z[2] + self.linear[1],
					self.angular[0]*z[1] - self.angular[1]*z[0] + self.linear[2]};
				z[0] = ct.point[0] - partner.com[0];
				z[1] = ct.point[1] - partner.com[1];
				z[2] = ct.point[2] - partner.com[2];
				double vj[3] = {
					partner.angular[1]*z[2] - partner.angular[2]*z[1] + partner.linear[0],
					partner.angular[2]*z[0] - partner.angular[0]*z[2] + partner.linear[1],
					partner.angular[0]*z[1] - partner.angular[1]*z[0] + partner.linear[2]};
				double vij[3] = {vj[0] - vi[0], vj[1] - vi[1], vj[2] - vi[2]};

				const double ma = device::reducedMassOf(self.mass, partner.mass);
				const double velocity = device::dot3(vij, cpNormal);
				const double forc = device::normalForce(ct.depth, ma, velocity, prm);
				double f[3] = {forc*cpNormal[0], forc*cpNormal[1], forc*cpNormal[2]};
				double friction[3] = {0.0, 0.0, 0.0};

				if (ct.friction)
				{
					if (prm.persistentLaw)
					{
						const double kt = prm.kt;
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
							const double scale = cap / mag;
							for (int d = 0; d < 3; ++d) { friction[d] *= scale; }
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
							const double scale = cap / mag;
							for (int d = 0; d < 3; ++d) { friction[d] *= scale; }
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

				if (prm.muRolling > 0.0 && forc > 0.0)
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
		if (me.isObstacle) { continue; }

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
			if (!(hi[axis] > lo[axis])) { continue; }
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
						if (impulse > me.wallImpulse) { me.wallImpulse = impulse; }
						for (int k = 0; k < 3; ++k)
							if (k != axis) { me.linear[k] *= 0.9; }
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
						if (impulse > me.wallImpulse) { me.wallImpulse = impulse; }
						for (int k = 0; k < 3; ++k)
							if (k != axis) { me.linear[k] *= 0.9; }
					}
				}
			}
		}

		for (int d = 0; d < 3; ++d) { me.refAngular[d] = me.refAngularNext[d]; }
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
		if (parts[pidx].forceMagnitude > maxF) { maxF = parts[pidx].forceMagnitude; }
		if (parts[pidx].wallImpulse > maxF) { maxF = parts[pidx].wallImpulse; }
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
			for (int k = 0; k < 9; ++k) { r._orientation[k] = p.orientation[k]; }
		}
	}
	return _records;
}

}  // namespace gpu
}  // namespace delta

#endif  // DELTA_ENABLE_GPU
