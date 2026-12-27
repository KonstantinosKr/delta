/*
 * Device-side helpers and POD state for the GPU DEM backend.
 *
 * Everything in this file is plain C++17 scalar arithmetic wrapped in an
 * OpenMP declare-target region, so the same kernels run either on an offload
 * device (DELTA_GPU_BACKEND=OPENMP) or on the host fallback path.
 */
#ifndef DELTA_DIM3_BACKENDS_GPU_GPU_DEM_KERNELS_H_
#define DELTA_DIM3_BACKENDS_GPU_GPU_DEM_KERNELS_H_

#include <cmath>

namespace delta {
namespace gpu {

struct GpuContactParams
{
	double kn;
	double damping;
	double kt;
	double muStatic;
	double muDynamic;
	double muRolling;
	double stabilityFraction;
	int persistentLaw;
};

/* Local (body-reference-frame, COM-relative) mesh vertex. World position is
 * computed on the fly as com + orientation * p, matching serial Engine's
 * updateVertices() without uploading fresh world coordinates each step. */
struct GpuPoint
{
	double p[3];
};

/* Particle state copied from ParticleRecord into one flat, device-mappable
 * struct. next-state fields keep the parallel force pass race-free: every
 * particle reads its own and its partners' pre-force state and writes only its
 * own next arrays. */
struct GpuParticle
{
	double centre[3];
	double com[3];
	double linear[3];
	double angular[3];
	double refAngular[3];
	double orientation[9];

	double radius;
	double diameter;
	double epsilon;
	double halo;
	double mass;
	double invMass;
	double inertia[9];
	double invInertia[9];

	double linearNext[3];
	double refAngularNext[3];
	double forceMagnitude;
	double wallImpulse;

	int globalId;
	int friction;
	int isObstacle;
	int isMesh;
	int isConvex;
	int triOffset;
	int triCount;      /* soup vertices = 3 * triangle count */
	int hullOffset;
	int hullCount;     /* strict convex-hull support vertices */
};

/* One contact point inside a pair's contact list (up to kMaxContactsPerPair).
 * normal is the raw normal from body B (pair j) toward body A (pair i),
 * matching detection::sphere()/bf()/convexContact(); persistent state is
 * canonical (global-id/local-index ordering). */
struct GpuContact
{
	int pairIndex;
	double point[3];
	double normal[3];
	double depth;
	int friction;
	int featureTypeA;
	int featureIndexA;
	int triangleA;
	int featureTypeB;
	int featureIndexB;
	int triangleB;
	int manifoldId;
	int manifoldCount;

	double xi0;
	double xi1;
	double t1[3];
	double t2[3];
	double normalForce;
	double previousNormalForce;
	int slipping;
};

/* Contact-cache entry from the previous step, ordered by pairIndex. */
struct GpuPrevContact
{
	int pairIndex;
	double point[3];
	double canonicalNormal[3];
	double depth;
	int friction;
	int featureTypeA;
	int featureIndexA;
	int triangleA;
	int featureTypeB;
	int featureIndexB;
	int triangleB;
	int manifoldCount;

	double xi0;
	double xi1;
	double t1[3];
	double t2[3];
	double normalForce;
	double previousNormalForce;
	int slipping;
	int active;
};

#ifdef _OPENMP
#pragma omp declare target
#endif
namespace device {

inline double dot3(const double a[3], const double b[3])
{
	return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

inline void cross3(const double a[3], const double b[3], double out[3])
{
	out[0] = a[1]*b[2] - a[2]*b[1];
	out[1] = a[2]*b[0] - a[0]*b[2];
	out[2] = a[0]*b[1] - a[1]*b[0];
}

inline void normalize3(const double in[3], double out[3])
{
	const double len2 = dot3(in, in);
	if (len2 > 1e-30)
	{
		const double inv = 1.0 / std::sqrt(len2);
		out[0] = in[0] * inv;
		out[1] = in[1] * inv;
		out[2] = in[2] * inv;
	}
	else
	{
		out[0] = 0.0;
		out[1] = 0.0;
		out[2] = 1.0;
	}
}

inline void tangentBasis(const double n[3], double t1[3], double t2[3])
{
	double r[3];
	if (std::fabs(n[0]) <= 0.9) { r[0] = 1.0; r[1] = 0.0; r[2] = 0.0; }
	else { r[0] = 0.0; r[1] = 1.0; r[2] = 0.0; }
	double raw1[3], raw2[3];
	cross3(n, r, raw1);
	normalize3(raw1, t1);
	cross3(n, t1, raw2);
	normalize3(raw2, t2);
}

inline double inverseMassOf(double m)
{
	return (std::isfinite(m) && m > 0.0) ? (1.0 / m) : 0.0;
}

inline double reducedMassOf(double mA, double mB)
{
	const double invSum = inverseMassOf(mA) + inverseMassOf(mB);
	return (invSum > 0.0) ? (1.0 / invSum) : 0.0;
}

inline double normalForce(double depth, double ma, double closingVelocity,
                          const GpuContactParams& p, int manifoldCount = 1)
{
	const int n = (manifoldCount > 0) ? manifoldCount : 1;
	const double scale = 1.0 / static_cast<double>(n);
	const double knPoint = p.kn * scale;
	const double dampingPoint = p.damping * scale;
	double fn = knPoint * depth +
	            2.0 * dampingPoint * std::sqrt(knPoint * ma) * closingVelocity;
	if (!(fn > 0.0)) fn = 0.0;
	return fn;
}

inline void expmap(double Omega1, double Omega2, double Omega3,
                   double& Lambda1, double& Lambda2, double& Lambda3,
                   double& Lambda4, double& Lambda5, double& Lambda6,
                   double& Lambda7, double& Lambda8, double& Lambda9)
{
	double angsq, sx, cx, v0, v1, v2, v01, v02, v12, s0, s1, s2;

	v0 = Omega1 * Omega1;
	v1 = Omega2 * Omega2;
	v2 = Omega3 * Omega3;

	angsq = v0 + v1 + v2;

	if (angsq < 3.0461741978671E-02)
	{
		sx = 1.0 +
		(-1.666666666666667E-1 +
		(8.333333333333333E-3 +
		(-1.984126984126984E-4 +
		(2.755731922398589E-6 +
		(-2.505210838544172E-8 +
		 1.605904383682161E-10 * angsq
		)*angsq
		)*angsq
		)*angsq
		)*angsq
		)*angsq;
		cx = 0.5 +
		(-4.166666666666667E-2 +
		(1.388888888888889E-3 +
		(-2.480158730158730E-5 +
		(2.755731922398589E-7 +
		(-2.087675698786810E-9 +
		 1.147074559772972E-11 * angsq
		)*angsq
		)*angsq
		)*angsq
		)*angsq
		)*angsq;
	}
	else
	{
		double t, s, c;
		t = angsq;
		angsq = std::sqrt(angsq);
		s = std::sin(angsq);
		c = std::cos(angsq);
		sx = s / angsq;
		cx = (1.0 - c) / t;
	}

	v01 = Omega1 * Omega2;
	v02 = Omega1 * Omega3;
	v12 = Omega2 * Omega3;
	s0 = sx * Omega1;
	s1 = sx * Omega2;
	s2 = sx * Omega3;

	Lambda1 = -cx*(v2+v1);
	Lambda2 = cx*v01;
	Lambda3 = cx*v02;
	Lambda4 = Lambda2;
	Lambda5 = -cx*(v2+v0);
	Lambda6 = cx*v12;
	Lambda7 = Lambda3;
	Lambda8 = Lambda6;
	Lambda9 = -cx*(v1+v0);
	Lambda1 += 1.0;
	Lambda2 += s2;
	Lambda3 -= s1;
	Lambda4 -= s2;
	Lambda5 += 1.0;
	Lambda6 += s0;
	Lambda7 += s1;
	Lambda8 -= s0;
	Lambda9 += 1.0;
}

inline void orthonormalizeRotation(double R[9])
{
	double c0[3] = {R[0], R[1], R[2]};
	double c1[3] = {R[3], R[4], R[5]};

	const double n0 = std::sqrt(c0[0]*c0[0] + c0[1]*c0[1] + c0[2]*c0[2]);
	if (!(n0 > 0.0))
	{
		R[0]=1; R[1]=0; R[2]=0; R[3]=0; R[4]=1; R[5]=0; R[6]=0; R[7]=0; R[8]=1;
		return;
	}
	for (int d = 0; d < 3; ++d) c0[d] /= n0;

	const double d01 = c0[0]*c1[0] + c0[1]*c1[1] + c0[2]*c1[2];
	for (int d = 0; d < 3; ++d) c1[d] -= d01 * c0[d];
	const double n1 = std::sqrt(c1[0]*c1[0] + c1[1]*c1[1] + c1[2]*c1[2]);
	if (!(n1 > 0.0))
	{
		R[0]=1; R[1]=0; R[2]=0; R[3]=0; R[4]=1; R[5]=0; R[6]=0; R[7]=0; R[8]=1;
		return;
	}
	for (int d = 0; d < 3; ++d) c1[d] /= n1;

	const double c2[3] = {
		c0[1]*c1[2] - c0[2]*c1[1],
		c0[2]*c1[0] - c0[0]*c1[2],
		c0[0]*c1[1] - c0[1]*c1[0]
	};

	R[0] = c0[0]; R[1] = c0[1]; R[2] = c0[2];
	R[3] = c1[0]; R[4] = c1[1]; R[5] = c1[2];
	R[6] = c2[0]; R[7] = c2[1]; R[8] = c2[2];
}

inline void updateRotationMatrix(const double refAngular[3],
                                 double rotation[9],
                                 double angular[3],
                                 double step)
{
	double DL[9], rot0[9];
	expmap(step*refAngular[0], step*refAngular[1], step*refAngular[2],
	       DL[0], DL[1], DL[2], DL[3], DL[4], DL[5], DL[6], DL[7], DL[8]);

	for (int k = 0; k < 9; ++k) rot0[k] = rotation[k];

	rotation[0] = rot0[0]*DL[0]+rot0[3]*DL[1]+rot0[6]*DL[2];
	rotation[1] = rot0[1]*DL[0]+rot0[4]*DL[1]+rot0[7]*DL[2];
	rotation[2] = rot0[2]*DL[0]+rot0[5]*DL[1]+rot0[8]*DL[2];
	rotation[3] = rot0[0]*DL[3]+rot0[3]*DL[4]+rot0[6]*DL[5];
	rotation[4] = rot0[1]*DL[3]+rot0[4]*DL[4]+rot0[7]*DL[5];
	rotation[5] = rot0[2]*DL[3]+rot0[5]*DL[4]+rot0[8]*DL[5];
	rotation[6] = rot0[0]*DL[6]+rot0[3]*DL[7]+rot0[6]*DL[8];
	rotation[7] = rot0[1]*DL[6]+rot0[4]*DL[7]+rot0[7]*DL[8];
	rotation[8] = rot0[2]*DL[6]+rot0[5]*DL[7]+rot0[8]*DL[8];

	orthonormalizeRotation(rotation);

	angular[0] = rotation[0]*refAngular[0]+rotation[3]*refAngular[1]+rotation[6]*refAngular[2];
	angular[1] = rotation[1]*refAngular[0]+rotation[4]*refAngular[1]+rotation[7]*refAngular[2];
	angular[2] = rotation[2]*refAngular[0]+rotation[5]*refAngular[1]+rotation[8]*refAngular[2];
}

/* Same midpoint/trapezoidal angular update as dynamics::updateAngular, using
 * the full 3x3 inertia/inverse tensor stored on GpuParticle. */
inline void updateAngular(double refAngular[3],
                          const double rotation[9],
                          const double inertia[9],
                          const double inverse[9],
                          const double torque[3],
                          double step)
{
	const double half = 0.5 * step;
	double T[3];
	double DL[9];
	double A[3];
	double B[3];

	T[0] = rotation[0]*torque[0]+rotation[1]*torque[1]+rotation[2]*torque[2];
	T[1] = rotation[3]*torque[0]+rotation[4]*torque[1]+rotation[5]*torque[2];
	T[2] = rotation[6]*torque[0]+rotation[7]*torque[1]+rotation[8]*torque[2];

	expmap(-half*refAngular[0], -half*refAngular[1], -half*refAngular[2],
	       DL[0], DL[1], DL[2], DL[3], DL[4], DL[5], DL[6], DL[7], DL[8]);

	A[0] = inertia[0]*refAngular[0]+inertia[3]*refAngular[1]+inertia[6]*refAngular[2];
	A[1] = inertia[1]*refAngular[0]+inertia[4]*refAngular[1]+inertia[7]*refAngular[2];
	A[2] = inertia[2]*refAngular[0]+inertia[5]*refAngular[1]+inertia[8]*refAngular[2];

	B[0] = DL[0]*A[0]+DL[3]*A[1]+DL[6]*A[2];
	B[1] = DL[1]*A[0]+DL[4]*A[1]+DL[7]*A[2];
	B[2] = DL[2]*A[0]+DL[5]*A[1]+DL[8]*A[2];

	B[0] = B[0] + half*T[0];
	B[1] = B[1] + half*T[1];
	B[2] = B[2] + half*T[2];

	A[0] = inverse[0]*B[0]+inverse[3]*B[1]+inverse[6]*B[2];
	A[1] = inverse[1]*B[0]+inverse[4]*B[1]+inverse[7]*B[2];
	A[2] = inverse[2]*B[0]+inverse[5]*B[1]+inverse[8]*B[2];

	B[0] = inertia[0]*A[0]+inertia[3]*A[1]+inertia[6]*A[2];
	B[1] = inertia[1]*A[0]+inertia[4]*A[1]+inertia[7]*A[2];
	B[2] = inertia[2]*A[0]+inertia[5]*A[1]+inertia[8]*A[2];

	T[0] -= A[1]*B[2] - A[2]*B[1];
	T[1] -= A[2]*B[0] - A[0]*B[2];
	T[2] -= A[0]*B[1] - A[1]*B[0];

	T[0] *= step;
	T[1] *= step;
	T[2] *= step;

	refAngular[0] = refAngular[0] + inverse[0]*T[0]+inverse[3]*T[1]+inverse[6]*T[2];
	refAngular[1] = refAngular[1] + inverse[1]*T[0]+inverse[4]*T[1]+inverse[7]*T[2];
	refAngular[2] = refAngular[2] + inverse[2]*T[0]+inverse[5]*T[1]+inverse[8]*T[2];
}

}  // namespace device
#ifdef _OPENMP
#pragma omp end declare target
#endif

}  // namespace gpu
}  // namespace delta

#endif  // DELTA_DIM3_BACKENDS_GPU_GPU_DEM_KERNELS_H_
