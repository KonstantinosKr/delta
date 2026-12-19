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

#include "hybrid.h"

#include <memory>
#include "core/Parallel.h"

namespace {

static int 		_numberOfPenaltyFails;
static int 		_numberOfBatchFails;
static int 		_batchSize;
static iREAL		_batchError;

}

void delta::contact::detection::cleanHybridStatistics() {
  _numberOfPenaltyFails = 0;
  _numberOfBatchFails = 0;
  _batchSize = 0;
  _batchError = 0;
}

int delta::contact::detection::getPenaltyFails() {
  return _numberOfPenaltyFails;
}

int delta::contact::detection::getBatchFails() {
  return _numberOfBatchFails;
}

int delta::contact::detection::getBatchSize() {
  return _batchSize;
}

iREAL delta::contact::detection::getBatchError() {
  return _batchError;
}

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

#if defined(SharedTBB) && defined(peanoCall)

std::vector<delta::contact::contactpoint> delta::contact::detection::hybridWithPerTriangleFallBack(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfPointsOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int 		  particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfPointsOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int	      particleB,
  tarch::multicore::BooleanSemaphore &semaphore)
#else
std::vector<delta::contact::contactpoint> delta::contact::detection::hybridWithPerTriangleFallBack(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfPointsOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int 		  particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfPointsOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int	      particleB)
#endif
{

  __attribute__ ((aligned(byteAlignment))) iREAL MaxErrorOfPenalty = (epsilonA+epsilonB)/16;
  __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);

  #if defined(__INTEL_COMPILER)
  __assume_aligned(xCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryA, byteAlignment);

  __assume_aligned(xCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryB, byteAlignment);
  #endif

  //convert to number of points
  int numberOfTrianglesA = numberOfPointsOfGeometryA * 3;
  int numberOfTrianglesB = numberOfPointsOfGeometryB * 3;

  /* One slot per triangle of A (never B: the two meshes may have different
   * triangle counts). Each iA writes only its own slot, so the loop needs no
   * lock and the sweep at the end keeps the serial order - which is what fixes
   * the floating-point accumulation order downstream. */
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

    DELTA_OMP_SIMD
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
	  penaltySolver(xCoordinatesOfPointsOfGeometryA+(iA),
					yCoordinatesOfPointsOfGeometryA+(iA),
					zCoordinatesOfPointsOfGeometryA+(iA),
					xCoordinatesOfPointsOfGeometryB+(iB),
					yCoordinatesOfPointsOfGeometryB+(iB),
					zCoordinatesOfPointsOfGeometryB+(iB),
					xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB], MaxErrorOfPenalty, failed[iB]);

	  d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    // Per triangle pair fallback: only failed pairs rerun with bf, so a
    // fallback pair is bit-identical to brute force and successful penalty
    // pairs keep the iterative path.
    int failedCount = 0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (failed[iB])
      {
        failedCount++;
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

    #if DELTA_OMP
      #pragma omp critical
    #endif
    {
      _batchSize += numberOfPointsOfGeometryB;
      _batchError += MaxErrorOfPenalty;
      if (failedCount > 0)
      {
        _numberOfPenaltyFails += failedCount;
        _numberOfBatchFails += 1;
      }
    }

    // Grab the contacts and insert them into the result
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

  std::vector<contactpoint> result;
  for (std::size_t t = 0; t < perTriangle.size(); t++)
    result.insert(result.end(), perTriangle[t].begin(), perTriangle[t].end());
  return result;
}

std::vector<delta::contact::contactpoint> delta::contact::detection::hybridTriangleStat(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfPointsOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int       particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfPointsOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int       particleB)
{
  __attribute__ ((aligned(byteAlignment))) std::vector<contactpoint> result;

  #if defined(__INTEL_COMPILER)
  __assume_aligned(xCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryA, byteAlignment);

  __assume_aligned(xCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryB, byteAlignment);
  #endif

  #ifdef OMPTriangle
    #pragma omp parallel for schedule(static)
  #endif
  for (int iA=0; iA<numberOfPointsOfGeometryA*3; iA+=3)
  {
    __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);
    __attribute__ ((aligned(byteAlignment))) contactpoint *nearestContactPoint = nullptr;
    __attribute__ ((aligned(byteAlignment))) const iREAL MaxErrorOfPenaltyMethod = (epsilonA+epsilonB)/16;

    /* Heap, not 560 KB of stack: this runs inside a parallel region and the
     * fixed [10000] bound was never checked against the partner mesh. */
    const int scratch = numberOfPointsOfGeometryB * 3 + 3;
    std::vector<iREAL> xPA(scratch), yPA(scratch), zPA(scratch);
    std::vector<iREAL> xPB(scratch), yPB(scratch), zPB(scratch), d(scratch);
    std::unique_ptr<bool[]> failed(new bool[scratch]());
    __attribute__ ((aligned(byteAlignment))) iREAL dd = epsilonA+epsilonB;

    #ifdef OMPTriangle
      #pragma omp critical
    #endif
    {
      _batchSize += numberOfPointsOfGeometryB;
      _batchError += MaxErrorOfPenaltyMethod;
    }

    #if defined(__INTEL_COMPILER)
      #pragma forceinline recursive
    #endif
	#pragma omp simd
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3)
    {
        penaltySolver(	xCoordinatesOfPointsOfGeometryA+(iA),
						yCoordinatesOfPointsOfGeometryA+(iA),
						zCoordinatesOfPointsOfGeometryA+(iA),
						xCoordinatesOfPointsOfGeometryB+(iB),
						yCoordinatesOfPointsOfGeometryB+(iB),
						zCoordinatesOfPointsOfGeometryB+(iB),
						xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB], MaxErrorOfPenaltyMethod, failed[iB]);

        d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    int counter=0;
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3)
    {
      if (failed[iB])
      {
        counter++;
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

    #ifdef OMPTriangle
      #pragma omp critical
    #endif
    {
      _numberOfPenaltyFails += counter;
      if (counter > 0) _numberOfBatchFails += 1;
    }

    __attribute__ ((aligned(byteAlignment))) iREAL minD = 1E99;
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3) {
      minD          = std::min( d[iB], minD );
    }

    // Grab the closest one and insert it into the result
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3) {
      if ( d[iB] <= minD && d[iB] <= epsilonMargin) {
        contactpoint nearestContactPoint(xPA[iB], yPA[iB], zPA[iB], epsilonA, particleA, xPB[iB], yPB[iB], zPB[iB], epsilonB, particleB, frictionA && frictionB);
        hardenNormal(nearestContactPoint,
                     xCoordinatesOfPointsOfGeometryA+(iA), yCoordinatesOfPointsOfGeometryA+(iA), zCoordinatesOfPointsOfGeometryA+(iA),
                     xCoordinatesOfPointsOfGeometryB+(iB), yCoordinatesOfPointsOfGeometryB+(iB), zCoordinatesOfPointsOfGeometryB+(iB),
                     d[iB]);
        #ifdef OMPTriangle
          #pragma omp critical
        #endif
        result.push_back(nearestContactPoint);
      }
    }
  }
  return result;
}

#if defined(SharedTBB) && defined(peanoCall)
std::vector<delta::contact::contactpoint> delta::contact::detection::hybridWithPerBatchFallBack(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfPointsOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int       particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfPointsOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int       particleB,
  tarch::multicore::BooleanSemaphore &semaphore)
#else
std::vector<delta::contact::contactpoint> delta::contact::detection::hybridWithPerBatchFallBack(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfPointsOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int       particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfPointsOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int       particleB)
#endif
{
  __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);
  __attribute__ ((aligned(byteAlignment))) const iREAL MaxErrorOfPenalty = (epsilonA+epsilonB)/16;

  #if defined(__INTEL_COMPILER)
  __assume_aligned(xCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryA, byteAlignment);

  __assume_aligned(xCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryB, byteAlignment);
  #endif

  int numberOfTrianglesA = numberOfPointsOfGeometryA * 3;
  int numberOfTrianglesB = numberOfPointsOfGeometryB * 3;

  /* One slot per batch. Each batch writes only its own slot, so the loop needs
   * no lock and the sweep at the end keeps the order of the serial run - which
   * is what fixes the floating-point accumulation order downstream. */
  std::vector<std::vector<contactpoint>> perBatch(numberOfTrianglesA / 3);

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

    DELTA_OMP_SIMD
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
        penaltySolver(	xCoordinatesOfPointsOfGeometryA+(iA),
						yCoordinatesOfPointsOfGeometryA+(iA),
						zCoordinatesOfPointsOfGeometryA+(iA),
						xCoordinatesOfPointsOfGeometryB+(iB),
						yCoordinatesOfPointsOfGeometryB+(iB),
						zCoordinatesOfPointsOfGeometryB+(iB),
						xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB], MaxErrorOfPenalty, failed[iB]);

        d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    // Per triangle pair fallback: only failed pairs rerun with bf, so a
    // fallback pair is bit-identical to brute force and successful penalty
    // pairs keep the iterative path.
    int counter=0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (failed[iB])
      {
        counter++;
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

    #if DELTA_OMP
      #pragma omp critical
    #endif
    {
      _batchSize += numberOfPointsOfGeometryB;
      _batchError += MaxErrorOfPenalty;
      if (counter > 0)
      {
        _numberOfPenaltyFails += counter;
        _numberOfBatchFails += 1;
      }
    }

    // Grab the contacts and insert them into the result
    std::vector<contactpoint>& nearestContactPoint = perBatch[iA / 3];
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
  for (std::size_t t = 0; t < perBatch.size(); t++)
    result.insert(result.end(), perBatch[t].begin(), perBatch[t].end());
  return result;
}

std::vector<delta::contact::contactpoint> delta::contact::detection::hybridBatchStat(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfPointsOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int       particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfPointsOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int       particleB)
{
  __attribute__ ((aligned(byteAlignment))) std::vector<contactpoint> result;

  #if defined(__INTEL_COMPILER)
  __assume_aligned(xCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryA, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryA, byteAlignment);

  __assume_aligned(xCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(yCoordinatesOfPointsOfGeometryB, byteAlignment);
  __assume_aligned(zCoordinatesOfPointsOfGeometryB, byteAlignment);
  #endif

  #ifdef OMPTriangle
    #pragma omp parallel for schedule(static)
  #endif
  for (int iA=0; iA<numberOfPointsOfGeometryA*3; iA+=3)
  {
    __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);
    __attribute__ ((aligned(byteAlignment))) contactpoint *nearestContactPoint = nullptr;
    __attribute__ ((aligned(byteAlignment))) const iREAL MaxErrorOfPenaltyMethod = (epsilonA+epsilonB)/16;
    __attribute__ ((aligned(byteAlignment))) iREAL dd = epsilonA+epsilonB;

    /* Heap, not 560 KB of stack: this runs inside a parallel region and the
     * fixed [10000] bound was never checked against the partner mesh. */
    const int scratch = numberOfPointsOfGeometryB * 3 + 3;
    std::vector<iREAL> xPA(scratch), yPA(scratch), zPA(scratch);
    std::vector<iREAL> xPB(scratch), yPB(scratch), zPB(scratch), d(scratch);
    std::unique_ptr<bool[]> failed(new bool[scratch]());

    #ifdef OMPTriangle
      #pragma omp critical
    #endif
    {
      _batchSize += numberOfPointsOfGeometryB;
      _batchError += MaxErrorOfPenaltyMethod;
    }

    #if defined(__INTEL_COMPILER)
      #pragma forceinline recursive
      #pragma omp simd
    #else
      #pragma omp simd
    #endif
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3)
    {
        failed[iB] = 0;
        penaltySolver(	xCoordinatesOfPointsOfGeometryA+(iA),
						yCoordinatesOfPointsOfGeometryA+(iA),
						zCoordinatesOfPointsOfGeometryA+(iA),
						xCoordinatesOfPointsOfGeometryB+(iB),
						yCoordinatesOfPointsOfGeometryB+(iB),
						zCoordinatesOfPointsOfGeometryB+(iB),
						xPA[iB], yPA[iB], zPA[iB], xPB[iB], yPB[iB], zPB[iB], MaxErrorOfPenaltyMethod, failed[iB]);

        d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    int counter=0;
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3)
    {
      if (failed[iB])
      {
        counter++;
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

    #ifdef OMPTriangle
      #pragma omp critical
    #endif
    {
      _numberOfPenaltyFails += counter;
      if (counter > 0) _numberOfBatchFails += 1;
    }

    __attribute__ ((aligned(byteAlignment))) iREAL minD = 1E99;
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3) {
      minD          = std::min( d[iB], minD );
    }

    // Grab the closest one and insert it into the result
    for (int iB=0; iB<numberOfPointsOfGeometryB*3; iB+=3) {
      if ( d[iB] <= minD && d[iB] <= epsilonMargin) {
        contactpoint nearestContactPoint(xPA[iB], yPA[iB], zPA[iB], epsilonA, particleA, xPB[iB], yPB[iB], zPB[iB], epsilonB, particleB, frictionA && frictionB);
        hardenNormal(nearestContactPoint,
                     xCoordinatesOfPointsOfGeometryA+(iA), yCoordinatesOfPointsOfGeometryA+(iA), zCoordinatesOfPointsOfGeometryA+(iA),
                     xCoordinatesOfPointsOfGeometryB+(iB), yCoordinatesOfPointsOfGeometryB+(iB), zCoordinatesOfPointsOfGeometryB+(iB),
                     d[iB]);
        #ifdef OMPTriangle
          #pragma omp critical
        #endif
        result.push_back(nearestContactPoint);
      }
    }
  }
  return result;
}

