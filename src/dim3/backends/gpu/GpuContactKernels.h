/*
 * Device-side contact narrowphase and manifold kernels for the GPU backend.
 *
 * Implements fixed-capacity GJK/EPA for convex vertex sets and triangles,
 * sphere-sphere contacts, triangle-triangle brute-force pairs, and a fixed-size
 * face-face manifold builder (including per-pair mesh face clustering). No heap allocation or STL containers: all local
 * state lives in fixed arrays so the same code runs under OpenMP target offload
 * and on the host fallback path.
 */
#ifndef DELTA_DIM3_BACKENDS_GPU_GPU_CONTACT_KERNELS_H_
#define DELTA_DIM3_BACKENDS_GPU_GPU_CONTACT_KERNELS_H_

#include <cmath>

#include "dim3/backends/gpu/GpuDemKernels.h"

namespace delta {
namespace gpu {

static const int kGpuMaxContactsPerPair = 32;

struct GpuNarrowContact
{
	double P[3];
	double Q[3];
	double normal[3];
	double depth;
	int featureTypeA;
	int featureIndexA;
	int triangleA;
	int featureTypeB;
	int featureIndexB;
	int triangleB;
	int manifoldCount;
};

#ifdef _OPENMP
#pragma omp declare target
#endif
namespace device {

/* Contact feature types match delta::contact::ContactFeatureType values. */
enum
{
	FeatureNone = 0,
	FeatureVertex = 1,
	FeatureEdge = 2,
	FeatureFace = 3,
	FeatureSupport = 4,
	FeatureSphere = 5
};

struct V3 { double v[3]; };
struct V2 { double x; double y; };

inline V3 mk3(double x, double y, double z) { V3 r = {{x, y, z}}; return r; }
inline V3 add3(const V3& a, const V3& b) { return mk3(a.v[0]+b.v[0], a.v[1]+b.v[1], a.v[2]+b.v[2]); }
inline V3 sub3(const V3& a, const V3& b) { return mk3(a.v[0]-b.v[0], a.v[1]-b.v[1], a.v[2]-b.v[2]); }
inline V3 mul3(const V3& a, double s) { return mk3(a.v[0]*s, a.v[1]*s, a.v[2]*s); }
inline V3 neg3(const V3& a) { return mk3(-a.v[0], -a.v[1], -a.v[2]); }
inline double dot3v(const V3& a, const V3& b) { return a.v[0]*b.v[0] + a.v[1]*b.v[1] + a.v[2]*b.v[2]; }
inline V3 cross3v(const V3& a, const V3& b)
{
	return mk3(a.v[1]*b.v[2] - a.v[2]*b.v[1],
	           a.v[2]*b.v[0] - a.v[0]*b.v[2],
	           a.v[0]*b.v[1] - a.v[1]*b.v[0]);
}
inline double len2v3(const V3& a) { return dot3v(a, a); }
inline double lenv3(const V3& a) { return std::sqrt(len2v3(a)); }
inline V3 unitv3(const V3& a)
{
	const double l = lenv3(a);
	return (l > 0.0) ? mul3(a, 1.0 / l) : mk3(0.0, 0.0, 0.0);
}
inline double dmax(double a, double b) { return a > b ? a : b; }
inline double dfabs(double a) { return a < 0.0 ? -a : a; }
inline bool finiteD(double a) { return a == a && a < 1e300 && a > -1e300; }

/* Transform a body-local reference vertex into world space exactly like
 * serial dynamics::updateVertices(): world = com + R * local, where local is
 * already relative to the reference centre of mass. */
inline void localToWorld(const GpuParticle& p, const GpuPoint& lp, V3& out)
{
	out.v[0] = p.com[0] + (p.orientation[0]*lp.p[0] + p.orientation[3]*lp.p[1] + p.orientation[6]*lp.p[2]);
	out.v[1] = p.com[1] + (p.orientation[1]*lp.p[0] + p.orientation[4]*lp.p[1] + p.orientation[7]*lp.p[2]);
	out.v[2] = p.com[2] + (p.orientation[2]*lp.p[0] + p.orientation[5]*lp.p[1] + p.orientation[8]*lp.p[2]);
}

struct SupportBody
{
	const GpuParticle* p;
	const GpuPoint* geom;
	int offset;
	int count;
};

inline bool supportPointOf(const SupportBody& b, const V3& dir, V3& out, int* outIdx = nullptr)
{
	if (b.count <= 0 || b.geom == nullptr || b.p == nullptr)
	{
		out = mk3(0.0, 0.0, 0.0);
		if (outIdx != nullptr) {*outIdx = -1;}
		return false;
	}
	V3 best;
	localToWorld(*b.p, b.geom[b.offset], best);
	double bestDot = dot3v(best, dir);
	int bestI = 0;
	for (int i = 1; i < b.count; ++i)
	{
		V3 q;
		localToWorld(*b.p, b.geom[b.offset + i], q);
		const double d = dot3v(q, dir);
		if (d > bestDot)
		{
			bestDot = d;
			best = q;
			bestI = i;
		}
	}
	out = best;
	if (outIdx != nullptr) {*outIdx = bestI;}
	return true;
}

inline V3 meanVertexOf(const SupportBody& b)
{
	V3 c = mk3(0.0, 0.0, 0.0);
	if (b.count <= 0 || b.geom == nullptr || b.p == nullptr) {return c;}
	for (int i = 0; i < b.count; ++i)
	{
		V3 q;
		localToWorld(*b.p, b.geom[b.offset + i], q);
		c = add3(c, q);
	}
	return mul3(c, 1.0 / static_cast<double>(b.count));
}

inline double bodyDiameterOf(const SupportBody& b)
{
	if (b.count <= 0 || b.geom == nullptr || b.p == nullptr) {return 0.0;}
	const V3 c = meanVertexOf(b);
	double d2 = 0.0;
	for (int i = 0; i < b.count; ++i)
	{
		V3 q;
		localToWorld(*b.p, b.geom[b.offset + i], q);
		const double v = len2v3(sub3(q, c));
		if (v > d2) {d2 = v;}
	}
	return 2.0 * std::sqrt(d2);
}

inline double pairScaleOf(const SupportBody& a, const SupportBody& b)
{
	if (a.count <= 0 || b.count <= 0) {return 1.0;}
	const double da = bodyDiameterOf(a);
	const double db = bodyDiameterOf(b);
	const double s = dmax(da, db);
	return s > 1e-12 ? s : 1e-12;
}

inline double solveTolOf(const SupportBody& a, const SupportBody& b, double scale)
{
	double m2 = 0.0;
	for (int side = 0; side < 2; ++side)
	{
		const SupportBody& body = (side == 0) ? a : b;
		for (int i = 0; i < body.count; ++i)
		{
			V3 q;
			localToWorld(*body.p, body.geom[body.offset + i], q);
			const double v = len2v3(q);
			if (v > m2) {m2 = v;}
		}
	}
	return 1e-10 * scale + 8.0 * 2.220446049250313e-16 * std::sqrt(m2);
}

struct SupportPoint
{
	V3 w;
	V3 a;
	V3 b;
};

inline SupportPoint minkowskiSupport(const SupportBody& a, const SupportBody& b, const V3& dir)
{
	V3 pa, pb;
	supportPointOf(a, dir, pa);
	supportPointOf(b, neg3(dir), pb);
	SupportPoint s;
	s.w = sub3(pa, pb);
	s.a = pa;
	s.b = pb;
	return s;
}

inline void closestOnSegment(const V3& p, const V3& a, const V3& b, double w[2])
{
	const V3 ab = sub3(b, a);
	const double d = len2v3(ab);
	if (!(d > 0.0)) {w[0] = 1.0; w[1] = 0.0; return;}
	double t = dot3v(sub3(p, a), ab) / d;
	if (t < 0.0) {t = 0.0;} else if (t > 1.0) {t = 1.0;}
	w[0] = 1.0 - t;
	w[1] = t;
}

inline void closestOnTriangle(const V3& p, const V3& a, const V3& b, const V3& c, double w[3])
{
	const V3 ab = sub3(b, a);
	const V3 ac = sub3(c, a);
	const V3 ap = sub3(p, a);
	const double d1 = dot3v(ab, ap);
	const double d2 = dot3v(ac, ap);
	if (d1 <= 0.0 && d2 <= 0.0) {w[0]=1.0; w[1]=0.0; w[2]=0.0; return;}
	const V3 bp = sub3(p, b);
	const double d3 = dot3v(ab, bp);
	const double d4 = dot3v(ac, bp);
	if (d3 >= 0.0 && d4 <= d3) {w[0]=0.0; w[1]=1.0; w[2]=0.0; return;}
	const double vc = d1*d4 - d3*d2;
	if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 && d1 - d3 > 0.0)
	{
		const double v = d1 / (d1 - d3);
		w[0] = 1.0 - v; w[1] = v; w[2] = 0.0; return;
	}
	const V3 cp = sub3(p, c);
	const double d5 = dot3v(ab, cp);
	const double d6 = dot3v(ac, cp);
	if (d6 >= 0.0 && d5 <= d6) {w[0]=0.0; w[1]=0.0; w[2]=1.0; return;}
	const double vb = d5*d2 - d1*d6;
	if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 && d2 - d6 > 0.0)
	{
		const double v = d2 / (d2 - d6);
		w[0] = 1.0 - v; w[1] = 0.0; w[2] = v; return;
	}
	const double va = d3*d6 - d5*d4;
	if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0 &&
	    (d4 - d3) + (d5 - d6) > 0.0)
	{
		const double v = (d4 - d3) / ((d4 - d3) + (d5 - d6));
		w[0] = 0.0; w[1] = 1.0 - v; w[2] = v; return;
	}
	const double denom = va + vb + vc;
	if (denom > 0.0)
	{
		const double inv = 1.0 / denom;
		const double v = vb * inv;
		const double u = vc * inv;
		w[0] = 1.0 - v - u; w[1] = v; w[2] = u;
		if (finiteD(w[0]) && finiteD(w[1]) && finiteD(w[2])) {return;}
	}
	const V3 pts[3] = {a, b, c};
	double best = 1e300;
	w[0] = 1.0; w[1] = 0.0; w[2] = 0.0;
	for (int i = 0; i < 3; ++i)
	{
		const int j = (i + 1) % 3;
		double sw[2];
		closestOnSegment(p, pts[i], pts[j], sw);
		const V3 q = add3(mul3(pts[i], sw[0]), mul3(pts[j], sw[1]));
		const double d2q = len2v3(sub3(p, q));
		if (d2q < best)
		{
			best = d2q;
			w[0] = 0.0; w[1] = 0.0; w[2] = 0.0;
			w[i] = sw[0];
			w[j] = sw[1];
		}
	}
}

inline bool tetraContainsOrigin(const V3 p[4], double w[4])
{
	const V3 e1 = sub3(p[0], p[3]);
	const V3 e2 = sub3(p[1], p[3]);
	const V3 e3 = sub3(p[2], p[3]);
	const V3 rhs = neg3(p[3]);
	const double det = dot3v(e1, cross3v(e2, e3));
	const double detScale = lenv3(e1) * lenv3(e2) * lenv3(e3);
	if (!(dfabs(det) > 1e-12 * detScale + 1e-300)) {return false;}
	const double w0 = dot3v(rhs, cross3v(e2, e3)) / det;
	const double w1 = dot3v(e1, cross3v(rhs, e3)) / det;
	const double w2 = dot3v(rhs, cross3v(e1, e2)) / det;
	const double w3 = 1.0 - w0 - w1 - w2;
	const double eps = 1e-10;
	if (w0 < -eps || w1 < -eps || w2 < -eps || w3 < -eps) {return false;}
	if (!(finiteD(w0) && finiteD(w1) && finiteD(w2) && finiteD(w3))) {return false;}
	double cw[4] = {dmax(w0, 0.0), dmax(w1, 0.0), dmax(w2, 0.0), dmax(w3, 0.0)};
	const double sum = cw[0] + cw[1] + cw[2] + cw[3];
	if (!(sum > 0.0)) {return false;}
	for (int i = 0; i < 4; ++i) {w[i] = cw[i] / sum;}
	return true;
}

struct Simplex
{
	int n;
	SupportPoint p[4];
	double lambda[4];
	V3 closest;
};

inline void fillWitness(const Simplex& s, V3& pointA, V3& pointB)
{
	pointA = mk3(0.0, 0.0, 0.0);
	pointB = mk3(0.0, 0.0, 0.0);
	for (int i = 0; i < s.n; ++i)
	{
		pointA = add3(pointA, mul3(s.p[i].a, s.lambda[i]));
		pointB = add3(pointB, mul3(s.p[i].b, s.lambda[i]));
	}
}

inline void reduceSimplex(Simplex& s)
{
	const int n = s.n < 4 ? s.n : 4;
	if (n <= 0)
	{
		s.n = 0;
		s.closest = mk3(0.0, 0.0, 0.0);
		return;
	}
	double bestDist2 = 1e300;
	double bestW[4] = {0.0, 0.0, 0.0, 0.0};
	const V3 origin = mk3(0.0, 0.0, 0.0);
	const int total = 1 << n;
	for (int mask = 1; mask < total; ++mask)
	{
		int idx[4];
		int m = 0;
		for (int i = 0; i < n; ++i)
			if (mask & (1 << i)) {idx[m++] = i;}
		double local[4] = {0.0, 0.0, 0.0, 0.0};
		V3 q = origin;
		double d2 = 0.0;
		if (m == 1)
		{
			local[0] = 1.0;
			q = s.p[idx[0]].w;
			d2 = len2v3(q);
		}
		else if (m == 2)
		{
			double sw[2];
			closestOnSegment(origin, s.p[idx[0]].w, s.p[idx[1]].w, sw);
			local[0] = sw[0]; local[1] = sw[1];
			q = add3(mul3(s.p[idx[0]].w, sw[0]), mul3(s.p[idx[1]].w, sw[1]));
			d2 = len2v3(q);
		}
		else if (m == 3)
		{
			double tw[3];
			closestOnTriangle(origin, s.p[idx[0]].w, s.p[idx[1]].w, s.p[idx[2]].w, tw);
			local[0] = tw[0]; local[1] = tw[1]; local[2] = tw[2];
			q = add3(add3(mul3(s.p[idx[0]].w, tw[0]), mul3(s.p[idx[1]].w, tw[1])),
			         mul3(s.p[idx[2]].w, tw[2]));
			d2 = len2v3(q);
		}
		else
		{
			V3 p4[4] = {s.p[idx[0]].w, s.p[idx[1]].w, s.p[idx[2]].w, s.p[idx[3]].w};
			double tw[4];
			if (!tetraContainsOrigin(p4, tw)) {continue;}
			for (int i = 0; i < 4; ++i) {local[i] = tw[i];}
			q = origin;
			d2 = 0.0;
		}
		if (d2 < bestDist2)
		{
			bestDist2 = d2;
			for (int i = 0; i < 4; ++i) {bestW[i] = 0.0;}
			for (int i = 0; i < m; ++i) {bestW[idx[i]] = local[i];}
			if (d2 == 0.0) {break;}
		}
	}
	Simplex reduced;
	reduced.n = 0;
	reduced.closest = mk3(0.0, 0.0, 0.0);
	for (int i = 0; i < 4; ++i)
	{
		reduced.p[i].w = mk3(0.0, 0.0, 0.0);
		reduced.p[i].a = mk3(0.0, 0.0, 0.0);
		reduced.p[i].b = mk3(0.0, 0.0, 0.0);
		reduced.lambda[i] = 0.0;
	}
	double sum = 0.0;
	for (int i = 0; i < n; ++i)
		if (bestW[i] > 0.0) {sum += bestW[i];}
	if (!(sum > 0.0))
	{
		int best = 0;
		for (int i = 1; i < n; ++i)
			if (bestW[i] > bestW[best]) {best = i;}
		reduced.n = 1;
		reduced.p[0] = s.p[best];
		reduced.lambda[0] = 1.0;
		reduced.closest = reduced.p[0].w;
		s = reduced;
		return;
	}
	for (int i = 0; i < n; ++i)
	{
		if (bestW[i] > 0.0)
		{
			reduced.p[reduced.n] = s.p[i];
			reduced.lambda[reduced.n] = bestW[i] / sum;
			reduced.n++;
		}
	}
	for (int i = 0; i < reduced.n; ++i)
		reduced.closest = add3(reduced.closest, mul3(reduced.p[i].w, reduced.lambda[i]));
	s = reduced;
}

struct DeviceConvexContact
{
	bool intersecting;
	bool touching;
	double distance;
	double depth;
	V3 pointA;
	V3 pointB;
	V3 normal;
};

inline V3 fallbackNormal(const Simplex& s, const SupportBody& a, const SupportBody& b)
{
	V3 n = mk3(0.0, 0.0, 0.0);
	if (s.n >= 3)
		n = cross3v(sub3(s.p[1].w, s.p[0].w), sub3(s.p[2].w, s.p[0].w));
	const V3 axis = sub3(meanVertexOf(a), meanVertexOf(b));
	if (lenv3(n) > 1e-12 * dmax(1.0, lenv3(axis)))
	{
		n = unitv3(n);
		if (dot3v(n, axis) < 0.0) {n = neg3(n);}
		return n;
	}
	if (len2v3(axis) > 0.0) {return unitv3(axis);}
	return mk3(0.0, 0.0, 1.0);
}

/* Returns true when the Minkowski difference contains the origin. */
inline bool gjkSolve(const SupportBody& a, const SupportBody& b, double scale,
                     double tol, Simplex& s, DeviceConvexContact& out)
{
	out.intersecting = false;
	out.touching = false;
	out.distance = 0.0;
	out.depth = 0.0;
	out.pointA = mk3(0.0, 0.0, 0.0);
	out.pointB = mk3(0.0, 0.0, 0.0);
	out.normal = mk3(0.0, 0.0, 0.0);
	s.n = 0;
	for (int i = 0; i < 4; ++i)
	{
		s.p[i].w = mk3(0.0, 0.0, 0.0);
		s.p[i].a = mk3(0.0, 0.0, 0.0);
		s.p[i].b = mk3(0.0, 0.0, 0.0);
		s.lambda[i] = 0.0;
	}
	s.closest = mk3(0.0, 0.0, 0.0);

	const double hitTol = tol;
	const double hitTol2 = hitTol * hitTol;
	V3 dir = sub3(meanVertexOf(b), meanVertexOf(a));
	if (!(len2v3(dir) > 0.0)) {dir = mk3(1.0, 0.0, 0.0);}
	s.p[s.n++] = minkowskiSupport(a, b, dir);

	for (int iter = 0; iter < 64; ++iter)
	{
		reduceSimplex(s);
		const V3 v = s.closest;
		const double v2 = len2v3(v);
		if (v2 <= hitTol2)
		{
			out.intersecting = true;
			out.touching = true;
			out.distance = 0.0;
			out.depth = 0.0;
			fillWitness(s, out.pointA, out.pointB);
			return true;
		}
		const SupportPoint sp = minkowskiSupport(a, b, neg3(v));
		const double gap = v2 - dot3v(v, sp.w);
		if (gap <= 1e-12 * v2 + dmax(1e-24 * scale * scale, tol * lenv3(v)))
		{
			out.intersecting = false;
			out.touching = false;
			fillWitness(s, out.pointA, out.pointB);
			out.distance = lenv3(v);
			if (out.distance > 0.0) {out.normal = mul3(v, 1.0 / out.distance);}
			return false;
		}
		if (s.n >= 4)
		{
			out.intersecting = false;
			out.touching = false;
			fillWitness(s, out.pointA, out.pointB);
			out.distance = lenv3(v);
			if (out.distance > 0.0) {out.normal = mul3(v, 1.0 / out.distance);}
			return false;
		}
		s.p[s.n++] = sp;
	}
	out.intersecting = false;
	out.touching = false;
	fillWitness(s, out.pointA, out.pointB);
	out.distance = lenv3(s.closest);
	if (out.distance > 0.0) {out.normal = mul3(s.closest, 1.0 / out.distance);}
	else {out.intersecting = true;}
	return out.intersecting;
}

/* ------------------------------------------------------------------------- */
/* EPA with fixed arrays                                                     */
/* ------------------------------------------------------------------------- */

static const int EPA_MAX_VERTS = 160;
static const int EPA_MAX_FACES = 384;

struct EpaFace
{
	int a;
	int b;
	int c;
	V3 n;
	double dist;
};

inline bool makeFace(const SupportPoint* v, int a, int b, int c,
                     const V3& interior, EpaFace& f)
{
	V3 n = cross3v(sub3(v[b].w, v[a].w), sub3(v[c].w, v[a].w));
	const double l = lenv3(n);
	if (!(l > 1e-300)) {return false;}
	n = mul3(n, 1.0 / l);
	if (dot3v(n, sub3(interior, v[a].w)) > 0.0)
	{
		const int tmp = b;
		b = c;
		c = tmp;
		n = neg3(n);
	}
	double d = dot3v(n, v[a].w);
	if (d < 0.0) {d = 0.0;}
	f.a = a; f.b = b; f.c = c; f.n = n; f.dist = d;
	return true;
}

/* Same rounding as serial, used only for the initial tetrahedron check. */
inline bool buildInitialTetra(const SupportBody& a, const SupportBody& b,
                              double scale, Simplex& s)
{
	if (s.n == 4) {return true;}
	if (s.n == 1) {return false;}
	if (s.n == 3)
	{
		V3 n = cross3v(sub3(s.p[1].w, s.p[0].w), sub3(s.p[2].w, s.p[0].w));
		const double l = lenv3(n);
		if (!(l > 1e-14 * scale * scale)) {return false;}
		n = mul3(n, 1.0 / l);
		SupportPoint sp = minkowskiSupport(a, b, n);
		if (dfabs(dot3v(sub3(sp.w, s.p[0].w), n)) <= 1e-12 * scale)
		{
			sp = minkowskiSupport(a, b, neg3(n));
			if (dfabs(dot3v(sub3(sp.w, s.p[0].w), n)) <= 1e-12 * scale) {return false;}
		}
		s.p[3] = sp;
		s.n = 4;
		return true;
	}
	if (s.n == 2)
	{
		const V3 seg = sub3(s.p[1].w, s.p[0].w);
		const double segLen = lenv3(seg);
		if (!(segLen > 1e-14 * scale)) {return false;}
		const V3 axis = (dfabs(seg.v[0]) <= 0.9 * segLen) ? mk3(1.0, 0.0, 0.0) : mk3(0.0, 1.0, 0.0);
		const V3 u = unitv3(cross3v(seg, axis));
		const SupportPoint sp1 = minkowskiSupport(a, b, u);
		const V3 triN = cross3v(seg, sub3(sp1.w, s.p[0].w));
		const double triLen = lenv3(triN);
		if (!(triLen > 1e-14 * scale * segLen)) {return false;}
		const V3 n2 = mul3(triN, 1.0 / triLen);
		SupportPoint sp2 = minkowskiSupport(a, b, n2);
		double h = dot3v(sub3(sp2.w, s.p[0].w), n2);
		if (dfabs(h) <= 1e-12 * scale)
		{
			sp2 = minkowskiSupport(a, b, neg3(n2));
			h = -h;
			if (dfabs(h) <= 1e-12 * scale) {return false;}
		}
		s.p[2] = sp1;
		s.p[3] = sp2;
		s.n = 4;
		return true;
	}
	return false;
}

inline double closestResidual(const SupportPoint* verts, const EpaFace& g,
                              const V3& q, double w[3])
{
	const V3 a = verts[g.a].w;
	const V3 b = verts[g.b].w;
	const V3 c = verts[g.c].w;
	closestOnTriangle(q, a, b, c, w);
	const V3 cp = add3(add3(mul3(a, w[0]), mul3(b, w[1])), mul3(c, w[2]));
	return lenv3(sub3(cp, q));
}

inline bool epaFinish(const SupportPoint* verts, const EpaFace* faces, int faceCount,
                      const EpaFace& f, double depth, double tol, double scale,
                      DeviceConvexContact& out)
{
	if (depth < 0.0) {depth = 0.0;}
	const V3 q = mul3(f.n, depth);
	const EpaFace* pick = &f;
	double tw[3];
	const double planeTol = 2.0 * tol + 1e-9 * scale;
	double bestRes = closestResidual(verts, f, q, tw);
	for (int i = 0; i < faceCount; ++i)
	{
		const EpaFace& g = faces[i];
		if (dot3v(g.n, f.n) < 1.0 - 1e-9) {continue;}
		if (dfabs(g.dist - f.dist) > planeTol) {continue;}
		double gw[3];
		const double res = closestResidual(verts, g, q, gw);
		if (res < bestRes)
		{
			bestRes = res;
			pick = &g;
			tw[0] = gw[0]; tw[1] = gw[1]; tw[2] = gw[2];
		}
	}
	V3 pa = mk3(0.0, 0.0, 0.0);
	V3 pb = mk3(0.0, 0.0, 0.0);
	const int ids[3] = {pick->a, pick->b, pick->c};
	for (int i = 0; i < 3; ++i)
	{
		pa = add3(pa, mul3(verts[ids[i]].a, tw[i]));
		pb = add3(pb, mul3(verts[ids[i]].b, tw[i]));
	}
	out.intersecting = true;
	out.touching = (depth <= tol);
	out.distance = 0.0;
	out.depth = depth;
	out.pointA = pa;
	out.pointB = pb;
	out.normal = neg3(f.n);
	return true;
}

inline bool epaSolve(const SupportBody& a, const SupportBody& b, double scale,
                     double tol, const Simplex& s, DeviceConvexContact& out)
{
	if (s.n != 4) {return false;}
	SupportPoint verts[EPA_MAX_VERTS];
	EpaFace faces[EPA_MAX_FACES];
	EpaFace nextFaces[EPA_MAX_FACES];
	unsigned char visible[EPA_MAX_FACES];
	int horizonA[EPA_MAX_FACES * 3];
	int horizonB[EPA_MAX_FACES * 3];

	for (int i = 0; i < 4; ++i) {verts[i] = s.p[i];}
	V3 interior = mk3(0.0, 0.0, 0.0);
	for (int i = 0; i < 4; ++i) {interior = add3(interior, verts[i].w);}
	interior = mul3(interior, 0.25);

	const int combos[4][3] = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};
	int faceCount = 0;
	for (int i = 0; i < 4; ++i)
	{
		EpaFace f;
		if (!makeFace(verts, combos[i][0], combos[i][1], combos[i][2], interior, f))
			return false;
		faces[faceCount++] = f;
	}
	const double epaTol = tol;
	const double visTol = dmax(1e-12 * scale, 0.5 * tol);
	int vertCount = 4;
	for (int iter = 0; iter < 96; ++iter)
	{
		if (faceCount <= 0) {return false;}
		int best = 0;
		for (int i = 1; i < faceCount; ++i)
			if (faces[i].dist < faces[best].dist) {best = i;}
		const EpaFace bf = faces[best];
		const SupportPoint sp = minkowskiSupport(a, b, bf.n);
		const double supportDist = dot3v(sp.w, bf.n);
		const double ext = supportDist - bf.dist;
		if (ext <= epaTol)
		{
			const double depth = dmax(supportDist, bf.dist);
			return epaFinish(verts, faces, faceCount, bf, depth, tol, scale, out);
		}
		if (iter == 95)
			return epaFinish(verts, faces, faceCount, bf, bf.dist, tol, scale, out);

		int nonVisibleCount = 0;
		for (int i = 0; i < faceCount; ++i)
		{
			visible[i] = (dot3v(faces[i].n, sp.w) - faces[i].dist > visTol) ? 1 : 0;
			if (!visible[i]) {nonVisibleCount++;}
		}
		if (!visible[best])
			return epaFinish(verts, faces, faceCount, bf, bf.dist, tol, scale, out);

		/* Horizon edges: visible face edges whose reverse edge is not shared by
		 * another visible face. Checked directly to stay allocation-free. */
		int horizonCount = 0;
		for (int i = 0; i < faceCount; ++i)
		{
			if (!visible[i]) {continue;}
			const int eA[3] = {faces[i].a, faces[i].b, faces[i].c};
			const int eB[3] = {faces[i].b, faces[i].c, faces[i].a};
			for (int e = 0; e < 3; ++e)
			{
				bool shared = false;
				for (int j = 0; j < faceCount && !shared; ++j)
				{
					if (!visible[j]) {continue;}
					const int gA[3] = {faces[j].a, faces[j].b, faces[j].c};
					const int gB[3] = {faces[j].b, faces[j].c, faces[j].a};
					for (int f = 0; f < 3; ++f)
						if (gA[f] == eB[e] && gB[f] == eA[e]) {shared = true; break;}
				}
				if (!shared)
				{
					if (horizonCount >= EPA_MAX_FACES * 3) {break;}
					horizonA[horizonCount] = eA[e];
					horizonB[horizonCount] = eB[e];
					horizonCount++;
				}
			}
		}
		if (horizonCount == 0)
			return epaFinish(verts, faces, faceCount, bf, bf.dist, tol, scale, out);
		if (vertCount >= EPA_MAX_VERTS || horizonCount + nonVisibleCount > EPA_MAX_FACES)
			return epaFinish(verts, faces, faceCount, bf, bf.dist, tol, scale, out);

		const int newIdx = vertCount;
		verts[vertCount] = sp;
		vertCount++;
		int nextCount = 0;
		for (int i = 0; i < faceCount; ++i)
			if (!visible[i]) {nextFaces[nextCount++] = faces[i];}
		for (int h = 0; h < horizonCount; ++h)
		{
			EpaFace nf;
			if (makeFace(verts, horizonA[h], horizonB[h], newIdx, interior, nf))
			{
				if (nextCount < EPA_MAX_FACES) {nextFaces[nextCount++] = nf;}
			}
		}
		faceCount = nextCount;
		for (int i = 0; i < faceCount; ++i) {faces[i] = nextFaces[i];}
	}
	return false;
}

inline DeviceConvexContact convexContactDevice(const SupportBody& a, const SupportBody& b)
{
	DeviceConvexContact empty;
	empty.intersecting = false;
	empty.touching = false;
	empty.distance = 0.0;
	empty.depth = 0.0;
	empty.pointA = mk3(0.0, 0.0, 0.0);
	empty.pointB = mk3(0.0, 0.0, 0.0);
	empty.normal = mk3(0.0, 0.0, 0.0);
	if (a.count <= 0 || b.count <= 0) {return empty;}
	const double scale = pairScaleOf(a, b);
	const double tol = solveTolOf(a, b, scale);
	Simplex s;
	DeviceConvexContact out = empty;
	const bool hit = gjkSolve(a, b, scale, tol, s, out);
	if (!hit) {return out;}
	fillWitness(s, out.pointA, out.pointB);
	if (s.n >= 2 && buildInitialTetra(a, b, scale, s))
	{
		DeviceConvexContact epa = empty;
		if (epaSolve(a, b, scale, tol, s, epa)) {return epa;}
	}
	out = empty;
	fillWitness(s, out.pointA, out.pointB);
	out.intersecting = true;
	out.touching = true;
	out.distance = 0.0;
	out.depth = 0.0;
	out.normal = fallbackNormal(s, a, b);
	return out;
}

/* ---- 2D manifold helpers ------------------------------------------------- */

inline V2 mk2(double x, double y) { V2 r; r.x = x; r.y = y; return r; }
inline double cross2v(const V2& a, const V2& b, const V2& c)
{
	return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}
inline bool near2v(const V2& a, const V2& b, double tol)
{
	return dfabs(a.x - b.x) <= tol && dfabs(a.y - b.y) <= tol;
}
inline int dedupe2D(const V2* pts, int n, V2* out, double tol)
{
	if (n > 128) {return -1;}
	int m = 0;
	for (int i = 0; i < n; ++i)
	{
		bool dup = false;
		for (int j = 0; j < m; ++j)
			if (near2v(pts[i], out[j], tol)) {dup = true; break;}
		if (!dup) {out[m++] = pts[i];}
	}
	return m;
}
inline double polygonArea2D(const V2* poly, int n)
{
	if (n < 3) {return 0.0;}
	double a = 0.0;
	for (int i = 0; i < n; ++i)
	{
		const V2& p = poly[i];
		const V2& q = poly[(i + 1) % n];
		a += p.x * q.y - q.x * p.y;
	}
	return 0.5 * a;
}
inline int convexHull2D(const V2* in, int n, V2* out, double tol)
{
	if (n <= 0 || n > 128) {return 0;}
	V2 pts[128];
	int m = 0;
	for (int i = 0; i < n; ++i) {pts[m++] = in[i];}
	/* dedupe */
	V2 dd[128];
	int nd = dedupe2D(pts, m, dd, tol);
	if (nd < 0) {return 0;}
	if (nd <= 2)
	{
		for (int i = 0; i < nd; ++i) {out[i] = dd[i];}
		return nd;
	}
	/* insertion sort by (x,y) */
	for (int i = 1; i < nd; ++i)
	{
		V2 key = dd[i];
		int j = i - 1;
		while (j >= 0 && (dd[j].x > key.x || (dd[j].x == key.x && dd[j].y > key.y)))
		{
			dd[j + 1] = dd[j];
			j--;
		}
		dd[j + 1] = key;
	}
	V2 hull[256];
	int h = 0;
	for (int i = 0; i < nd; ++i)
	{
		while (h >= 2 && cross2v(hull[h - 2], hull[h - 1], dd[i]) <= 0.0) {h--;}
		hull[h++] = dd[i];
	}
	const int lower = h;
	for (int i = nd - 1; i >= 0; --i)
	{
		while (h > lower && cross2v(hull[h - 2], hull[h - 1], dd[i]) <= 0.0) {h--;}
		hull[h++] = dd[i];
	}
	if (h > 0) {h--;}
	if (h >= 3 && polygonArea2D(hull, h) < 0.0)
	{
		for (int i = 0; i < h / 2; ++i)
		{
			V2 tmp = hull[i];
			hull[i] = hull[h - 1 - i];
			hull[h - 1 - i] = tmp;
		}
	}
	if (h > 128) {return 0;}
	for (int i = 0; i < h; ++i) {out[i] = hull[i];}
	return h;
}
inline int clipPolygon2D(const V2* subject, int ns, const V2* clip, int nc,
                         double eps, V2* out)
{
	if (nc < 3 || ns <= 0 || ns > 128) {return 0;}
	V2 cur[128];
	V2 nxt[128];
	int n = ns;
	for (int i = 0; i < n; ++i) {cur[i] = subject[i];}
	for (int e = 0; e < nc && n > 0; ++e)
	{
		const V2 a = clip[e];
		const V2 b = clip[(e + 1) % nc];
		const double ex = b.x - a.x;
		const double ey = b.y - a.y;
		int m = 0;
		V2 s = cur[n - 1];
		double ds = ex * (s.y - a.y) - ey * (s.x - a.x);
		bool inS = ds >= -eps;
		for (int i = 0; i < n; ++i)
		{
			const V2 p = cur[i];
			const double dp = ex * (p.y - a.y) - ey * (p.x - a.x);
			const bool inP = dp >= -eps;
			if (inP)
			{
				if (!inS)
				{
					const double denom = ds - dp;
					if (dfabs(denom) > 1e-30)
					{
						if (m >= 128) {return 0;}
						const double t = ds / denom;
						nxt[m++] = mk2(s.x + (p.x - s.x) * t, s.y + (p.y - s.y) * t);
					}
				}
				if (m >= 128) {return 0;}
				nxt[m++] = p;
			}
			else if (inS)
			{
				const double denom = ds - dp;
				if (dfabs(denom) > 1e-30)
				{
					if (m >= 128) {return 0;}
					const double t = ds / denom;
					nxt[m++] = mk2(s.x + (p.x - s.x) * t, s.y + (p.y - s.y) * t);
				}
			}
			s = p;
			ds = dp;
			inS = inP;
		}
		n = m;
		for (int i = 0; i < n; ++i) {cur[i] = nxt[i];}
	}
	for (int i = 0; i < n; ++i) {out[i] = cur[i];}
	return n;
}
inline int reduceManifold2D(const V2* polyIn, int n, V2* out, double tol)
{
	V2 poly[128];
	int m = dedupe2D(polyIn, n, poly, tol);
	if (m < 0) {return 0;}
	if (m <= 4)
	{
		for (int i = 0; i < m; ++i) {out[i] = poly[i];}
		return m;
	}
	V2 c = mk2(0.0, 0.0);
	for (int i = 0; i < m; ++i) {c.x += poly[i].x; c.y += poly[i].y;}
	c.x /= static_cast<double>(m); c.y /= static_cast<double>(m);
	int i0 = 0;
	for (int i = 1; i < m; ++i)
	{
		const double dx = poly[i].x - c.x, dy = poly[i].y - c.y;
		const double di = dx*dx + dy*dy;
		const double dx0 = poly[i0].x - c.x, dy0 = poly[i0].y - c.y;
		const double d0 = dx0*dx0 + dy0*dy0;
		if (di > d0) {i0 = i;}
	}
	int i1 = 0;
	for (int i = 1; i < m; ++i)
	{
		const double dx = poly[i].x - poly[i0].x, dy = poly[i].y - poly[i0].y;
		const double di = dx*dx + dy*dy;
		const double dx1 = poly[i1].x - poly[i0].x, dy1 = poly[i1].y - poly[i0].y;
		const double d1 = dx1*dx1 + dy1*dy1;
		if (i != i0 && di > d1) {i1 = i;}
	}
	const double dx = poly[i1].x - poly[i0].x;
	const double dy = poly[i1].y - poly[i0].y;
	double bestPos = -1.0, bestNeg = 1.0;
	int iPos = m, iNeg = m;
	for (int i = 0; i < m; ++i)
	{
		if (i == i0 || i == i1) {continue;}
		const double side = dx * (poly[i].y - poly[i0].y) - dy * (poly[i].x - poly[i0].x);
		if (side > bestPos) {bestPos = side; iPos = i;}
		if (side < bestNeg) {bestNeg = side; iNeg = i;}
	}
	int o = 0;
	out[o++] = poly[i0];
	if (i1 != i0 && o < 4) {out[o++] = poly[i1];}
	if (iPos < m && o < 4) {out[o++] = poly[iPos];}
	if (iNeg < m && iNeg != iPos && o < 4) {out[o++] = poly[iNeg];}
	if (o < 4)
	{
		for (int i = 0; i < m && o < 4; ++i)
		{
			bool present = false;
			for (int j = 0; j < o; ++j)
				if (near2v(out[j], poly[i], tol)) {present = true; break;}
			if (!present) {out[o++] = poly[i];}
		}
	}
	return o;
}

inline void planeBasisV(const V3& n, V3& u, V3& v)
{
	const V3 ref = (dfabs(n.v[0]) <= 0.9) ? mk3(1.0, 0.0, 0.0) : mk3(0.0, 1.0, 0.0);
	u = unitv3(cross3v(n, ref));
	v = cross3v(n, u);
}

inline int hullPointsOnPlaneV(const V3* pts, int n, const V3& normal,
                              const V3& origin, double scale, V3* out,
                              double& areaOut)
{
	areaOut = 0.0;
	if (n < 3 || n > 64) {return 0;}
	V3 u, v;
	planeBasisV(normal, u, v);
	V2 flat[64];
	for (int i = 0; i < n; ++i)
	{
		const V3 d = sub3(pts[i], origin);
		flat[i] = mk2(dot3v(d, u), dot3v(d, v));
	}
	const double tol = 1e-9 * dmax(1.0, scale);
	V2 hull[64];
	const int hn = convexHull2D(flat, n, hull, tol);
	if (hn <= 0) {return 0;}
	areaOut = dfabs(polygonArea2D(hull, hn));
	for (int i = 0; i < hn; ++i)
	{
		const V3 l = add3(origin, add3(mul3(u, hull[i].x), mul3(v, hull[i].y)));
		out[i] = l;
	}
	return hn;
}

struct SupportPoly
{
	bool hasPolygon;
	V3 poly[64];
	int np;
	V3 normal;
	V3 point;
	double area;
	int featureType;
	int featureIndex;
};

inline bool triWorldOutward(const SupportBody& body, int tri, const V3& interior,
                            double winding, V3 v[3], V3& n)
{
	for (int k = 0; k < 3; ++k)
		localToWorld(*body.p, body.geom[body.offset + 3 * tri + k], v[k]);
	n = cross3v(sub3(v[1], v[0]), sub3(v[2], v[0]));
	const double l = lenv3(n);
	if (!(l > 1e-300)) {return false;}
	n = mul3(n, 1.0 / l);
	if (winding > 0.0) {n = mul3(n, winding);}
	else if (dot3v(n, sub3(interior, v[0])) > 0.0) {n = neg3(n);}
	return true;
}

inline SupportPoly supportPolygonOf(const SupportBody& body, const V3& dirIn,
                                    double scale)
{
	SupportPoly out;
	out.hasPolygon = false;
	out.np = 0;
	out.normal = mk3(0.0, 0.0, 0.0);
	out.point = mk3(0.0, 0.0, 0.0);
	out.area = 0.0;
	out.featureType = FeatureNone;
	out.featureIndex = -1;
	const V3 dir = unitv3(dirIn);
	if (len2v3(dir) == 0.0 || body.count < 3 || body.geom == nullptr ||
	    body.p == nullptr)
		return out;

	const V3 interior = mk3(body.p->com[0], body.p->com[1], body.p->com[2]);
	const double winding = body.p->windingSign;
	const int nverts = body.count;
	const int ntri = nverts / 3;
	const double planeTol = 1e-4 * scale;
	const double dedupeTol = 1e-6 * scale;

	/* Mesh-backed convex support face: find a triangle whose outward normal
	 * matches the support direction, then collect all coplanar triangles on
	 * that face plane (same contract as serial extractSupportFeature()). */
	int bestTri = -1;
	double bestCoord = -1e300;
	V3 bestN = mk3(0.0, 0.0, 0.0);
	V3 bestP = mk3(0.0, 0.0, 0.0);
	for (int t = 0; t < ntri; ++t)
	{
		V3 v[3], n;
		if (!triWorldOutward(body, t, interior, winding, v, n)) {continue;}
		if (dot3v(n, dir) < 0.995) {continue;}
		const double coord = (dot3v(v[0], dir) + dot3v(v[1], dir) +
		                      dot3v(v[2], dir)) / 3.0;
		if (coord > bestCoord)
		{
			bestCoord = coord;
			bestTri = t;
			bestN = n;
			bestP = v[0];
		}
	}
	if (bestTri >= 0)
	{
		V3 support[64];
		int sc = 0;
		int minTri = ntri;
		bool overflow = false;
		for (int t = 0; t < ntri && !overflow; ++t)
		{
			V3 v[3], n;
			if (!triWorldOutward(body, t, interior, winding, v, n)) {continue;}
			if (dot3v(n, bestN) < 0.999) {continue;}
			const double planeOffset =
				dfabs(dot3v(bestN, v[0]) - dot3v(bestN, bestP));
			if (planeOffset > planeTol) {continue;}
			if (t < minTri) {minTri = t;}
			for (int k = 0; k < 3; ++k)
			{
				bool dup = false;
				for (int j = 0; j < sc; ++j)
					if (len2v3(sub3(support[j], v[k])) <= dedupeTol * dedupeTol)
					{dup = true; break;}
				if (!dup)
				{
					if (sc >= 64) {overflow = true; break;}
					support[sc++] = v[k];
				}
			}
		}
		if (!overflow && sc >= 3)
		{
			const int np = hullPointsOnPlaneV(support, sc, bestN, bestP, scale,
			                                  out.poly, out.area);
			if (np >= 3 && out.area > 1e-18 * scale * scale)
			{
				out.hasPolygon = true;
				out.np = np;
				out.normal = bestN;
				out.point = bestP;
				out.featureType = FeatureFace;
				out.featureIndex = minTri;
				return out;
			}
		}
	}

	/* Vertex-set fallback (or sphere-like hull without a matching face):
	 * collect support vertices on the farthest plane, matching serial. */
	const int vcount = (body.p->hullCount > 0) ? body.p->hullCount : nverts;
	const int voff = (body.p->hullCount > 0) ? body.p->hullOffset : body.offset;
	double maxDot = -1e300;
	for (int i = 0; i < vcount; ++i)
	{
		V3 q;
		localToWorld(*body.p, body.geom[voff + i], q);
		const double d = dot3v(q, dir);
		if (d > maxDot) {maxDot = d;}
	}
	const double tol = 1e-3 * scale;
	V3 support[64];
	int ids[64];
	int sc = 0;
	bool overflow = false;
	for (int i = 0; i < vcount && !overflow; ++i)
	{
		V3 q;
		localToWorld(*body.p, body.geom[voff + i], q);
		if (maxDot - dot3v(q, dir) > tol) {continue;}
		bool dup = false;
		for (int j = 0; j < sc; ++j)
		{
			const V3 d = sub3(support[j], q);
			if (len2v3(d) <= tol * tol) {dup = true; break;}
		}
		if (!dup)
		{
			if (sc >= 64) {overflow = true; break;}
			support[sc] = q;
			ids[sc] = i;
			sc++;
		}
	}
	if (overflow)
	{
		/* Fail closed to a single support contact rather than emitting a
		 * truncated face polygon. */
		out.featureType = FeatureSupport;
		out.featureIndex = (sc > 0) ? ids[0] : -1;
		out.point = (sc > 0) ? support[0] : bestP;
		out.normal = dir;
		return out;
	}
	if (sc >= 3)
	{
		const int np = hullPointsOnPlaneV(support, sc, dir, support[0], scale,
		                                  out.poly, out.area);
		if (np >= 3 && out.area > 1e-18 * scale * scale)
		{
			out.hasPolygon = true;
			out.np = np;
			out.normal = unitv3(cross3v(sub3(out.poly[1], out.poly[0]),
			                            sub3(out.poly[2], out.poly[0])));
			if (dot3v(out.normal, dir) < 0.0) {out.normal = neg3(out.normal);}
			out.point = out.poly[0];
			out.featureType = FeatureFace;
			out.featureIndex = ids[0];
			return out;
		}
	}
	if (sc == 2)
	{
		out.featureType = FeatureEdge;
		out.featureIndex = ids[0];
		out.point = support[0];
		out.normal = dir;
	}
	else if (sc == 1)
	{
		out.featureType = FeatureVertex;
		out.featureIndex = ids[0];
		out.point = support[0];
		out.normal = dir;
	}
	return out;
}

struct ManifoldPoint
{
	V3 P;
	V3 Q;
	V3 normal;
	double depth;
};

inline bool chooseReferenceFace(double areaA, double areaB, int idA, int idB)
{
	const double maxA = dmax(areaA, areaB);
	const double tie = 1e-6 * dmax(maxA, 1e-30);
	if (dfabs(areaA - areaB) > tie) {return areaA > areaB;}
	if (idA != idB) {return idA < idB;}
	return true;
}

inline bool buildFaceManifoldDevice(const V3* polyA, int nA, const V3& normalA,
                                    const V3* polyB, int nB, const V3& normalB,
                                    double areaA, double areaB, int idA, int idB,
                                    const V3& inputNormal, double givenDepth,
                                    double scale, ManifoldPoint* out, int& outCount,
                                    V3& outNormal)
{
	outCount = 0;
	if (nA < 3 || nB < 3) {return false;}
	const bool refIsA = chooseReferenceFace(areaA, areaB, idA, idB);
	const V3* refPoly = refIsA ? polyA : polyB;
	int refN = refIsA ? nA : nB;
	const V3* incPoly = refIsA ? polyB : polyA;
	int incN = refIsA ? nB : nA;
	V3 rawRefNormal = refIsA ? normalA : normalB;
	V3 nRef = unitv3(rawRefNormal);
	if (len2v3(nRef) == 0.0) {return false;}
	const V3 inN = unitv3(inputNormal);
	if (len2v3(inN) > 0.0)
	{
		if (refIsA)
		{
			if (dot3v(nRef, inN) > 0.0) {nRef = neg3(nRef);}
		}
		else
		{
			if (dot3v(nRef, inN) < 0.0) {nRef = neg3(nRef);}
		}
	}
	const V3 nContact = refIsA ? neg3(nRef) : nRef;
	V3 refCenter = mk3(0.0, 0.0, 0.0);
	for (int i = 0; i < refN; ++i) {refCenter = add3(refCenter, refPoly[i]);}
	refCenter = mul3(refCenter, 1.0 / static_cast<double>(refN));
	V3 incCenter = mk3(0.0, 0.0, 0.0);
	for (int i = 0; i < incN; ++i) {incCenter = add3(incCenter, incPoly[i]);}
	incCenter = mul3(incCenter, 1.0 / static_cast<double>(incN));
	V3 u, v;
	planeBasisV(nRef, u, v);
	const double tol2 = 1e-9 * dmax(1.0, scale);
	if (refN > 128 || incN > 128) {return false;}
	V2 refFlat[128], incFlat[128];
	for (int i = 0; i < refN; ++i)
	{
		const V3 d = sub3(refPoly[i], refCenter);
		refFlat[i] = mk2(dot3v(d, u), dot3v(d, v));
	}
	V2 ref2[128], inc2[128];
	const int nr = convexHull2D(refFlat, refN, ref2, tol2);
	if (nr < 3) {return false;}
	for (int i = 0; i < incN; ++i)
	{
		const V3 d = sub3(incPoly[i], refCenter);
		incFlat[i] = mk2(dot3v(d, u), dot3v(d, v));
	}
	const int ni = convexHull2D(incFlat, incN, inc2, tol2);
	if (ni < 3) {return false;}
	const double clipEps = 1e-12 * dmax(1.0, scale);
	V2 clippedRaw[128], reduced[4];
	const int nclip = clipPolygon2D(inc2, ni, ref2, nr, clipEps, clippedRaw);
	if (nclip <= 0) {return false;}
	const int nred = reduceManifold2D(clippedRaw, nclip, reduced, tol2);
	if (nred <= 0) {return false;}
	const double h = dot3v(sub3(incCenter, refCenter), nRef);
	double depth = 0.0;
	if (givenDepth > 0.0) {depth = givenDepth;}
	else if (h < 0.0) {depth = -h;}
	if (!(depth >= 0.0) || !(depth == depth)) {depth = 0.0;}
	outCount = nred > 4 ? 4 : nred;
	for (int i = 0; i < outCount; ++i)
	{
		const V3 refPt = add3(refCenter, add3(mul3(u, reduced[i].x), mul3(v, reduced[i].y)));
		const V3 incPt = add3(refPt, mul3(nRef, h));
		const V3 pA = refIsA ? refPt : incPt;
		const V3 pB = refIsA ? incPt : refPt;
		ManifoldPoint mp;
		mp.P = pA;
		mp.Q = pB;
		mp.normal = nContact;
		mp.depth = depth;
		out[i] = mp;
	}
	outNormal = nContact;
	return outCount > 0;
}

inline double bodyScaleOf(const GpuParticle& p, const GpuPoint* geom)
{
	double lo[3] = {1e300, 1e300, 1e300};
	double hi[3] = {-1e300, -1e300, -1e300};
	bool any = false;
	const int count = (p.triCount > 0) ? p.triCount : p.hullCount;
	const int offset = (p.triCount > 0) ? p.triOffset : p.hullOffset;
	for (int i = 0; i < count; ++i)
	{
		V3 q;
		localToWorld(p, geom[offset + i], q);
		for (int d = 0; d < 3; ++d)
		{
			if (q.v[d] < lo[d]) {lo[d] = q.v[d];}
			if (q.v[d] > hi[d]) {hi[d] = q.v[d];}
			any = true;
		}
	}
	if (!any) {return 1.0;}
	double span = 0.0;
	for (int d = 0; d < 3; ++d)
	{
		const double s = hi[d] - lo[d];
		if (s > span) {span = s;}
	}
	return span > 1e-12 ? span : 1e-12;
}

inline double pointSegmentDist2V(const V3& p, const V3& a, const V3& b)
{
	const V3 ab = sub3(b, a);
	const double d = len2v3(ab);
	if (!(d > 0.0)) {return len2v3(sub3(p, a));}
	double t = dot3v(sub3(p, a), ab) / d;
	if (t < 0.0) {t = 0.0;} else if (t > 1.0) {t = 1.0;}
	const V3 q = add3(a, mul3(ab, t));
	return len2v3(sub3(p, q));
}

inline void classifyTriFeature(const GpuParticle& p, const GpuPoint* geom, int tri,
                               const V3& pointWorld, int& featureType, int& featureIndex)
{
	V3 tv[3];
	for (int k = 0; k < 3; ++k)
		localToWorld(p, geom[p.triOffset + 3 * tri + k], tv[k]);
	const double l0 = lenv3(sub3(tv[1], tv[0]));
	const double l1 = lenv3(sub3(tv[2], tv[1]));
	const double l2 = lenv3(sub3(tv[0], tv[2]));
	const double tol = 1e-5 * dmax(l0, dmax(l1, l2)) + 1e-12;
	for (int k = 0; k < 3; ++k)
	{
		if (len2v3(sub3(pointWorld, tv[k])) <= tol * tol)
		{
			featureType = FeatureVertex;
			featureIndex = k;
			return;
		}
	}
	for (int k = 0; k < 3; ++k)
	{
		const int j = (k + 1) % 3;
		if (pointSegmentDist2V(pointWorld, tv[k], tv[j]) <= tol * tol)
		{
			featureType = FeatureEdge;
			featureIndex = k;
			return;
		}
	}
	featureType = FeatureFace;
	featureIndex = tri;
}

inline void fillConvexManifold(const GpuParticle& pa, const GpuParticle& pb,
                               const GpuPoint* geom, const V3& contactNormal,
                               double contactDepth, const V3& contactP,
                               const V3& contactQ, GpuNarrowContact* out,
                               int maxOut, int& outCount)
{
	outCount = 0;
	if (maxOut <= 0) {return;}
	const double scale = dmax(bodyScaleOf(pa, geom), bodyScaleOf(pb, geom));
	const V3 n = unitv3(contactNormal);
	SupportBody bodyA;
	bodyA.p = &pa; bodyA.geom = geom; bodyA.offset = pa.triOffset; bodyA.count = pa.triCount;
	SupportBody bodyB;
	bodyB.p = &pb; bodyB.geom = geom; bodyB.offset = pb.triOffset; bodyB.count = pb.triCount;
	V3 dirA = neg3(n);
	const V3 dirB = n;
	const SupportPoly fa = supportPolygonOf(bodyA, dirA, scale);
	const SupportPoly fb = supportPolygonOf(bodyB, dirB, scale);
	bool made = false;
	if (fa.hasPolygon && fb.hasPolygon)
	{
		ManifoldPoint mps[4];
		V3 outN;
		int nmp = 0;
		if (buildFaceManifoldDevice(fa.poly, fa.np, fa.normal,
		                            fb.poly, fb.np, fb.normal,
		                            fa.area, fb.area, pa.globalId, pb.globalId,
		                            n, contactDepth, scale, mps, nmp, outN))
		{
			const int count = nmp < maxOut ? nmp : maxOut;
			for (int k = 0; k < count; ++k)
			{
				GpuNarrowContact& c = out[k];
				for (int d = 0; d < 3; ++d)
				{
					c.P[d] = mps[k].P.v[d];
					c.Q[d] = mps[k].Q.v[d];
					c.normal[d] = mps[k].normal.v[d];
				}
				c.depth = mps[k].depth;
				c.featureTypeA = FeatureFace;
				c.featureIndexA = fa.featureIndex;
				c.triangleA = fa.featureIndex;
				c.featureTypeB = FeatureFace;
				c.featureIndexB = fb.featureIndex;
				c.triangleB = fb.featureIndex;
				c.manifoldCount = count;
			}
			outCount = count;
			made = count > 0;
		}
	}
	if (!made)
	{
		GpuNarrowContact& c = out[0];
		for (int d = 0; d < 3; ++d)
		{
			c.P[d] = contactP.v[d];
			c.Q[d] = contactQ.v[d];
			c.normal[d] = n.v[d];
		}
		c.depth = contactDepth;
		c.featureTypeA = fa.featureType == FeatureNone ? FeatureSupport : fa.featureType;
		c.featureIndexA = fa.featureIndex;
		c.triangleA = (c.featureTypeA == FeatureFace) ? fa.featureIndex : -1;
		c.featureTypeB = fb.featureType == FeatureNone ? FeatureSupport : fb.featureType;
		c.featureIndexB = fb.featureIndex;
		c.triangleB = (c.featureTypeB == FeatureFace) ? fb.featureIndex : -1;
		c.manifoldCount = 1;
		outCount = 1;
	}
}

inline int spherePairContact(const GpuParticle& a, const GpuParticle& b,
                             double epsSum, GpuNarrowContact* out, int maxOut)
{
	if (maxOut <= 0) {return 0;}
	const double dx = b.centre[0] - a.centre[0];
	const double dy = b.centre[1] - a.centre[1];
	const double dz = b.centre[2] - a.centre[2];
	const double distance = std::sqrt(dx*dx + dy*dy + dz*dz);
	if (!(distance > 0.0)) {return 0;}
	const double radiusA = a.diameter / 2.0;
	const double radiusB = b.diameter / 2.0;
	const double gap = distance - (radiusA + radiusB);
	if (gap > epsSum) {return 0;}
	const V3 nrm = mk3(-dx/distance, -dy/distance, -dz/distance);
	const V3 pA = mk3(a.centre[0] - radiusA * nrm.v[0],
	                  a.centre[1] - radiusA * nrm.v[1],
	                  a.centre[2] - radiusA * nrm.v[2]);
	const V3 pB = mk3(b.centre[0] + radiusB * nrm.v[0],
	                  b.centre[1] + radiusB * nrm.v[1],
	                  b.centre[2] + radiusB * nrm.v[2]);
	GpuNarrowContact& c = out[0];
	for (int d = 0; d < 3; ++d)
	{
		c.P[d] = pA.v[d];
		c.Q[d] = pB.v[d];
		c.normal[d] = nrm.v[d];
	}
	c.depth = (gap < 0.0) ? -gap : 0.0;
	c.featureTypeA = FeatureSphere; c.featureIndexA = 0; c.triangleA = -1;
	c.featureTypeB = FeatureSphere; c.featureIndexB = 0; c.triangleB = -1;
	c.manifoldCount = 1;
	return 1;
}

inline void worldTriVerts(const GpuParticle& p, const GpuPoint* geom, int tri,
                         V3 v[3])
{
	for (int k = 0; k < 3; ++k)
		localToWorld(p, geom[p.triOffset + 3 * tri + k], v[k]);
}

/* Port of serial hardenNormal: when witness points coincide (touching or
 * overlapping triangle pair), derive the normal from triangle A's winding,
 * fall back to B if A is degenerate, and orient it from B toward A. */
inline void hardenTriangleNormal(const GpuParticle& a, const GpuParticle& b,
                                 const GpuPoint* geom, int ta, int tb,
                                 double pairDistance, const V3& fallback,
                                 double out[3])
{
	V3 va[3], vb[3];
	worldTriVerts(a, geom, ta, va);
	worldTriVerts(b, geom, tb, vb);
	double edgeScale2 = 0.0;
	for (int side = 0; side < 2; ++side)
	{
		const V3* tv = (side == 0) ? va : vb;
		for (int k = 0; k < 3; ++k)
		{
			const V3 d = sub3(tv[(k + 1) % 3], tv[k]);
			edgeScale2 += len2v3(d);
		}
	}
	if (pairDistance > 1e-12 * std::sqrt(edgeScale2 + 1e-300))
	{
		for (int d = 0; d < 3; ++d) {out[d] = fallback.v[d];}
		return;
	}
	const V3 cA = mul3(add3(add3(va[0], va[1]), va[2]), 1.0 / 3.0);
	const V3 cB = mul3(add3(add3(vb[0], vb[1]), vb[2]), 1.0 / 3.0);
	const V3 axis = sub3(cA, cB);
	V3 n = cross3v(sub3(va[1], va[0]), sub3(va[2], va[0]));
	double len = lenv3(n);
	if (!(len > 0.0))
	{
		n = cross3v(sub3(vb[1], vb[0]), sub3(vb[2], vb[0]));
		len = lenv3(n);
	}
	if (len > 0.0)
	{
		n = mul3(n, 1.0 / len);
		if (dot3v(n, axis) < 0.0) {n = neg3(n);}
		for (int d = 0; d < 3; ++d) {out[d] = n.v[d];}
		return;
	}
	const double alen = lenv3(axis);
	if (alen > 0.0)
	{
		for (int d = 0; d < 3; ++d) {out[d] = axis.v[d] / alen;}
		return;
	}
	for (int d = 0; d < 3; ++d) {out[d] = fallback.v[d];}
}

static const int kGpuMeshMaxClusters = 8;
static const int kGpuMeshMaxClusterVerts = 64;
static const int kGpuMeshMaxFacePairs = 8;
static const int kGpuMeshMaxStoredContacts = 64;

struct MeshCluster
{
	V3 normal;
	V3 point;
	int minTri;
	int nv;
	V3 verts[kGpuMeshMaxClusterVerts];
};

struct MeshFacePair
{
	int ca;
	int cb;
	int first;
};

struct MeshFaceGroupOut
{
	int first;
	int count;
	GpuNarrowContact pts[4];
};

inline bool worldTriRawNormal(const GpuParticle& p, const GpuPoint* geom, int tri,
                              V3 v[3], V3& n)
{
	worldTriVerts(p, geom, tri, v);
	n = cross3v(sub3(v[1], v[0]), sub3(v[2], v[0]));
	const double l = lenv3(n);
	if (!(l > 1e-300)) {return false;}
	n = mul3(n, 1.0 / l);
	return true;
}

inline int addTriangleCluster(const GpuParticle& p, const GpuPoint* geom, int tri,
                              const V3& n, const V3 v[3], MeshCluster* clusters,
                              int& clusterCount, double planeTol, double dedupeTol)
{
	(void)p;
	for (int c = 0; c < clusterCount; ++c)
	{
		MeshCluster& cl = clusters[c];
		if (dfabs(dot3v(n, cl.normal)) < 0.999) {continue;}
		if (dfabs(dot3v(sub3(v[0], cl.point), cl.normal)) > planeTol) {continue;}
		int newIdx[3] = {-1, -1, -1};
		int newCount = 0;
		for (int k = 0; k < 3; ++k)
		{
			bool found = false;
			for (int j = 0; j < cl.nv && !found; ++j)
				if (len2v3(sub3(cl.verts[j], v[k])) <= dedupeTol * dedupeTol)
					found = true;
			for (int j = 0; j < newCount && !found; ++j)
				if (len2v3(sub3(v[newIdx[j]], v[k])) <= dedupeTol * dedupeTol)
					found = true;
			if (!found)
			{
				if (cl.nv + newCount >= kGpuMeshMaxClusterVerts) {return -1;}
				newIdx[newCount++] = k;
			}
		}
		for (int j = 0; j < newCount; ++j)
			cl.verts[cl.nv++] = v[newIdx[j]];
		if (tri < cl.minTri) {cl.minTri = tri;}
		return c;
	}
	if (clusterCount >= kGpuMeshMaxClusters) {return -1;}
	MeshCluster& cl = clusters[clusterCount];
	cl.normal = n;
	cl.point = v[0];
	cl.minTri = tri;
	cl.nv = 0;
	for (int k = 0; k < 3; ++k)
	{
		bool dup = false;
		for (int j = 0; j < cl.nv; ++j)
			if (len2v3(sub3(cl.verts[j], v[k])) <= dedupeTol * dedupeTol)
				{dup = true; break;}
		if (!dup)
		{
			if (cl.nv >= kGpuMeshMaxClusterVerts) {return -1;}
			cl.verts[cl.nv++] = v[k];
		}
	}
	clusterCount++;
	return clusterCount - 1;
}

/* Build serial-equivalent mesh-pair contacts: candidate coplanar face
 * clusters are clipped into up-to-4-point manifolds; remaining triangle
 * contacts pass through as classified single points. Fixed caps fail closed
 * to single contacts (no partial clipped polygons). */
inline int buildMeshPairContacts(const GpuParticle& a, const GpuParticle& b,
                                 const GpuPoint* geom, double epsSum,
                                 GpuNarrowContact* out, int maxOut)
{
	MeshCluster clA[kGpuMeshMaxClusters];
	MeshCluster clB[kGpuMeshMaxClusters];
	int nclA = 0, nclB = 0;
	MeshFacePair facePairs[kGpuMeshMaxFacePairs];
	int nFacePairs = 0;
	GpuNarrowContact stored[kGpuMeshMaxStoredContacts];
	unsigned char consumed[kGpuMeshMaxStoredContacts];
	int storedCa[kGpuMeshMaxStoredContacts];
	int storedCb[kGpuMeshMaxStoredContacts];
	int ns = 0;
	for (int k = 0; k < kGpuMeshMaxStoredContacts; ++k)
	{
		consumed[k] = 0;
		storedCa[k] = -1;
		storedCb[k] = -1;
	}

	const double scale = dmax(bodyScaleOf(a, geom), bodyScaleOf(b, geom));
	const double planeTol = 1e-4 * scale;
	const double dedupeTol = 1e-6 * scale;
	const int ntA = a.triCount / 3;
	const int ntB = b.triCount / 3;
	int contactIndex = 0;

	for (int ta = 0; ta < ntA; ++ta)
	{
		SupportBody sa;
		sa.p = &a; sa.geom = geom; sa.offset = a.triOffset + 3 * ta; sa.count = 3;
		for (int tb = 0; tb < ntB; ++tb)
		{
			SupportBody sb;
			sb.p = &b; sb.geom = geom; sb.offset = b.triOffset + 3 * tb; sb.count = 3;
			const DeviceConvexContact r = convexContactDevice(sa, sb);
			if (!(r.intersecting || r.distance <= epsSum)) {continue;}
			const int thisIndex = contactIndex++;

			V3 va[3], vb[3], na, nb;
			const bool hasA = worldTriRawNormal(a, geom, ta, va, na);
			const bool hasB = worldTriRawNormal(b, geom, tb, vb, nb);
			double hardened[3];
			hardenTriangleNormal(a, b, geom, ta, tb,
			                     r.intersecting ? 0.0 : r.distance,
			                     r.normal, hardened);
			V3 cn = mk3(hardened[0], hardened[1], hardened[2]);
			const double cnLen = lenv3(cn);
			if (cnLen > 0.0) {cn = mul3(cn, 1.0 / cnLen);}

			int ca = -1;
			int cb = -1;
			if (hasA && hasB &&
			    dfabs(dot3v(na, nb)) >= 0.95 &&
			    (cnLen == 0.0 ||
			     (dfabs(dot3v(cn, na)) >= 0.95 && dfabs(dot3v(cn, nb)) >= 0.95)))
			{
				ca = addTriangleCluster(a, geom, ta, na, va, clA, nclA,
				                        planeTol, dedupeTol);
				cb = addTriangleCluster(b, geom, tb, nb, vb, clB, nclB,
				                        planeTol, dedupeTol);
				if (ca >= 0 && cb >= 0)
				{
					int found = -1;
					for (int f = 0; f < nFacePairs; ++f)
						if (facePairs[f].ca == ca && facePairs[f].cb == cb)
							{found = f; break;}
					if (found < 0)
					{
						if (nFacePairs >= kGpuMeshMaxFacePairs)
						{
							ca = -1; cb = -1;
						}
						else
						{
							facePairs[nFacePairs].ca = ca;
							facePairs[nFacePairs].cb = cb;
							facePairs[nFacePairs].first = thisIndex;
							nFacePairs++;
						}
					}
				}
				else
				{
					ca = -1; cb = -1;
				}
			}

			if (ns >= kGpuMeshMaxStoredContacts)
			{
				continue; /* truncated: caps are explicit and fail closed */
			}
			GpuNarrowContact& c = stored[ns];
			for (int d = 0; d < 3; ++d)
			{
				c.P[d] = r.pointA.v[d];
				c.Q[d] = r.pointB.v[d];
				c.normal[d] = hardened[d];
			}
			c.depth = 0.0;
			c.featureTypeA = FeatureNone;
			c.featureIndexA = -1;
			c.triangleA = ta;
			c.featureTypeB = FeatureNone;
			c.featureIndexB = -1;
			c.triangleB = tb;
			classifyTriFeature(a, geom, ta, r.pointA, c.featureTypeA, c.featureIndexA);
			classifyTriFeature(b, geom, tb, r.pointB, c.featureTypeB, c.featureIndexB);
			c.manifoldCount = 1;
			storedCa[ns] = ca;
			storedCb[ns] = cb;
			consumed[ns] = 0;
			ns++;
		}
	}

	/* Build any valid face-pair manifolds; failed groups leave their contacts
	 * unconsumed so they fall back to classified single contacts. */
	MeshFaceGroupOut groups[kGpuMeshMaxFacePairs];
	int nGroups = 0;
	for (int f = 0; f < nFacePairs; ++f)
	{
		const MeshCluster& ca = clA[facePairs[f].ca];
		const MeshCluster& cb = clB[facePairs[f].cb];
		V3 polyA[64], polyB[64];
		double areaA = 0.0, areaB = 0.0;
		const int npA = hullPointsOnPlaneV(ca.verts, ca.nv, ca.normal, ca.point,
		                                   scale, polyA, areaA);
		const int npB = hullPointsOnPlaneV(cb.verts, cb.nv, cb.normal, cb.point,
		                                   scale, polyB, areaB);
		if (npA < 3 || npB < 3 ||
		    areaA <= 1e-18 * scale * scale || areaB <= 1e-18 * scale * scale)
			continue;
		V3 normalA = unitv3(ca.normal);
		V3 normalB = unitv3(cb.normal);
		const V3 sep = sub3(mk3(b.com[0], b.com[1], b.com[2]),
		                    mk3(a.com[0], a.com[1], a.com[2]));
		if (len2v3(sep) > 0.0)
		{
			const V3 sepU = unitv3(sep);
			if (dot3v(normalA, sepU) < 0.0) {normalA = neg3(normalA);}
			if (dot3v(normalB, sepU) > 0.0) {normalB = neg3(normalB);}
		}
		if (dfabs(dot3v(normalA, normalB)) < 0.95) {continue;}
		ManifoldPoint mps[4];
		V3 outN;
		int nmp = 0;
		if (!buildFaceManifoldDevice(polyA, npA, normalA, polyB, npB, normalB,
		                             areaA, areaB, a.globalId, b.globalId,
		                             normalB, -1.0, scale, mps, nmp, outN))
			continue;
		if (nmp <= 0) {continue;}
		MeshFaceGroupOut& go = groups[nGroups++];
		go.first = facePairs[f].first;
		go.count = nmp < 4 ? nmp : 4;
		for (int k = 0; k < go.count; ++k)
		{
			GpuNarrowContact& c = go.pts[k];
			for (int d = 0; d < 3; ++d)
			{
				c.P[d] = mps[k].P.v[d];
				c.Q[d] = mps[k].Q.v[d];
				c.normal[d] = mps[k].normal.v[d];
			}
			c.depth = mps[k].depth;
			c.featureTypeA = FeatureFace;
			c.featureIndexA = ca.minTri;
			c.triangleA = ca.minTri;
			c.featureTypeB = FeatureFace;
			c.featureIndexB = cb.minTri;
			c.triangleB = cb.minTri;
			c.manifoldCount = go.count;
		}
		for (int sidx = 0; sidx < ns; ++sidx)
			if (storedCa[sidx] == facePairs[f].ca &&
			    storedCb[sidx] == facePairs[f].cb)
				consumed[sidx] = 1;
	}

	/* Merge manifold groups and singles in first-contact order. Groups are
	 * discovered in increasing first-contact order, matching serial stable
	 * sorting by Group::first. */
	int outCount = 0;
	int gi = 0;
	for (int sidx = 0; sidx < ns; ++sidx)
	{
		/* stored index == contact order until the explicit storage cap */
		if (gi < nGroups && groups[gi].first == sidx)
		{
			if (outCount + groups[gi].count > maxOut) {return outCount;}
			for (int k = 0; k < groups[gi].count; ++k)
				out[outCount++] = groups[gi].pts[k];
			gi++;
		}
		if (consumed[sidx]) {continue;}
		if (outCount >= maxOut) {return outCount;}
		out[outCount++] = stored[sidx];
	}
	return outCount;
}

/* model: 0 sphere, 1 convex, 2 brute-force triangle path. */
inline int narrowPhasePair(const GpuParticle& a, const GpuParticle& b,
                           const GpuPoint* geom, int model, double epsSum,
                           GpuNarrowContact* out, int maxOut)
{
	if (maxOut <= 0) {return 0;}
	if (a.isMesh && b.isMesh && a.globalId != 0 && a.globalId == b.globalId)
		return 0; /* convex-decomposition seam guard, matching serial */
	if (!a.isMesh && !b.isMesh)
	{
		if (model != 0) {return 0;} /* Sphere model only */
		return spherePairContact(a, b, epsSum, out, maxOut);
	}
	if (a.isMesh != b.isMesh)
		return 0;

	if (model == 1 && a.isConvex && b.isConvex && a.hullCount >= 3 && b.hullCount >= 3)
	{
		SupportBody sa;
		sa.p = &a; sa.geom = geom; sa.offset = a.hullOffset; sa.count = a.hullCount;
		SupportBody sb;
		sb.p = &b; sb.geom = geom; sb.offset = b.hullOffset; sb.count = b.hullCount;
		const DeviceConvexContact r = convexContactDevice(sa, sb);
		if (!(r.intersecting || r.distance <= epsSum)) {return 0;}
		int count = 0;
		const double depth = r.intersecting ? r.depth : 0.0;
		fillConvexManifold(a, b, geom, r.normal, depth, r.pointA, r.pointB,
		                   out, maxOut, count);
		return count;
	}

	/* Triangle-soup mesh path with per-pair face clustering + manifold clipping
	 * matching serial buildMeshManifoldsImpl. shortcut: no per-triangle
	 * AABB/BVH pruning on device; add a device BVH/AABB sweep for large meshes. */
	return buildMeshPairContacts(a, b, geom, epsSum, out, maxOut);
}

}  // namespace device
#ifdef _OPENMP
#pragma omp end declare target
#endif

}  // namespace gpu
}  // namespace delta

#endif  // DELTA_DIM3_BACKENDS_GPU_GPU_CONTACT_KERNELS_H_
