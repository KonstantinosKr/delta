/*
 The MIT License (MIT)
 
 Copyright (c) 2015 Konstantinos Krestenitis
 
 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:
 
 The above copyright notice and this permission notice shall be included in all
 copies or substantial portions of the Software.
 
 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 SOFTWARE.
 */


#include "penalty.h"

#include <memory>
#include "core/Parallel.h"
#include "dim3/contact/detection/hardennormal.h"

namespace {
  static std::vector<int> _numberOfNewtonIterations(MaxNumberOfNewtonIterations+1);
  static std::vector<std::vector<iREAL>> _errorGlobalTracker;

  /* Reused per-thread scratch for the outer-triangle loops. Each thread only
   * touches its own buffers and every inner iteration overwrites the slots it
   * reads, so results stay deterministic while the heap allocations happen at
   * most once per thread and partner mesh size. */
  struct Scratch {
    std::vector<iREAL> xPA, yPA, zPA, xPB, yPB, zPB, d;
    std::unique_ptr<bool[]> failed;
    int failedCapacity = 0;
    void ensure(int n) {
      if (static_cast<int>(xPA.size()) < n) {
        xPA.resize(n); yPA.resize(n); zPA.resize(n);
        xPB.resize(n); yPB.resize(n); zPB.resize(n); d.resize(n);
      }
      if (n > failedCapacity) {
        failed.reset(new bool[n]);
        failedCapacity = n;
      }
    }
  };
  thread_local Scratch threadScratch;

  /* Reject triangles whose angle at vertex 0 satisfies sin(theta) <= 1e-12
   * (sin^2 <= 1e-24). Normalising both edges first makes the test independent
   * of triangle scale (no overflow at huge edges, no false fallback at small
   * scales). Rounded collinear vertices have sin ~1e-17 and still fall back,
   * while valid thin triangles keep altitude/base above ~1e-12: with altitude
   * h to the longest edge L, sin(theta at vertex 0) >= h/L, so the aspect
   * cutoff is L/h ~ 1e12 (triangles with height/base >= 1e-10 pass easily). */
  static const iREAL kDegenerateSin2Tol = 1e-24;
  /* Closest points at roundoff-level separation are touching; fall back to
   * brute force so hybrid/bf results are bit-identical. */
  static const iREAL kNearZeroDistanceTol = 1e-12;

  static bool isDegenerateArea(const iREAL BA[3], const iREAL CA[3]) {
    const iREAL la = std::sqrt(DOT(BA,BA));
    const iREAL lc = std::sqrt(DOT(CA,CA));
    if (!(la > 0.0) || !(lc > 0.0)) return true;
    const iREAL u[3] = {BA[0]/la, BA[1]/la, BA[2]/la};
    const iREAL v[3] = {CA[0]/lc, CA[1]/lc, CA[2]/lc};
    const iREAL N[3] = {u[1]*v[2]-u[2]*v[1],
                        u[2]*v[0]-u[0]*v[2],
                        u[0]*v[1]-u[1]*v[0]};
    return DOT(N,N) <= kDegenerateSin2Tol;
  }

  static bool isNearZeroDistance(iREAL xPA, iREAL yPA, iREAL zPA,
                                 iREAL xPB, iREAL yPB, iREAL zPB,
                                 iREAL s2) {
    const iREAL dx = xPA - xPB, dy = yPA - yPB, dz = zPA - zPB;
    return dx*dx + dy*dy + dz*dz <=
           kNearZeroDistanceTol * kNearZeroDistanceTol * s2;
  }
}

void delta::contact::detection::cleanPenaltyStatistics() {
  DELTA_OMP_SIMD
  for(int i=0; i<MaxNumberOfNewtonIterations+1; i++) {
    _numberOfNewtonIterations[i] = 0;
  }

  _errorGlobalTracker.clear();
}

std::vector<int> delta::contact::detection::getPenaltyIterationStatistics() {
  return _numberOfNewtonIterations;
}

std::vector<std::vector<iREAL>> delta::contact::detection::getPenaltyErrorStatistics() {
  return _errorGlobalTracker;
}

std::vector<delta::contact::contactpoint> delta::contact::detection::penaltyStat(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfTrianglesOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int       particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfTrianglesOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int       particleB)
{
  std::vector<contactpoint> result;

  const int scratchSize = numberOfTrianglesOfGeometryB * 3 + 3;
  threadScratch.ensure(scratchSize);
  iREAL* xPA = threadScratch.xPA.data();
  iREAL* yPA = threadScratch.yPA.data();
  iREAL* zPA = threadScratch.zPA.data();
  iREAL* xPB = threadScratch.xPB.data();
  iREAL* yPB = threadScratch.yPB.data();
  iREAL* zPB = threadScratch.zPB.data();
  iREAL* d = threadScratch.d.data();

  std::vector<std::vector<iREAL>> v;
  for (int iA = 0; iA<numberOfTrianglesOfGeometryA*3; iA+=3)
  {
    __attribute__ ((aligned(byteAlignment))) const iREAL MaxError = (epsilonA+epsilonB) / 16.0;
    #if defined(__INTEL_COMPILER)
      #pragma forceinline recursive
    #endif
    for (int iB = 0; iB<numberOfTrianglesOfGeometryB*3; iB+=3)
    {
      __attribute__ ((aligned(byteAlignment))) int numberOfNewtonIterationsRequired = 0;

      penaltySolver(	xCoordinatesOfPointsOfGeometryA+(iA),
					yCoordinatesOfPointsOfGeometryA+(iA),
					zCoordinatesOfPointsOfGeometryA+(iA),
					xCoordinatesOfPointsOfGeometryB+(iB),
					yCoordinatesOfPointsOfGeometryB+(iB),
					zCoordinatesOfPointsOfGeometryB+(iB),
					xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB],
					MaxError,
					numberOfNewtonIterationsRequired);

      _numberOfNewtonIterations[numberOfNewtonIterationsRequired]++;

      d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    __attribute__ ((aligned(byteAlignment))) std::vector<contactpoint> nearestContactPoint;
    __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);

    for(int iB=0; iB<numberOfTrianglesOfGeometryB*3; iB+=3)
    {
	  if (d[iB] <= epsilonMargin)
	  {
		contactpoint cp(xPA[iB], yPA[iB], zPA[iB], epsilonA, particleA, xPB[iB], yPB[iB], zPB[iB], epsilonB, particleB, frictionA && frictionB);
		hardenNormal(cp,
		            xCoordinatesOfPointsOfGeometryA+(iA), yCoordinatesOfPointsOfGeometryA+(iA), zCoordinatesOfPointsOfGeometryA+(iA),
		            xCoordinatesOfPointsOfGeometryB+(iB), yCoordinatesOfPointsOfGeometryB+(iB), zCoordinatesOfPointsOfGeometryB+(iB),
		            d[iB]);
		nearestContactPoint.push_back(cp);
	  }
    }

	for(int xx=0; xx < nearestContactPoint.size(); xx++)
	result.push_back(nearestContactPoint[xx]);
  }
  return result;
}

std::vector<delta::contact::contactpoint> delta::contact::detection::penalty(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfTrianglesOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int	  	  particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfTrianglesOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int		  particleB
)
{
  #if defined(__INTEL_COMPILER)
  __assume_aligned(xCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryA, byteAlignment);

  __assume_aligned(xCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryB, byteAlignment);
  #endif

  //convert to number of points
  int numberOfTrianglesA = numberOfTrianglesOfGeometryA * 3;
  int numberOfTrianglesB = numberOfTrianglesOfGeometryB * 3;

  /* One slot per triangle of A. Each iA writes only its own slot, so the loop
   * needs no lock and the sweep at the end keeps the order of the serial run -
   * which is what fixes the floating-point accumulation order downstream. */
  std::vector<std::vector<contactpoint>> perTriangle(numberOfTrianglesA / 3);

  DELTA_OMP_PARALLEL_FOR_IF(numberOfTrianglesA >= delta::core::parallel::kForkJoinGrain)
  for(int iA=0; iA<numberOfTrianglesA; iA+=3)
  {
    const int scratchSize = numberOfTrianglesB + 3;
    threadScratch.ensure(scratchSize);
    iREAL* xPA = threadScratch.xPA.data();
    iREAL* yPA = threadScratch.yPA.data();
    iREAL* zPA = threadScratch.zPA.data();
    iREAL* xPB = threadScratch.xPB.data();
    iREAL* yPB = threadScratch.yPB.data();
    iREAL* zPB = threadScratch.zPB.data();
    iREAL* d = threadScratch.d.data();
    bool* failed = threadScratch.failed.get();

    #if defined(__INTEL_COMPILER)
      #pragma forceinline recursive
    #endif
	  #pragma code_align(byteAlignment)
	  DELTA_OMP_SIMD
	  //	#pragma prefetch xCoordinatesOfPointsOfGeometryB:1 yCoordinatesOfPointsOfGeometryB:1 zCoordinatesOfPointsOfGeometryB:1 xPA:1, yPA:1, zPA:1, xPB:1, yPB:1, zPB:1
	  #pragma vector aligned
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      __attribute__ ((aligned(byteAlignment))) bool solverFailed = false;
      __attribute__ ((aligned(byteAlignment))) const iREAL MaxError = (epsilonA+epsilonB) / 16.0;

      penaltySolver(	xCoordinatesOfPointsOfGeometryA+(iA),
					yCoordinatesOfPointsOfGeometryA+(iA),
					zCoordinatesOfPointsOfGeometryA+(iA),
					xCoordinatesOfPointsOfGeometryB+(iB),
					yCoordinatesOfPointsOfGeometryB+(iB),
					zCoordinatesOfPointsOfGeometryB+(iB),
					xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB],
					MaxError, solverFailed);
      failed[iB] = solverFailed;

      d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    int penaltyFails = 0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (failed[iB]) penaltyFails++;
    }
    if (penaltyFails > 0)
    {
      #if DELTA_OMP
        #pragma omp critical
      #endif
      {
        _numberOfNewtonIterations[MaxNumberOfNewtonIterations] += penaltyFails;
      }
    }

    __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);

    std::vector<contactpoint>& nearestContactPoint = perTriangle[iA / 3];
    int hits = 0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      hits += (d[iB] <= epsilonMargin);
    }
    nearestContactPoint.resize(hits);

    for (int iB=0, next=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (d[iB] <= epsilonMargin)
      {
        contactpoint cp(xPA[iB], yPA[iB], zPA[iB], epsilonA, particleA, xPB[iB], yPB[iB], zPB[iB], epsilonB, particleB, frictionA && frictionB);
        hardenNormal(cp,
                     xCoordinatesOfPointsOfGeometryA+(iA), yCoordinatesOfPointsOfGeometryA+(iA), zCoordinatesOfPointsOfGeometryA+(iA),
                     xCoordinatesOfPointsOfGeometryB+(iB), yCoordinatesOfPointsOfGeometryB+(iB), zCoordinatesOfPointsOfGeometryB+(iB),
                     d[iB]);
        nearestContactPoint[next++] = cp;
      }
    }
  }

  std::vector<contactpoint> __attribute__ ((aligned(byteAlignment))) result;
  for (std::size_t t = 0; t < perTriangle.size(); t++)
    result.insert(result.end(), perTriangle[t].begin(), perTriangle[t].end());
  return result;
}

/**
 * penalty method for nonlinear constrained optimization of convex problem
 *
 * Penalty is the iterative Newton solver method that solves the optimization problem
 * of finding the distance between two triangles in 3D.
 *
 * SPEC 5.5.2 certificate: the routine returns failed == false if and only if
 * the penalised gradient satisfies |g| <= 1e-14 * s2 and all six simplex
 * constraints (-x0 <= 0, -x1 <= 0, x0+x1-1 <= 0, -x2 <= 0, -x3 <= 0,
 * x2+x3-1 <= 0) hold within 1e-15 slack, with s2 the mean squared edge length
 * of the two triangles. Near-zero fallback is an additional failure condition:
 * the routine also reports failed == true for degenerate triangles (zero area
 * or sin(angle at vertex 0) <= 1e-12, whose barycentric parameters are not
 * identifiable) and when the closest points are at roundoff-level separation
 * (distance^2 <= 1e-24 * s2), because the hybrid reruns brute force for those
 * so touching contacts stay bit-identical. Index MaxNumberOfNewtonIterations
 * of the iteration statistics means either the certificate was never reached
 * (non-convergence) or the near-zero/degenerate fallback fired; that bucket
 * conflates both causes.
 *
 * @author Konstantinos Krestenitis
 *
 * @param MaxErrorOfPenaltyMethod  Retained for signature compatibility only;
 *            no longer read in either overload (the certificate uses the
 *            internal 1e-14 * s2 residual tolerance instead).
 * @param failed  Out parameter: false iff the SPEC 5.5.2 certificate holds.
 *
 * @param xCoordinatesOfTriangle[(iA*3)+3] x coordinates of triangle A
 * @param yCoordinatesOfTriangle[(iA*3)+3] y coordinates of triangle A
 * @param zCoordinatesOfTriangle[(iA*3)+3] z coordinates of triangle A
 * @param xCoordinatesOfTriangleB[3] x coordinates of triangle B
 * @param yCoordinatesOfTriangleB[3] y coordinates of triangle B
 * @param zCoordinatesOfTriangleB[3] z coordinates of triangle B
 * @param xPA x coordinate of Point P on triangle A that define closest distance between triangle A-B
 * @param xPA y coordinate of Point P on triangle A that define closest distance between triangle A-B
 * @param xPA z coordinate of Point P on triangle A that define closest distance between triangle A-B
 * @param xPA x coordinate of Point Q on triangle B that define closest distance between triangle B-A
 * @param xPA y coordinate of Point Q on triangle B that define closest distance between triangle B-A
 * @param xPA z coordinate of Point Q on triangle B that define closest distance between triangle B-A
 *
 */
/* SIMD layout is declared once in penalty.h; a second declare simd on the
 * definition makes GCC stop selecting the B-linear clone in the callers. */
extern void delta::contact::detection::penaltySolver(
  const iREAL   *xCoordinatesOfTriangleA,
  const iREAL   *yCoordinatesOfTriangleA,
  const iREAL   *zCoordinatesOfTriangleA,
  const iREAL   *xCoordinatesOfTriangleB,
  const iREAL   *yCoordinatesOfTriangleB,
  const iREAL   *zCoordinatesOfTriangleB,
  iREAL&        xPA,
  iREAL&        yPA,
  iREAL&        zPA,
  iREAL&        xPB,
  iREAL&        yPB,
  iREAL&        zPB,
  iREAL         MaxErrorOfPenaltyMethod,
  bool&         failed)
{
#if defined(__INTEL_COMPILER)
  __assume_aligned(xCoordinatesOfTriangleA, byteAlignment);
  __assume_aligned(yCoordinatesOfTriangleA, byteAlignment);
  __assume_aligned(zCoordinatesOfTriangleA, byteAlignment);

  __assume_aligned(xCoordinatesOfTriangleB, byteAlignment);
  __assume_aligned(yCoordinatesOfTriangleB, byteAlignment);
  __assume_aligned(zCoordinatesOfTriangleB, byteAlignment);
#endif

   __attribute__ ((aligned(byteAlignment))) iREAL BA[3];
   __attribute__ ((aligned(byteAlignment))) iREAL CA[3];
   __attribute__ ((aligned(byteAlignment))) iREAL ED[3];
   __attribute__ ((aligned(byteAlignment))) iREAL FD[3];
   __attribute__ ((aligned(byteAlignment))) iREAL hessian[16];
   __attribute__ ((aligned(byteAlignment))) iREAL x[4];

   BA[0] = xCoordinatesOfTriangleA[1] - xCoordinatesOfTriangleA[0];
   BA[1] = yCoordinatesOfTriangleA[1] - yCoordinatesOfTriangleA[0];
   BA[2] = zCoordinatesOfTriangleA[1] - zCoordinatesOfTriangleA[0];

   CA[0] = xCoordinatesOfTriangleA[2] - xCoordinatesOfTriangleA[0];
   CA[1] = yCoordinatesOfTriangleA[2] - yCoordinatesOfTriangleA[0];
   CA[2] = zCoordinatesOfTriangleA[2] - zCoordinatesOfTriangleA[0];

   ED[0] = xCoordinatesOfTriangleB[1] - xCoordinatesOfTriangleB[0];
   ED[1] = yCoordinatesOfTriangleB[1] - yCoordinatesOfTriangleB[0];
   ED[2] = zCoordinatesOfTriangleB[1] - zCoordinatesOfTriangleB[0];

   FD[0] = xCoordinatesOfTriangleB[2] - xCoordinatesOfTriangleB[0];
   FD[1] = yCoordinatesOfTriangleB[2] - yCoordinatesOfTriangleB[0];
   FD[2] = zCoordinatesOfTriangleB[2] - zCoordinatesOfTriangleB[0];

   hessian[0] = 2.*DOT(BA,BA);
   hessian[1] = 2.*DOT(CA,BA);
   hessian[2] = -2.*DOT(ED,BA);
   hessian[3] = -2.*DOT(FD,BA);

   hessian[4] = hessian[1]; //use symmetry
   hessian[5] = 2.*DOT(CA,CA);
   hessian[6] = -2.*DOT(ED,CA);
   hessian[7] = -2.*DOT(FD,CA);

   hessian[8] = hessian[2];
   hessian[9] = hessian[6];
   hessian[10] = 2.*DOT(ED,ED);
   hessian[11] = 2.*DOT(FD,ED);

   hessian[12] = hessian[3];
   hessian[13] = hessian[7];
   hessian[14] = hessian[11];
   hessian[15] = 2.*DOT(FD,FD);

   /* SPEC 5.5.2 tuning: rho ~ 1e10*s^2, fixed regularisation delta ~ 1e-6*s^2,
    * residual tolerance tol ~ 1e-14*s^2, s = mean edge length of both triangles
    * (s^2 is the mean squared edge length used here). */
   iREAL BC[3] = {CA[0]-BA[0], CA[1]-BA[1], CA[2]-BA[2]};
   iREAL FG[3] = {FD[0]-ED[0], FD[1]-ED[1], FD[2]-ED[2]};
   iREAL s2 = (DOT(BA,BA)+DOT(CA,CA)+DOT(BC,BC)+
               DOT(ED,ED)+DOT(FD,FD)+DOT(FG,FG))/6.0;
   if (!(s2 > 0.0) || !(s2 == s2) ||
       isDegenerateArea(BA, CA) || isDegenerateArea(ED, FD))
   {
     /* Degenerate triangle: barycentric parameters are not identifiable and
      * the penalty certificate cannot distinguish a valid closest point, so
      * the caller must fall back to brute force. */
     xPA = xCoordinatesOfTriangleA[0];
     yPA = yCoordinatesOfTriangleA[0];
     zPA = zCoordinatesOfTriangleA[0];
     xPB = xCoordinatesOfTriangleB[0];
     yPB = yCoordinatesOfTriangleB[0];
     zPB = zCoordinatesOfTriangleB[0];
     failed = true;
     return;
   }
   const iREAL r = 1E10 * s2;
   const iREAL delta = 1E-6 * s2;
   const iREAL tol = 1E-14 * s2;
   /* shortcut: a strict feasibility slack makes boundary optima fall back to
    * brute force; revisit with a simplex-projection certificate in P1. */
   const iREAL kFeasibleSlack = 1E-15;

   //initial guess
   x[0] = 0.33;
   x[1] = 0.33;
   x[2] = 0.33;
   x[3] = 0.33;

  // Newton loop: at most 8 updates; certify on residual + feasibility, not dx
  failed = true;
  for(int i=0;i<=MaxNumberOfNewtonIterations ;i++)
  {
   //Declare loop variables;
    __attribute__ ((aligned(byteAlignment))) iREAL dx[4];
    __attribute__ ((aligned(byteAlignment))) iREAL a[16];
    __attribute__ ((aligned(byteAlignment))) iREAL SUBXY[3];
    __attribute__ ((aligned(byteAlignment))) iREAL b[4];
    __attribute__ ((aligned(byteAlignment))) iREAL dh[8];
    __attribute__ ((aligned(byteAlignment))) iREAL mx[6];
    __attribute__ ((aligned(byteAlignment))) iREAL g[4];
    __attribute__ ((aligned(byteAlignment))) iREAL tmp1, tmp2,tmp3, tmp4, tmp5, tmp6;

    dh[0] = (-x[0] <= 0) ? 0.0 : -1;
    mx[0] = (-x[0] <= 0) ? 0.0 : -x[0];

    dh[2] = (-x[1] <= 0) ? 0.0 : -1;
    mx[1] = (-x[1] <= 0) ? 0.0 : -x[1];

    dh[1] = dh[3] = (x[0]+x[1]-1 <= 0) ? 0.0 : 1;
    mx[2] = (x[0]+x[1]-1 <= 0) ? 0.0 : x[0]+x[1]-1;

    dh[4] = (-x[2] <= 0) ? 0.0 : -1;
    mx[3] = (-x[2] <= 0) ? 0.0 : -x[2];

    dh[6] = (-x[3] <= 0) ? 0.0 : -1;
    mx[4] = (-x[3] <= 0) ? 0.0 : -x[3];

    dh[5] = dh[7] = (x[2]+x[3]-1 <= 0) ? 0.0 : 1;
    mx[5] = (x[2]+x[3]-1 <=0) ? 0.0 : x[2]+x[3]-1;

    SUBXY[0] = (xCoordinatesOfTriangleA[0]+(BA[0] * x[0])+(CA[0] * x[1])) - (xCoordinatesOfTriangleB[0]+(ED[0] * x[2])+(FD[0] * x[3]));
    SUBXY[1] = (yCoordinatesOfTriangleA[0]+(BA[1] * x[0])+(CA[1] * x[1])) - (yCoordinatesOfTriangleB[0]+(ED[1] * x[2])+(FD[1] * x[3]));
    SUBXY[2] = (zCoordinatesOfTriangleA[0]+(BA[2] * x[0])+(CA[2] * x[1])) - (zCoordinatesOfTriangleB[0]+(ED[2] * x[2])+(FD[2] * x[3]));

    g[0] = 2*DOT(SUBXY,BA) + r * (dh[0] * mx[0] + dh[1] * mx[2]);
    g[1] = 2*DOT(SUBXY,CA) + r * (dh[2] * mx[1] + dh[3] * mx[2]);
    g[2] = -2*DOT(SUBXY,ED) + r * (dh[4] * mx[3] + dh[5] * mx[5]);
    g[3] = -2*DOT(SUBXY,FD) + r * (dh[6] * mx[4] + dh[7] * mx[5]);

    iREAL h0 = -x[0], h1 = -x[1], h2 = x[0]+x[1]-1.0;
    iREAL h3 = -x[2], h4 = -x[3], h5 = x[2]+x[3]-1.0;
    bool feasible = (h0 <= kFeasibleSlack && h1 <= kFeasibleSlack &&
                     h2 <= kFeasibleSlack && h3 <= kFeasibleSlack &&
                     h4 <= kFeasibleSlack && h5 <= kFeasibleSlack);
    if (DOT4(g,g) <= tol*tol && feasible)
    {
      failed = false;
      break;
    }
    if (i == MaxNumberOfNewtonIterations) break;

    b[0] = g[0];
    a[0] = hessian[0] + r * (dh[0] * dh[0] + dh[1] * dh[1]) + delta;
    a[4] = hessian[4] + r * (dh[3] * dh[1]);
    tmp1 = (hessian[1] + r * (dh[1] * dh[3]))/a[0];
    a[13] = hessian[13] - hessian[12] * tmp1;
    a[9] = hessian[9] - hessian[8] * tmp1;
    a[5] = (hessian[5] + r * (dh[2] * dh[2] + dh[3] * dh[3]) + delta) - a[4] * tmp1;
    b[1] = g[1] - b[0] * tmp1;
    tmp2 = hessian[2]/a[0];
    tmp3 = hessian[3]/a[0];
    tmp4 = ((hessian[6]) - a[4] * tmp2)/a[5];
    a[14] = ((hessian[14] + r * (dh[7] * dh[5])) - hessian[12] * tmp2) - a[13] * tmp4;
    a[10] = ((hessian[10] + r * (dh[4] * dh[4] + dh[5] * dh[5]) + delta) - hessian[8] * tmp2) - a[9] * tmp4;
    b[2] = (g[2] - b[0] * tmp2) - b[1] * tmp4;
    tmp5 = (hessian[7] - a[4] * tmp3)/a[5];
    tmp6 = (((hessian[11] + r * (dh[5] * dh[7])) - hessian[8] * tmp3) - a[9] * tmp5)/a[10];

    dx[3] = ((((g[3] - b[2] * tmp6) - b[0] * tmp3) - b[1] * tmp5) / ((((hessian[15] + r * (dh[6] * dh[6] + dh[7] * dh[7]) + delta) - hessian[12] * tmp3) - a[13] * tmp5) - a[14] * tmp6));
    dx[2] = (b[2] - (a[14] * dx[3])) / a[10];
    dx[1] = (b[1] - (a[9] * dx[2] + a[13] * dx[3])) / a[5];
    dx[0] = (b[0] - (a[4] * dx[1] + hessian[8] * dx[2] + hessian[12] * dx[3])) / a[0];

    if (!(dx[0] == dx[0] && dx[1] == dx[1] && dx[2] == dx[2] && dx[3] == dx[3])) break;

    x[0] -= dx[0];
    x[1] -= dx[1];
    x[2] -= dx[2];
    x[3] -= dx[3];
  }

  xPA = xCoordinatesOfTriangleA[0]+(BA[0] * x[0])+(CA[0] * x[1]);
  yPA = yCoordinatesOfTriangleA[0]+(BA[1] * x[0])+(CA[1] * x[1]);
  zPA = zCoordinatesOfTriangleA[0]+(BA[2] * x[0])+(CA[2] * x[1]);

  xPB = xCoordinatesOfTriangleB[0]+(ED[0] * x[2])+(FD[0] * x[3]);
  yPB = yCoordinatesOfTriangleB[0]+(ED[1] * x[2])+(FD[1] * x[3]);
  zPB = zCoordinatesOfTriangleB[0]+(ED[2] * x[2])+(FD[2] * x[3]);
  if (isNearZeroDistance(xPA, yPA, zPA, xPB, yPB, zPB, s2)) failed = true;
}
 
//iteration histogram
void delta::contact::detection::penaltySolver(
  const iREAL			*xCoordinatesOfTriangleA,
  const iREAL			*yCoordinatesOfTriangleA,
  const iREAL			*zCoordinatesOfTriangleA,
  const iREAL			*xCoordinatesOfTriangleB,
  const iREAL			*yCoordinatesOfTriangleB,
  const iREAL			*zCoordinatesOfTriangleB,
  iREAL&					xPA,
  iREAL&					yPA,
  iREAL&					zPA,
  iREAL&					xPB,
  iREAL&					yPB,
  iREAL&					zPB,
  iREAL					maxError,
  int&          			numberOfNewtonIterationsRequired)
 {
  __attribute__ ((aligned(byteAlignment))) iREAL BA[3];
  __attribute__ ((aligned(byteAlignment))) iREAL CA[3];
  __attribute__ ((aligned(byteAlignment))) iREAL ED[3];
  __attribute__ ((aligned(byteAlignment))) iREAL FD[3];
  __attribute__ ((aligned(byteAlignment))) iREAL hessian[16];
  __attribute__ ((aligned(byteAlignment))) iREAL x[4];

  BA[0] = xCoordinatesOfTriangleA[1] - xCoordinatesOfTriangleA[0];
  BA[1] = yCoordinatesOfTriangleA[1] - yCoordinatesOfTriangleA[0];
  BA[2] = zCoordinatesOfTriangleA[1] - zCoordinatesOfTriangleA[0];

  CA[0] = xCoordinatesOfTriangleA[2] - xCoordinatesOfTriangleA[0];
  CA[1] = yCoordinatesOfTriangleA[2] - yCoordinatesOfTriangleA[0];
  CA[2] = zCoordinatesOfTriangleA[2] - zCoordinatesOfTriangleA[0];

  ED[0] = xCoordinatesOfTriangleB[1] - xCoordinatesOfTriangleB[0];
  ED[1] = yCoordinatesOfTriangleB[1] - yCoordinatesOfTriangleB[0];
  ED[2] = zCoordinatesOfTriangleB[1] - zCoordinatesOfTriangleB[0];

  FD[0] = xCoordinatesOfTriangleB[2] - xCoordinatesOfTriangleB[0];
  FD[1] = yCoordinatesOfTriangleB[2] - yCoordinatesOfTriangleB[0];
  FD[2] = zCoordinatesOfTriangleB[2] - zCoordinatesOfTriangleB[0];

  hessian[0] = 2.*DOT(BA,BA);
  hessian[1] = 2.*DOT(CA,BA);
  hessian[2] = -2.*DOT(ED,BA);
  hessian[3] = -2.*DOT(FD,BA);

  hessian[4] = hessian[1]; //use symmetry
  hessian[5] = 2.*DOT(CA,CA);
  hessian[6] = -2.*DOT(ED,CA);
  hessian[7] = -2.*DOT(FD,CA);

  hessian[8] = hessian[2];
  hessian[9] = hessian[6];
  hessian[10] = 2.*DOT(ED,ED);
  hessian[11] = 2.*DOT(FD,ED);

  hessian[12] = hessian[3];
  hessian[13] = hessian[7];
  hessian[14] = hessian[11];
  hessian[15] = 2.*DOT(FD,FD);

  iREAL BC[3] = {CA[0]-BA[0], CA[1]-BA[1], CA[2]-BA[2]};
  iREAL FG[3] = {FD[0]-ED[0], FD[1]-ED[1], FD[2]-ED[2]};
  iREAL s2 = (DOT(BA,BA)+DOT(CA,CA)+DOT(BC,BC)+
              DOT(ED,ED)+DOT(FD,FD)+DOT(FG,FG))/6.0;
  numberOfNewtonIterationsRequired = MaxNumberOfNewtonIterations;
  if (!(s2 > 0.0) || !(s2 == s2) ||
      isDegenerateArea(BA, CA) || isDegenerateArea(ED, FD))
  {
    xPA = xCoordinatesOfTriangleA[0];
    yPA = yCoordinatesOfTriangleA[0];
    zPA = zCoordinatesOfTriangleA[0];
    xPB = xCoordinatesOfTriangleB[0];
    yPB = yCoordinatesOfTriangleB[0];
    zPB = zCoordinatesOfTriangleB[0];
    return;
  }
  const iREAL r = 1E10 * s2;
  const iREAL delta = 1E-6 * s2;
  const iREAL tol = 1E-14 * s2;
  const iREAL kFeasibleSlack = 1E-15;

  //initial guess
  x[0] = 0.33;
  x[1] = 0.33;
  x[2] = 0.33;
  x[3] = 0.33;

   // Newton loop (cap 8 updates; break on residual + feasibility)
  for(int i=0;i<=MaxNumberOfNewtonIterations;i++)
  {
    //Declare loop variables;
    __attribute__ ((aligned(byteAlignment))) iREAL dx[4];
    __attribute__ ((aligned(byteAlignment))) iREAL a[16] ;
    __attribute__ ((aligned(byteAlignment))) iREAL SUBXY[3] ;
    __attribute__ ((aligned(byteAlignment))) iREAL b[4];
    __attribute__ ((aligned(byteAlignment))) iREAL dh[8];
    __attribute__ ((aligned(byteAlignment))) iREAL g[4];
    iREAL tmp1, tmp2,tmp3, tmp4, tmp5, tmp6, mx[6];

    dh[0] = (-x[0] <= 0) ? 0.0 : -1;
    mx[0] = (-x[0] <= 0) ? 0.0 : -x[0];

    dh[2] = (-x[1] <= 0) ? 0.0 : -1;
    mx[1] = (-x[1] <= 0) ? 0.0 : -x[1];

    dh[1] = dh[3] = (x[0]+x[1]-1 <= 0) ? 0.0 : 1;
    mx[2] = (x[0]+x[1]-1 <= 0) ? 0.0 : x[0]+x[1]-1;

    dh[4] = (-x[2] <= 0) ? 0.0 : -1;
    mx[3] = (-x[2] <= 0) ? 0.0 : -x[2];

    dh[6] = (-x[3] <= 0) ? 0.0 : -1;
    mx[4] = (-x[3] <= 0) ? 0.0 : -x[3];

    dh[5] = dh[7] = (x[2]+x[3]-1 <= 0) ? 0.0 : 1;
    mx[5] = (x[2]+x[3]-1 <=0) ? 0.0 : x[2]+x[3]-1;

    SUBXY[0] = (xCoordinatesOfTriangleA[0]+(BA[0] * x[0])+(CA[0] * x[1])) - (xCoordinatesOfTriangleB[0]+(ED[0] * x[2])+(FD[0] * x[3]));
    SUBXY[1] = (yCoordinatesOfTriangleA[0]+(BA[1] * x[0])+(CA[1] * x[1])) - (yCoordinatesOfTriangleB[0]+(ED[1] * x[2])+(FD[1] * x[3]));
    SUBXY[2] = (zCoordinatesOfTriangleA[0]+(BA[2] * x[0])+(CA[2] * x[1])) - (zCoordinatesOfTriangleB[0]+(ED[2] * x[2])+(FD[2] * x[3]));

    g[0] = 2*DOT(SUBXY,BA) + r * (dh[0] * mx[0] + dh[1] * mx[2]);
    g[1] = 2*DOT(SUBXY,CA) + r * (dh[2] * mx[1] + dh[3] * mx[2]);
    g[2] = -2*DOT(SUBXY,ED) + r * (dh[4] * mx[3] + dh[5] * mx[5]);
    g[3] = -2*DOT(SUBXY,FD) + r * (dh[6] * mx[4] + dh[7] * mx[5]);

    iREAL h0 = -x[0], h1 = -x[1], h2 = x[0]+x[1]-1.0;
    iREAL h3 = -x[2], h4 = -x[3], h5 = x[2]+x[3]-1.0;
    bool feasible = (h0 <= kFeasibleSlack && h1 <= kFeasibleSlack &&
                     h2 <= kFeasibleSlack && h3 <= kFeasibleSlack &&
                     h4 <= kFeasibleSlack && h5 <= kFeasibleSlack);
    if (DOT4(g,g) <= tol*tol && feasible)
    {
      numberOfNewtonIterationsRequired = i;
      break;
    }
    if (i == MaxNumberOfNewtonIterations) break;

    b[0] = g[0];
    a[0] = hessian[0] + r * (dh[0] * dh[0] + dh[1] * dh[1]) + delta;
    a[4] = hessian[4] + r * (dh[3] * dh[1]);
    tmp1 = (hessian[1] + r * (dh[1] * dh[3]))/a[0];
    a[13] = hessian[13] - hessian[12] * tmp1;
    a[9] = hessian[9] - hessian[8] * tmp1;
    a[5] = (hessian[5] + r * (dh[2] * dh[2] + dh[3] * dh[3]) + delta) - a[4] * tmp1;
    b[1] = g[1] - b[0] * tmp1;
    tmp2 = hessian[2]/a[0];
    tmp3 = hessian[3]/a[0];
    tmp4 = ((hessian[6]) - a[4] * tmp2)/a[5];
    a[14] = ((hessian[14] + r * (dh[7] * dh[5])) - hessian[12] * tmp2) - a[13] * tmp4;
    a[10] = ((hessian[10] + r * (dh[4] * dh[4] + dh[5] * dh[5]) + delta) - hessian[8] * tmp2) - a[9] * tmp4;
    b[2] = (g[2] - b[0] * tmp2) - b[1] * tmp4;
    tmp5 = (hessian[7] - a[4] * tmp3)/a[5];
    tmp6 = (((hessian[11] + r * (dh[5] * dh[7])) - hessian[8] * tmp3) - a[9] * tmp5)/a[10];

    dx[3] = ((((g[3] - b[2] * tmp6) - b[0] * tmp3) - b[1] * tmp5) / ((((hessian[15] + r * (dh[6] * dh[6] + dh[7] * dh[7]) + delta) - hessian[12] * tmp3) - a[13] * tmp5) - a[14] * tmp6));
    dx[2] = (b[2] - (a[14] * dx[3])) / a[10];
    dx[1] = (b[1] - (a[9] * dx[2] + a[13] * dx[3])) / a[5];
    dx[0] = (b[0] - (a[4] * dx[1] + hessian[8] * dx[2] + hessian[12] * dx[3])) / a[0];

    if (!(dx[0] == dx[0] && dx[1] == dx[1] && dx[2] == dx[2] && dx[3] == dx[3])) break;

    x[0] = x[0] - dx[0];
    x[1] = x[1] - dx[1];
    x[2] = x[2] - dx[2];
    x[3] = x[3] - dx[3];
  }

  xPA = xCoordinatesOfTriangleA[0]+(BA[0] * x[0])+(CA[0] * x[1]);
  yPA = yCoordinatesOfTriangleA[0]+(BA[1] * x[0])+(CA[1] * x[1]);
  zPA = zCoordinatesOfTriangleA[0]+(BA[2] * x[0])+(CA[2] * x[1]);

  xPB = xCoordinatesOfTriangleB[0]+(ED[0] * x[2])+(FD[0] * x[3]);
  yPB = yCoordinatesOfTriangleB[0]+(ED[1] * x[2])+(FD[1] * x[3]);
  zPB = zCoordinatesOfTriangleB[0]+(ED[2] * x[2])+(FD[2] * x[3]);
  if (isNearZeroDistance(xPA, yPA, zPA, xPB, yPB, zPB, s2))
    numberOfNewtonIterationsRequired = MaxNumberOfNewtonIterations;
}

