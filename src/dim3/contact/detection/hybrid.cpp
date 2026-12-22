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

#include <algorithm>
#include <memory>
#include "core/Parallel.h"
#include "dim3/contact/detection/hardennormal.h"

namespace {

static int 		_numberOfPenaltyFails;
static int 		_numberOfBatchFails;
static int 		_batchSize;
static iREAL		_batchError;

/* Reused per-thread scratch for the outer-triangle loops; see penalty.cpp. */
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

/* Sound AABB precheck for hybrid's fallback: if the triangle bounding boxes
 * are farther apart than the contact margin, no point of the two triangles can
 * be within the margin, so bfSolver would emit nothing and is skipped. */
struct AABB { iREAL mn[3], mx[3]; };

inline void triAABB(const iREAL* x, const iREAL* y, const iREAL* z, AABB& b) {
  b.mn[0] = std::min(x[0], std::min(x[1], x[2]));
  b.mx[0] = std::max(x[0], std::max(x[1], x[2]));
  b.mn[1] = std::min(y[0], std::min(y[1], y[2]));
  b.mx[1] = std::max(y[0], std::max(y[1], y[2]));
  b.mn[2] = std::min(z[0], std::min(z[1], z[2]));
  b.mx[2] = std::max(z[0], std::max(z[1], z[2]));
}

inline bool aabbFartherThan(const AABB& a, const AABB& b, iREAL margin) {
  const iREAL dx = std::max((iREAL)0, std::max(a.mn[0] - b.mx[0], b.mn[0] - a.mx[0]));
  const iREAL dy = std::max((iREAL)0, std::max(a.mn[1] - b.mx[1], b.mn[1] - a.mx[1]));
  const iREAL dz = std::max((iREAL)0, std::max(a.mn[2] - b.mx[2], b.mn[2] - a.mx[2]));
  const iREAL m = margin * (1.0 + 1e-12);  /* conservative on rounding */
  return dx * dx + dy * dy + dz * dz > m * m;
}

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

  std::vector<AABB> aabbB(numberOfTrianglesB / 3);
  for (int t = 0; t < numberOfTrianglesB / 3; ++t)
    triAABB(xCoordinatesOfPointsOfGeometryB + 3*t,
            yCoordinatesOfPointsOfGeometryB + 3*t,
            zCoordinatesOfPointsOfGeometryB + 3*t, aabbB[t]);

  /* One slot per triangle of A (never B: the two meshes may have different
   * triangle counts). Each iA writes only its own slot, so the loop needs no
   * lock and the sweep at the end keeps the serial order - which is what fixes
   * the floating-point accumulation order downstream. */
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
    AABB aabbA;
    triAABB(xCoordinatesOfPointsOfGeometryA+iA, yCoordinatesOfPointsOfGeometryA+iA,
            zCoordinatesOfPointsOfGeometryA+iA, aabbA);

    penaltySolverBlock(xCoordinatesOfPointsOfGeometryA+(iA),
                       yCoordinatesOfPointsOfGeometryA+(iA),
                       zCoordinatesOfPointsOfGeometryA+(iA),
                       xCoordinatesOfPointsOfGeometryB,
                       yCoordinatesOfPointsOfGeometryB,
                       zCoordinatesOfPointsOfGeometryB,
                       numberOfTrianglesB / 3,
                       xPA, yPA, zPA, xPB, yPB, zPB, failed,
                       4 /* bail to bf after 4 Newton iterations */);
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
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
        if (aabbFartherThan(aabbA, aabbB[iB / 3], epsilonMargin)) {
          /* AABB separation > contact margin: bf would emit no contact.
           * Failed-lane points may lie outside the triangle, so force the
           * stored distance out of the margin as well. */
          d[iB] = 1e99;
          continue;
        }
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

  const int numberOfTrianglesB = numberOfPointsOfGeometryB * 3;

  std::vector<AABB> aabbB(numberOfTrianglesB / 3);
  for (int t = 0; t < numberOfTrianglesB / 3; ++t)
    triAABB(xCoordinatesOfPointsOfGeometryB + 3*t,
            yCoordinatesOfPointsOfGeometryB + 3*t,
            zCoordinatesOfPointsOfGeometryB + 3*t, aabbB[t]);
  #ifdef OMPTriangle
    #pragma omp parallel for schedule(static)
  #endif
  for (int iA=0; iA<numberOfPointsOfGeometryA*3; iA+=3)
  {
    __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);
    __attribute__ ((aligned(byteAlignment))) contactpoint *nearestContactPoint = nullptr;
    __attribute__ ((aligned(byteAlignment))) const iREAL MaxErrorOfPenaltyMethod = (epsilonA+epsilonB)/16;
    __attribute__ ((aligned(byteAlignment))) iREAL dd = epsilonA+epsilonB;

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
    AABB aabbA;
    triAABB(xCoordinatesOfPointsOfGeometryA+iA, yCoordinatesOfPointsOfGeometryA+iA,
            zCoordinatesOfPointsOfGeometryA+iA, aabbA);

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
    penaltySolverBlock(xCoordinatesOfPointsOfGeometryA+(iA),
                       yCoordinatesOfPointsOfGeometryA+(iA),
                       zCoordinatesOfPointsOfGeometryA+(iA),
                       xCoordinatesOfPointsOfGeometryB,
                       yCoordinatesOfPointsOfGeometryB,
                       zCoordinatesOfPointsOfGeometryB,
                       numberOfTrianglesB / 3,
                       xPA, yPA, zPA, xPB, yPB, zPB, failed,
                       4 /* bail to bf after 4 Newton iterations */);
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    int counter=0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (failed[iB])
      {
        counter++;
        if (aabbFartherThan(aabbA, aabbB[iB / 3], epsilonMargin)) {
          /* AABB separation > contact margin: bf would emit no contact.
           * Failed-lane points may lie outside the triangle, so force the
           * stored distance out of the margin as well. */
          d[iB] = 1e99;
          continue;
        }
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
    for (int iB=0; iB<numberOfTrianglesB; iB+=3) {
      minD          = std::min( d[iB], minD );
    }

    // Grab the closest one and insert it into the result
    for (int iB=0; iB<numberOfTrianglesB; iB+=3) {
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

  std::vector<AABB> aabbB(numberOfTrianglesB / 3);
  for (int t = 0; t < numberOfTrianglesB / 3; ++t)
    triAABB(xCoordinatesOfPointsOfGeometryB + 3*t,
            yCoordinatesOfPointsOfGeometryB + 3*t,
            zCoordinatesOfPointsOfGeometryB + 3*t, aabbB[t]);

  /* One slot per batch. Each batch writes only its own slot, so the loop needs
   * no lock and the sweep at the end keeps the order of the serial run - which
   * is what fixes the floating-point accumulation order downstream. */
  std::vector<std::vector<contactpoint>> perBatch(numberOfTrianglesA / 3);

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
    AABB aabbA;
    triAABB(xCoordinatesOfPointsOfGeometryA+iA, yCoordinatesOfPointsOfGeometryA+iA,
            zCoordinatesOfPointsOfGeometryA+iA, aabbA);

    penaltySolverBlock(xCoordinatesOfPointsOfGeometryA+(iA),
                       yCoordinatesOfPointsOfGeometryA+(iA),
                       zCoordinatesOfPointsOfGeometryA+(iA),
                       xCoordinatesOfPointsOfGeometryB,
                       yCoordinatesOfPointsOfGeometryB,
                       zCoordinatesOfPointsOfGeometryB,
                       numberOfTrianglesB / 3,
                       xPA, yPA, zPA, xPB, yPB, zPB, failed,
                       4 /* bail to bf after 4 Newton iterations */);
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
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
        if (aabbFartherThan(aabbA, aabbB[iB / 3], epsilonMargin)) {
          /* AABB separation > contact margin: bf would emit no contact.
           * Failed-lane points may lie outside the triangle, so force the
           * stored distance out of the margin as well. */
          d[iB] = 1e99;
          continue;
        }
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

  const int numberOfTrianglesB = numberOfPointsOfGeometryB * 3;

  std::vector<AABB> aabbB(numberOfTrianglesB / 3);
  for (int t = 0; t < numberOfTrianglesB / 3; ++t)
    triAABB(xCoordinatesOfPointsOfGeometryB + 3*t,
            yCoordinatesOfPointsOfGeometryB + 3*t,
            zCoordinatesOfPointsOfGeometryB + 3*t, aabbB[t]);
  #ifdef OMPTriangle
    #pragma omp parallel for schedule(static)
  #endif
  for (int iA=0; iA<numberOfPointsOfGeometryA*3; iA+=3)
  {
    __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);
    __attribute__ ((aligned(byteAlignment))) contactpoint *nearestContactPoint = nullptr;
    __attribute__ ((aligned(byteAlignment))) const iREAL MaxErrorOfPenaltyMethod = (epsilonA+epsilonB)/16;
    __attribute__ ((aligned(byteAlignment))) iREAL dd = epsilonA+epsilonB;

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
    AABB aabbA;
    triAABB(xCoordinatesOfPointsOfGeometryA+iA, yCoordinatesOfPointsOfGeometryA+iA,
            zCoordinatesOfPointsOfGeometryA+iA, aabbA);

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
    penaltySolverBlock(xCoordinatesOfPointsOfGeometryA+(iA),
                       yCoordinatesOfPointsOfGeometryA+(iA),
                       zCoordinatesOfPointsOfGeometryA+(iA),
                       xCoordinatesOfPointsOfGeometryB,
                       yCoordinatesOfPointsOfGeometryB,
                       zCoordinatesOfPointsOfGeometryB,
                       numberOfTrianglesB / 3,
                       xPA, yPA, zPA, xPB, yPB, zPB, failed,
                       4 /* bail to bf after 4 Newton iterations */);
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      d[iB] = std::sqrt(((xPB[iB]-xPA[iB])*(xPB[iB]-xPA[iB]))+((yPB[iB]-yPA[iB])*(yPB[iB]-yPA[iB]))+((zPB[iB]-zPA[iB])*(zPB[iB]-zPA[iB])));
    }

    int counter=0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (failed[iB])
      {
        counter++;
        if (aabbFartherThan(aabbA, aabbB[iB / 3], epsilonMargin)) {
          /* AABB separation > contact margin: bf would emit no contact.
           * Failed-lane points may lie outside the triangle, so force the
           * stored distance out of the margin as well. */
          d[iB] = 1e99;
          continue;
        }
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
    for (int iB=0; iB<numberOfTrianglesB; iB+=3) {
      minD          = std::min( d[iB], minD );
    }

    // Grab the closest one and insert it into the result
    for (int iB=0; iB<numberOfTrianglesB; iB+=3) {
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

