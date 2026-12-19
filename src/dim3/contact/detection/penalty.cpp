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

namespace {

/* Same degenerate-normal guard as bf.cpp: at a face-face touch the two closest
 * points coincide, the chord direction vanishes and the contact would carry no
 * force. Derive the fallback direction from the actual vertex triples, never
 * from a slice of the SoA coordinate arrays: first A's winding, then B's if A
 * is degenerate, oriented from B toward A (master-A convention). */
void hardenNormal(delta::contact::contactpoint& cp,
                  const iREAL* xA, const iREAL* yA, const iREAL* zA,
                  const iREAL* xB, const iREAL* yB, const iREAL* zB,
                  const iREAL  pairDistance)
{
  iREAL edgeScale2 =
      (xA[1]-xA[0])*(xA[1]-xA[0]) + (yA[1]-yA[0])*(yA[1]-yA[0]) + (zA[1]-zA[0])*(zA[1]-zA[0]) +
      (xA[2]-xA[0])*(xA[2]-xA[0]) + (yA[2]-yA[0])*(yA[2]-yA[0]) + (zA[2]-zA[0])*(zA[2]-zA[0]) +
      (xA[2]-xA[1])*(xA[2]-xA[1]) + (yA[2]-yA[1])*(yA[2]-yA[1]) + (zA[2]-zA[1])*(zA[2]-zA[1]) +
      (xB[1]-xB[0])*(xB[1]-xB[0]) + (yB[1]-yB[0])*(yB[1]-yB[0]) + (zB[1]-zB[0])*(zB[1]-zB[0]) +
      (xB[2]-xB[0])*(xB[2]-xB[0]) + (yB[2]-yB[0])*(yB[2]-yB[0]) + (zB[2]-zB[0])*(zB[2]-zB[0]) +
      (xB[2]-xB[1])*(xB[2]-xB[1]) + (yB[2]-yB[1])*(yB[2]-yB[1]) + (zB[2]-zB[1])*(zB[2]-zB[1]);
  if (pairDistance > 1e-12 * std::sqrt(edgeScale2 + 1e-300)) return;

  iREAL cA[3] = {(xA[0]+xA[1]+xA[2])/3.0,
                 (yA[0]+yA[1]+yA[2])/3.0,
                 (zA[0]+zA[1]+zA[2])/3.0};
  iREAL cB[3] = {(xB[0]+xB[1]+xB[2])/3.0,
                 (yB[0]+yB[1]+yB[2])/3.0,
                 (zB[0]+zB[1]+zB[2])/3.0};
  iREAL axis[3] = {cA[0]-cB[0], cA[1]-cB[1], cA[2]-cB[2]};

  iREAL u[3] = {xA[1]-xA[0], yA[1]-yA[0], zA[1]-zA[0]};
  iREAL v[3] = {xA[2]-xA[0], yA[2]-yA[0], zA[2]-zA[0]};
  iREAL n[3] = {u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]};
  iREAL len = std::sqrt(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]);

  if (!(len > 0.0))
  {
    u[0] = xB[1]-xB[0]; u[1] = yB[1]-yB[0]; u[2] = zB[1]-zB[0];
    v[0] = xB[2]-xB[0]; v[1] = yB[2]-yB[0]; v[2] = zB[2]-zB[0];
    n[0] = u[1]*v[2]-u[2]*v[1];
    n[1] = u[2]*v[0]-u[0]*v[2];
    n[2] = u[0]*v[1]-u[1]*v[0];
    len = std::sqrt(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]);
  }

  if (len > 0.0)
  {
    n[0] /= len; n[1] /= len; n[2] /= len;
    if (n[0]*axis[0] + n[1]*axis[1] + n[2]*axis[2] < 0.0)
    {
      n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
    }
    cp.normal[0] = n[0];
    cp.normal[1] = n[1];
    cp.normal[2] = n[2];
    return;
  }

  /* Both triangles degenerate: use the centroid separation if there is one. */
  len = std::sqrt(axis[0]*axis[0]+axis[1]*axis[1]+axis[2]*axis[2]);
  if (len > 0.0)
  {
    cp.normal[0] = axis[0]/len;
    cp.normal[1] = axis[1]/len;
    cp.normal[2] = axis[2]/len;
  }
}

}  // namespace


#include <memory>
#include "core/Parallel.h"

namespace {
  static std::vector<int> _numberOfNewtonIterations(MaxNumberOfNewtonIterations+1);
  static std::vector<std::vector<iREAL>> _errorGlobalTracker;
}

void delta::contact::detection::cleanPenaltyStatistics() {
  #pragma omp simd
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

  std::vector<std::vector<iREAL>> v;
  for (int iA = 0; iA<numberOfTrianglesOfGeometryA*3; iA+=3)
  {
    /* Heap, not 560 KB of stack: this runs inside a parallel region and the
     * fixed [10000] bound was never checked against the partner mesh. */
    const int scratch = numberOfTrianglesOfGeometryB * 3 + 3;
    std::vector<iREAL> xPA(scratch), yPA(scratch), zPA(scratch);
    std::vector<iREAL> xPB(scratch), yPB(scratch), zPB(scratch), d(scratch);
    std::unique_ptr<bool[]> failed(new bool[scratch]());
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

    for(int iB=0; iB<numberOfTrianglesOfGeometryB; iB+=3)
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

#if defined(SharedTBB) && defined(peanoCall)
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
  const int		  particleB,
  tarch::multicore::BooleanSemaphore &semaphore
)
#else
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
#endif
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

  #if defined(SharedTBB) && defined(peanoCall)
	 // Take care: grain size has to be positive even if loop degenerates
	const int grainSize = numberOfTrianglesA;
	tbb::parallel_for(
	 tbb::blocked_range<int>(0, numberOfTrianglesA, grainSize), [&](const tbb::blocked_range<int>& r)
	 {
	   for(int iA=r.begin(); iA<r.end(); iA+=3)
  #else
  DELTA_OMP_PARALLEL_FOR_IF(numberOfTrianglesA >= delta::core::parallel::kForkJoinGrain)
  for(int iA=0; iA<numberOfTrianglesA; iA+=3)
  #endif
  {
    /* Heap, not 560 KB of stack: this runs inside a parallel region and the
     * fixed [10000] bound was never checked against the partner mesh. */
    const int scratch = numberOfTrianglesB + 3;
    std::vector<iREAL> xPA(scratch), yPA(scratch), zPA(scratch);
    std::vector<iREAL> xPB(scratch), yPB(scratch), zPB(scratch), d(scratch);
    std::unique_ptr<bool[]> failed(new bool[scratch]());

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
      if (d[iB] <= epsilonMargin) hits++;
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
  #if defined(SharedTBB) && defined(peanoCall)
  }});
  #else
  }
  #endif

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
 * This operation always runs a fixed number of Newton iterations.
 *
 * @author Konstantinos Krestenitis
 *
 * @param numberOfNewtonIterations  Number of Newton iterations to be ran.
 *            The routine always runs exactly this number of iterations no
 *            matter whether the iterations do converge or not.
 * @param error This is an out parameter where the iteration tells the
 *            invoking code what the final error has been.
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
#if defined(__INTEL_COMPILER)
  #pragma omp declare simd aligned (xCoordinatesOfTriangleB, yCoordinatesOfTriangleB, zCoordinatesOfTriangleB) nomask notinbranch
#else
  #pragma omp declare simd
#endif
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
   if (!(s2 > 0.0) || !(s2 == s2))
   {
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

    dx[3] = ((((g[3] - b[2] * tmp6) - b[0] * tmp3) - b[1] * tmp5) / ((((hessian[15] + r * (dh[6] * dh[6] + dh[7] * dh[7]) + delta) - hessian[12] * tmp3) - a[13] * tmp5) - a[14] * tmp6);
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
  if (!(s2 > 0.0) || !(s2 == s2))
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

    dx[3] = ((((g[3] - b[2] * tmp6) - b[0] * tmp3) - b[1] * tmp5) / ((((hessian[15] + r * (dh[6] * dh[6] + dh[7] * dh[7]) + delta) - hessian[12] * tmp3) - a[13] * tmp5) - a[14] * tmp6);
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
}

