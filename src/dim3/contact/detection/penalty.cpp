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
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/coplanar.h"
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

      /* Max iterations signals a fallback (coplanar/degenerate/near-zero or
       * non-convergence); use brute force so the reported contact is exact. */
      if (numberOfNewtonIterationsRequired == MaxNumberOfNewtonIterations)
      {
        bfSolver(	xCoordinatesOfPointsOfGeometryA+(iA),
					yCoordinatesOfPointsOfGeometryA+(iA),
					zCoordinatesOfPointsOfGeometryA+(iA),
					xCoordinatesOfPointsOfGeometryB+(iB),
					yCoordinatesOfPointsOfGeometryB+(iB),
					zCoordinatesOfPointsOfGeometryB+(iB),
					xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB]);
      }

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

    penaltySolverBlock(xCoordinatesOfPointsOfGeometryA+(iA),
                       yCoordinatesOfPointsOfGeometryA+(iA),
                       zCoordinatesOfPointsOfGeometryA+(iA),
                       xCoordinatesOfPointsOfGeometryB,
                       yCoordinatesOfPointsOfGeometryB,
                       zCoordinatesOfPointsOfGeometryB,
                       numberOfTrianglesB / 3,
                       xPA, yPA, zPA, xPB, yPB, zPB, failed);
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
      d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));

    // Failed pairs (including coplanar ones) use brute force, so penalty()
    // returns the exact closest points instead of the Newton guess.
    int penaltyFails = 0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (failed[iB])
      {
        penaltyFails++;
        bfSolver(	xCoordinatesOfPointsOfGeometryA+(iA),
					yCoordinatesOfPointsOfGeometryA+(iA),
					zCoordinatesOfPointsOfGeometryA+(iA),
					xCoordinatesOfPointsOfGeometryB+(iB),
					yCoordinatesOfPointsOfGeometryB+(iB),
					zCoordinatesOfPointsOfGeometryB+(iB),
					xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB]);
        d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
      }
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
 * identifiable), coplanar triangle pairs (unit normals parallel and plane
 * offset <= 1e-6 * mean edge length, where the closest point is not unique),
 * and when the closest points are at roundoff-level separation
 * (distance^2 <= 1e-24 * s2), because the hybrid reruns brute force for those
 * so touching contacts stay bit-identical. Index MaxNumberOfNewtonIterations
 * of the iteration statistics means either the certificate was never reached
 * (non-convergence) or one of the fallback conditions fired; that bucket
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
   {
     const iREAL A0[3] = {xCoordinatesOfTriangleA[0], yCoordinatesOfTriangleA[0], zCoordinatesOfTriangleA[0]};
     const iREAL B0[3] = {xCoordinatesOfTriangleB[0], yCoordinatesOfTriangleB[0], zCoordinatesOfTriangleB[0]};
     if (coplanar::isCoplanar(BA, CA, ED, FD, A0, B0, s2))
     {
       /* Coplanar faces: Newton has no unique minimiser, fall back to bf. */
       xPA = A0[0]; yPA = A0[1]; zPA = A0[2];
       xPB = B0[0]; yPB = B0[1]; zPB = B0[2];
       failed = true;
       return;
     }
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
  {
    const iREAL A0[3] = {xCoordinatesOfTriangleA[0], yCoordinatesOfTriangleA[0], zCoordinatesOfTriangleA[0]};
    const iREAL B0[3] = {xCoordinatesOfTriangleB[0], yCoordinatesOfTriangleB[0], zCoordinatesOfTriangleB[0]};
    if (coplanar::isCoplanar(BA, CA, ED, FD, A0, B0, s2))
    {
      xPA = A0[0]; yPA = A0[1]; zPA = A0[2];
      xPB = B0[0]; yPB = B0[1]; zPB = B0[2];
      return;
    }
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


namespace {
#if defined(DELTA_ENABLE_AVX2)
  constexpr int kSimdLanes = 4;
  constexpr int kSimdBytes = 32;
#else
  constexpr int kSimdLanes = 2;
  constexpr int kSimdBytes = 16;
#endif
  typedef iREAL v2df __attribute__((vector_size(kSimdBytes)));
  typedef long long v2di __attribute__((vector_size(kSimdBytes)));

  static inline v2df v2splat(iREAL x) {
#if defined(DELTA_ENABLE_AVX2)
    return (v2df){x, x, x, x};
#else
    return (v2df){x, x};
#endif
  }
  static inline v2df v2load(const iREAL* p) {
#if defined(DELTA_ENABLE_AVX2)
    return (v2df){p[0], p[3], p[6], p[9]};
#else
    return (v2df){p[0], p[3]};
#endif
  }
  static inline v2df v2sqrt(v2df x) {
#if defined(DELTA_ENABLE_AVX2)
    return (v2df){std::sqrt(x[0]), std::sqrt(x[1]), std::sqrt(x[2]), std::sqrt(x[3])};
#else
    return (v2df){std::sqrt(x[0]), std::sqrt(x[1])};
#endif
  }
  static inline v2df v2sel(v2di m, v2df a, v2df b) {
    return (v2df)(((v2di)a & m) | ((v2di)b & ~m));
  }
  static inline v2df v2dot3(const v2df a[3], const v2df b[3]) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
  }
  static inline v2di v2true() {
#if defined(DELTA_ENABLE_AVX2)
    return (v2di){-1LL, -1LL, -1LL, -1LL};
#else
    return (v2di){-1LL, -1LL};
#endif
  }
  static inline v2di v2false() {
#if defined(DELTA_ENABLE_AVX2)
    return (v2di){0LL, 0LL, 0LL, 0LL};
#else
    return (v2di){0LL, 0LL};
#endif
  }
}

void delta::contact::detection::penaltySolverBlock(
  const iREAL* xCoordinatesOfTriangleA,
  const iREAL* yCoordinatesOfTriangleA,
  const iREAL* zCoordinatesOfTriangleA,
  const iREAL* xCoordinatesOfTriangleB,
  const iREAL* yCoordinatesOfTriangleB,
  const iREAL* zCoordinatesOfTriangleB,
  int          numberOfTrianglesB,
  iREAL*       xPA, iREAL* yPA, iREAL* zPA,
  iREAL*       xPB, iREAL* yPB, iREAL* zPB,
  bool*        failed,
  int          maxNewtonIterations)
{
  const v2df A0x = v2splat(xCoordinatesOfTriangleA[0]);
  const v2df A0y = v2splat(yCoordinatesOfTriangleA[0]);
  const v2df A0z = v2splat(zCoordinatesOfTriangleA[0]);
  const v2df BA0 = v2splat(xCoordinatesOfTriangleA[1] - xCoordinatesOfTriangleA[0]);
  const v2df BA1 = v2splat(yCoordinatesOfTriangleA[1] - yCoordinatesOfTriangleA[0]);
  const v2df BA2 = v2splat(zCoordinatesOfTriangleA[1] - zCoordinatesOfTriangleA[0]);
  const v2df CA0 = v2splat(xCoordinatesOfTriangleA[2] - xCoordinatesOfTriangleA[0]);
  const v2df CA1 = v2splat(yCoordinatesOfTriangleA[2] - yCoordinatesOfTriangleA[0]);
  const v2df CA2 = v2splat(zCoordinatesOfTriangleA[2] - zCoordinatesOfTriangleA[0]);
  const v2df zero = v2splat(0.0), one = v2splat(1.0), two = v2splat(2.0);
  const v2df negOne = v2splat(-1.0);
  const v2df rhoK = v2splat(1E10), deltaK = v2splat(1E-6);
  const v2df tolK = v2splat(1E-14), slackK = v2splat(1E-15);
  const v2df degTol = v2splat(1e-24);
  const v2df init = v2splat(0.33);
  const v2di allTrue = v2true();

  int b = 0;
  for (; b + kSimdLanes - 1 < numberOfTrianglesB; b += kSimdLanes)
  {
    const iREAL* px = xCoordinatesOfTriangleB + b * 3;
    const iREAL* py = yCoordinatesOfTriangleB + b * 3;
    const iREAL* pz = zCoordinatesOfTriangleB + b * 3;
    const v2df bx0 = v2load(px), bx1 = v2load(px + 1), bx2 = v2load(px + 2);
    const v2df by0 = v2load(py), by1 = v2load(py + 1), by2 = v2load(py + 2);
    const v2df bz0 = v2load(pz), bz1 = v2load(pz + 1), bz2 = v2load(pz + 2);
    const v2df B0x = bx0, B0y = by0, B0z = bz0;
    const v2df ED0 = bx1 - bx0, ED1 = by1 - by0, ED2 = bz1 - bz0;
    const v2df FD0 = bx2 - bx0, FD1 = by2 - by0, FD2 = bz2 - bz0;
    const v2df BA[3] = {BA0, BA1, BA2};
    const v2df CA[3] = {CA0, CA1, CA2};
    const v2df ED[3] = {ED0, ED1, ED2};
    const v2df FD[3] = {FD0, FD1, FD2};

    v2df hess[16];
    hess[0] = 2.*v2dot3(BA, BA);
    hess[1] = 2.*v2dot3(CA, BA);
    hess[2] = -2.*v2dot3(ED, BA);
    hess[3] = -2.*v2dot3(FD, BA);
    hess[4] = hess[1];
    hess[5] = 2.*v2dot3(CA, CA);
    hess[6] = -2.*v2dot3(ED, CA);
    hess[7] = -2.*v2dot3(FD, CA);
    hess[8] = hess[2];
    hess[9] = hess[6];
    hess[10] = 2.*v2dot3(ED, ED);
    hess[11] = 2.*v2dot3(FD, ED);
    hess[12] = hess[3];
    hess[13] = hess[7];
    hess[14] = hess[11];
    hess[15] = 2.*v2dot3(FD, FD);

    const v2df BC[3] = {CA0-BA0, CA1-BA1, CA2-BA2};
    const v2df FG[3] = {FD0-ED0, FD1-ED1, FD2-ED2};
    const v2df s2 = (v2dot3(BA,BA) + v2dot3(CA,CA) + v2dot3(BC,BC) +
                     v2dot3(ED,ED) + v2dot3(FD,FD) + v2dot3(FG,FG)) / 6.0;

    const v2df laA = v2sqrt(v2dot3(BA, BA));
    const v2df lcA = v2sqrt(v2dot3(CA, CA));
    const v2df laB = v2sqrt(v2dot3(ED, ED));
    const v2df lcB = v2sqrt(v2dot3(FD, FD));
    const v2di posA = (laA > zero) & (lcA > zero);
    const v2di posB = (laB > zero) & (lcB > zero);
    v2df uA[3] = {BA0/laA, BA1/laA, BA2/laA};
    v2df vA[3] = {CA0/lcA, CA1/lcA, CA2/lcA};
    v2df uB[3] = {ED0/laB, ED1/laB, ED2/laB};
    v2df vB[3] = {FD0/lcB, FD1/lcB, FD2/lcB};
    const v2df NA[3] = {uA[1]*vA[2]-uA[2]*vA[1],
                        uA[2]*vA[0]-uA[0]*vA[2],
                        uA[0]*vA[1]-uA[1]*vA[0]};
    const v2df NB[3] = {uB[1]*vB[2]-uB[2]*vB[1],
                        uB[2]*vB[0]-uB[0]*vB[2],
                        uB[0]*vB[1]-uB[1]*vB[0]};
    const v2di degA = (~posA) | (posA & (v2dot3(NA,NA) <= degTol));
    const v2di degB = (~posB) | (posB & (v2dot3(NB,NB) <= degTol));

    const v2di valid = (s2 > zero) & (s2 == s2) & ~degA & ~degB;

    /* Vectorised coplanar test; see coplanar.h for the scalar version. */
    const v2df lenNA = v2sqrt(v2dot3(NA, NA));
    const v2df lenNB = v2sqrt(v2dot3(NB, NB));
    const v2df nA[3] = {NA[0]/lenNA, NA[1]/lenNA, NA[2]/lenNA};
    const v2df nB[3] = {NB[0]/lenNB, NB[1]/lenNB, NB[2]/lenNB};
    const v2df nC[3] = {nA[1]*nB[2]-nA[2]*nB[1],
                        nA[2]*nB[0]-nA[0]*nB[2],
                        nA[0]*nB[1]-nA[1]*nB[0]};
    const v2df parTol2 = v2splat(coplanar::kNormalParallelTol *
                                 coplanar::kNormalParallelTol);
    const v2df offTol2 = v2splat(coplanar::kPlaneOffsetTol *
                                 coplanar::kPlaneOffsetTol);
    const v2df planeOffset = (B0x - A0x) * nA[0] + (B0y - A0y) * nA[1] +
                             (B0z - A0z) * nA[2];
    const v2di coplanarMask = valid & (v2dot3(nC, nC) <= parTol2) &
                              (planeOffset * planeOffset <= offTol2 * s2);
    const v2di solveValid = valid & ~coplanarMask;
    const v2df r = rhoK * s2;
    const v2df delta = deltaK * s2;
    const v2df tol = tolK * s2;

    v2df x[4] = {init, init, init, init};
    v2di running = solveValid;
    v2di converged = v2false();

    bool anySolve = false;
    for (int l = 0; l < kSimdLanes; ++l) anySolve = anySolve | (solveValid[l] != 0);
    #pragma GCC unroll 9
    for (int i = 0; i <= maxNewtonIterations && anySolve; ++i)
    {
      v2df dx[4], a[16], SUBXY[3], bv[4], dh[8], mx[6], g[4];
      v2df tmp1, tmp2, tmp3, tmp4, tmp5, tmp6;

      const v2di nx0 = (x[0] < zero);
      const v2di nx1 = (x[1] < zero);
      const v2di ovA = (x[0] + x[1] - one > zero);
      const v2di nx2 = (x[2] < zero);
      const v2di nx3 = (x[3] < zero);
      const v2di ovB = (x[2] + x[3] - one > zero);
      dh[0] = v2sel(nx0, negOne, zero);
      mx[0] = v2sel(nx0, -x[0], zero);
      dh[2] = v2sel(nx1, negOne, zero);
      mx[1] = v2sel(nx1, -x[1], zero);
      dh[1] = dh[3] = v2sel(ovA, one, zero);
      mx[2] = v2sel(ovA, x[0] + x[1] - one, zero);
      dh[4] = v2sel(nx2, negOne, zero);
      mx[3] = v2sel(nx2, -x[2], zero);
      dh[6] = v2sel(nx3, negOne, zero);
      mx[4] = v2sel(nx3, -x[3], zero);
      dh[5] = dh[7] = v2sel(ovB, one, zero);
      mx[5] = v2sel(ovB, x[2] + x[3] - one, zero);

      SUBXY[0] = (A0x + BA[0] * x[0] + CA[0] * x[1]) - (B0x + ED[0] * x[2] + FD[0] * x[3]);
      SUBXY[1] = (A0y + BA[1] * x[0] + CA[1] * x[1]) - (B0y + ED[1] * x[2] + FD[1] * x[3]);
      SUBXY[2] = (A0z + BA[2] * x[0] + CA[2] * x[1]) - (B0z + ED[2] * x[2] + FD[2] * x[3]);

      g[0] = 2.*v2dot3(SUBXY, BA) + r * (dh[0] * mx[0] + dh[1] * mx[2]);
      g[1] = 2.*v2dot3(SUBXY, CA) + r * (dh[2] * mx[1] + dh[3] * mx[2]);
      g[2] = -2.*v2dot3(SUBXY, ED) + r * (dh[4] * mx[3] + dh[5] * mx[5]);
      g[3] = -2.*v2dot3(SUBXY, FD) + r * (dh[6] * mx[4] + dh[7] * mx[5]);

      const v2df h0 = -x[0], h1 = -x[1], h2 = x[0] + x[1] - one;
      const v2df h3 = -x[2], h4 = -x[3], h5 = x[2] + x[3] - one;
      const v2di feasible = (h0 <= slackK) & (h1 <= slackK) &
                            (h2 <= slackK) & (h3 <= slackK) &
                            (h4 <= slackK) & (h5 <= slackK);
      const v2df g0g = g[0]*g[0] + g[1]*g[1] + g[2]*g[2] + g[3]*g[3];
      const v2di done = running & (g0g <= tol * tol) & feasible;
      converged = converged | done;
      running = running & ~done;

      bv[0] = g[0];
      a[0] = hess[0] + r * (dh[0] * dh[0] + dh[1] * dh[1]) + delta;
      a[4] = hess[4] + r * (dh[3] * dh[1]);
      tmp1 = (hess[1] + r * (dh[1] * dh[3])) / a[0];
      a[13] = hess[13] - hess[12] * tmp1;
      a[9] = hess[9] - hess[8] * tmp1;
      a[5] = (hess[5] + r * (dh[2] * dh[2] + dh[3] * dh[3]) + delta) - a[4] * tmp1;
      bv[1] = g[1] - bv[0] * tmp1;
      tmp2 = hess[2] / a[0];
      tmp3 = hess[3] / a[0];
      tmp4 = ((hess[6]) - a[4] * tmp2) / a[5];
      a[14] = ((hess[14] + r * (dh[7] * dh[5])) - hess[12] * tmp2) - a[13] * tmp4;
      a[10] = ((hess[10] + r * (dh[4] * dh[4] + dh[5] * dh[5]) + delta) - hess[8] * tmp2) - a[9] * tmp4;
      bv[2] = (g[2] - bv[0] * tmp2) - bv[1] * tmp4;
      tmp5 = (hess[7] - a[4] * tmp3) / a[5];
      tmp6 = (((hess[11] + r * (dh[5] * dh[7])) - hess[8] * tmp3) - a[9] * tmp5) / a[10];

      dx[3] = ((((g[3] - bv[2] * tmp6) - bv[0] * tmp3) - bv[1] * tmp5) / ((((hess[15] + r * (dh[6] * dh[6] + dh[7] * dh[7]) + delta) - hess[12] * tmp3) - a[13] * tmp5) - a[14] * tmp6));
      dx[2] = (bv[2] - (a[14] * dx[3])) / a[10];
      dx[1] = (bv[1] - (a[9] * dx[2] + a[13] * dx[3])) / a[5];
      dx[0] = (bv[0] - (a[4] * dx[1] + hess[8] * dx[2] + hess[12] * dx[3])) / a[0];

      const v2di dxFinite = (dx[0] == dx[0]) & (dx[1] == dx[1]) &
                            (dx[2] == dx[2]) & (dx[3] == dx[3]);
      const v2di apply = running & (i < maxNewtonIterations ? allTrue : v2false()) & dxFinite;
      x[0] = v2sel(apply, x[0] - dx[0], x[0]);
      x[1] = v2sel(apply, x[1] - dx[1], x[1]);
      x[2] = v2sel(apply, x[2] - dx[2], x[2]);
      x[3] = v2sel(apply, x[3] - dx[3], x[3]);
      running = apply;
      bool anyRunning = false;
      for (int l = 0; l < kSimdLanes; ++l) anyRunning = anyRunning | (running[l] != 0);
      if (!anyRunning) break;
    }

    const v2df axPA = A0x + BA[0] * x[0] + CA[0] * x[1];
    const v2df ayPA = A0y + BA[1] * x[0] + CA[1] * x[1];
    const v2df azPA = A0z + BA[2] * x[0] + CA[2] * x[1];
    const v2df axPB = B0x + ED[0] * x[2] + FD[0] * x[3];
    const v2df ayPB = B0y + ED[1] * x[2] + FD[1] * x[3];
    const v2df azPB = B0z + ED[2] * x[2] + FD[2] * x[3];
    const v2df ddx = axPA - axPB, ddy = ayPA - ayPB, ddz = azPA - azPB;
    const v2di nearZero = (ddx*ddx + ddy*ddy + ddz*ddz <=
                           v2splat(1e-24) * s2);
    const v2di failMask = (~(solveValid & converged)) | nearZero;
    const v2df oPAx = v2sel(solveValid, axPA, A0x);
    const v2df oPAy = v2sel(solveValid, ayPA, A0y);
    const v2df oPAz = v2sel(solveValid, azPA, A0z);
    const v2df oPBx = v2sel(solveValid, axPB, B0x);
    const v2df oPBy = v2sel(solveValid, ayPB, B0y);
    const v2df oPBz = v2sel(solveValid, azPB, B0z);
    for (int l = 0; l < kSimdLanes; ++l)
    {
      const int idx = (b + l) * 3;
      xPA[idx] = oPAx[l]; yPA[idx] = oPAy[l]; zPA[idx] = oPAz[l];
      xPB[idx] = oPBx[l]; yPB[idx] = oPBy[l]; zPB[idx] = oPBz[l];
      failed[idx] = (failMask[l] != 0);
    }
  }
  for (; b < numberOfTrianglesB; ++b)
  {
    bool f = false;
    penaltySolver(xCoordinatesOfTriangleA, yCoordinatesOfTriangleA, zCoordinatesOfTriangleA,
                  xCoordinatesOfTriangleB + b * 3, yCoordinatesOfTriangleB + b * 3,
                  zCoordinatesOfTriangleB + b * 3,
                  xPA[b * 3], yPA[b * 3], zPA[b * 3],
                  xPB[b * 3], yPB[b * 3], zPB[b * 3], 0.0, f);
    failed[b * 3] = f;
  }
}
