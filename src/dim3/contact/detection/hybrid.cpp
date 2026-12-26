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
#include <cstdlib>
#include "core/Parallel.h"
#include "dim3/contact/detection/hardennormal.h"
#include "dim3/contact/detection/penalty_boundary_aware.h"
#include "dim3/contact/detection/simd2.h"

namespace {

static int 		_numberOfPenaltyFails;
static int 		_numberOfBatchFails;
static int 		_batchSize;
static iREAL		_batchError;

/* Sound AABB precheck for hybrid's fallback: if the triangle bounding boxes
 * are farther apart than the contact margin, no point of the two triangles can
 * be within the margin, so bfSolver would emit nothing and is skipped. */
struct AABB { iREAL mn[3], mx[3]; };

/* Reused per-thread scratch for the outer-triangle loops; see penalty.cpp. */
struct Scratch {
  std::vector<AABB> aabbB;
  std::vector<std::vector<delta::contact::contactpoint> > perTriangle;
  std::vector<iREAL> xPA, yPA, zPA, xPB, yPB, zPB, d;
  std::unique_ptr<bool[]> failed;
  int failedCapacity = 0;
  /* hoisted-gate compaction (see hybridImpl): per-A-triangle list of B
   * triangles whose AABBs overlap the contact margin, with gathered coords */
  std::vector<int> idx;
  std::vector<iREAL> gx, gy, gz, gPAx, gPAy, gPAz, gPBx, gPBy, gPBz;
  std::unique_ptr<bool[]> gfailed;
  int gCapacity = 0;
  /* 2D-fallback compaction: failed pairs gathered contiguously for the
   * SIMD block solver (lanes must be consecutive triangles) */
  std::vector<int> fIdx;
  std::vector<int> fPos;      /* gathered slot j -> failed-list position */
  std::vector<iREAL> fx, fy, fz;
  std::unique_ptr<bool[]> fsolved;
  int fCapacity = 0;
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
  void ensureGathered(int count) {
    if (static_cast<int>(idx.size()) < count) {
      idx.resize(count);
      gx.resize(3*count); gy.resize(3*count); gz.resize(3*count);
      gPAx.resize(3*count); gPAy.resize(3*count); gPAz.resize(3*count);
      gPBx.resize(3*count); gPBy.resize(3*count); gPBz.resize(3*count);
    }
    /* penaltySolverBlock indexes failed[] by vertex offset (slot*3), so the
     * flag array must be vertex-sized like the pre-gather one. */
    if (3*count + 3 > gCapacity) {
      gfailed.reset(new bool[3*count + 3]);
      gCapacity = 3*count + 3;
    }
  }
  void ensureFailed(int count) {
    const int padded = count + delta::contact::detection::simd::kSimdLanes;
    if (static_cast<int>(fIdx.size()) < count) {
      fIdx.resize(count);
      fPos.resize(count);
    }
    if (static_cast<int>(fx.size()) < 3*padded) {
      fx.resize(3*padded); fy.resize(3*padded); fz.resize(3*padded);
    }
    /* The tail block of a non-multiple-of-lanes failed set still issues the
     * full SIMD load; zero the unused tail triangles so no lane reads past the
     * live range. */
    std::fill(fx.begin() + 3*count, fx.begin() + 3*padded, 0.0);
    std::fill(fy.begin() + 3*count, fy.begin() + 3*padded, 0.0);
    std::fill(fz.begin() + 3*count, fz.begin() + 3*padded, 0.0);
    if (count > fCapacity) {
      fsolved.reset(new bool[count]);
      fCapacity = count;
    }
  }
};
thread_local Scratch threadScratch;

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

/*
 * Shared body of hybrid and hybrid2d. Gate hoisted before the penalty-block
 * attempt (2026-12-22): each A triangle first compacts the list of B
 * triangles whose AABBs overlap the contact margin, and penaltySolverBlock
 * runs only on those pairs. The AABB test is a sound lower bound on the true
 * triangle distance, so a gated-out pair can never emit a contact (bf's
 * wrapper skips the very same pairs); the block solver is lane-independent,
 * so the surviving pairs keep bit-identical penalty results.
 *
 * use2dFallback: hybrid2d replaces the scalar bf fallback for coplanar /
 * parallel pairs with the 2D projection solver (coplanarParallelSolver) -
 * faster but not bit-identical to bf on those pairs; non-coplanar failed
 * pairs still rerun bfSolver and stay bit-identical.
 */
namespace {
namespace simd = delta::contact::detection::simd;
using delta::contact::detection::penaltySolverBlock;
using delta::contact::detection::bfSolver;
using delta::contact::detection::coplanarParallelSolver;
using delta::contact::contactpoint;
std::vector<contactpoint> hybridImpl(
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
  const bool      use2dFallback)
{
  __attribute__ ((aligned(byteAlignment))) iREAL MaxErrorOfPenalty = (epsilonA+epsilonB)/16;
  __attribute__ ((aligned(byteAlignment))) iREAL epsilonMargin = (epsilonA+epsilonB);

  int numberOfTrianglesA = numberOfPointsOfGeometryA * 3;
  int numberOfTrianglesB = numberOfPointsOfGeometryB * 3;

  std::vector<AABB>& aabbB = threadScratch.aabbB;
  aabbB.resize(numberOfTrianglesB / 3);
  for (int t = 0; t < numberOfTrianglesB / 3; ++t)
    triAABB(xCoordinatesOfPointsOfGeometryB + 3*t,
            yCoordinatesOfPointsOfGeometryB + 3*t,
            zCoordinatesOfPointsOfGeometryB + 3*t, aabbB[t]);

  /* One slot per triangle of A (never B: the two meshes may have different
   * triangle counts). Each iA writes only its own slot, so the loop needs no
   * lock and the sweep at the end keeps the order of the serial run - which
   * is what fixes the floating-point accumulation order downstream. */
  std::vector<std::vector<contactpoint> >& perTriangle = threadScratch.perTriangle;
  perTriangle.resize(numberOfTrianglesA / 3);
  for (std::size_t t = 0; t < perTriangle.size(); ++t) perTriangle[t].clear();

  DELTA_OMP_PARALLEL_FOR_IF(numberOfTrianglesA >= delta::core::parallel::kForkJoinGrain)
  for(int iA=0; iA<numberOfTrianglesA; iA+=3)
  {
    const int nearCapacity = numberOfTrianglesB / 3;
    threadScratch.ensureGathered(nearCapacity);
    int* nearIdx = threadScratch.idx.data();
    iREAL* gx = threadScratch.gx.data();
    iREAL* gy = threadScratch.gy.data();
    iREAL* gz = threadScratch.gz.data();
    iREAL* gPAx = threadScratch.gPAx.data();
    iREAL* gPAy = threadScratch.gPAy.data();
    iREAL* gPAz = threadScratch.gPAz.data();
    iREAL* gPBx = threadScratch.gPBx.data();
    iREAL* gPBy = threadScratch.gPBy.data();
    iREAL* gPBz = threadScratch.gPBz.data();
    bool* gfailed = threadScratch.gfailed.get();
    AABB aabbA;
    triAABB(xCoordinatesOfPointsOfGeometryA+iA, yCoordinatesOfPointsOfGeometryA+iA,
            zCoordinatesOfPointsOfGeometryA+iA, aabbA);

    /* Hoisted AABB gate + compaction. */
    int nearCount = 0;
    for (int iB=0; iB<numberOfTrianglesB; iB+=3)
    {
      if (aabbFartherThan(aabbA, aabbB[iB / 3], epsilonMargin)) continue;
      const int g = nearCount * 3;
      nearIdx[nearCount] = iB / 3;   /* triangle index; scaled back on read */
      gx[g]   = xCoordinatesOfPointsOfGeometryB[iB];
      gx[g+1] = xCoordinatesOfPointsOfGeometryB[iB+1];
      gx[g+2] = xCoordinatesOfPointsOfGeometryB[iB+2];
      gy[g]   = yCoordinatesOfPointsOfGeometryB[iB];
      gy[g+1] = yCoordinatesOfPointsOfGeometryB[iB+1];
      gy[g+2] = yCoordinatesOfPointsOfGeometryB[iB+2];
      gz[g]   = zCoordinatesOfPointsOfGeometryB[iB];
      gz[g+1] = zCoordinatesOfPointsOfGeometryB[iB+1];
      gz[g+2] = zCoordinatesOfPointsOfGeometryB[iB+2];
      ++nearCount;
    }

    if (nearCount > 0)
    {
      penaltySolverBlock(xCoordinatesOfPointsOfGeometryA+(iA),
                         yCoordinatesOfPointsOfGeometryA+(iA),
                         zCoordinatesOfPointsOfGeometryA+(iA),
                         gx, gy, gz, nearCount,
                         gPAx, gPAy, gPAz, gPBx, gPBy, gPBz, gfailed,
                         4 /* bail to bf after 4 Newton iterations */);
    }
    threadScratch.ensure(nearCount + 3);
    iREAL* d = threadScratch.d.data();
    for (int j=0; j<nearCount; ++j)
    {
      const int i = j * 3;
      d[j] = std::sqrt(((gPBx[i]-gPAx[i])*(gPBx[i]-gPAx[i]))+((gPBy[i]-gPAy[i])*(gPBy[i]-gPAy[i]))+((gPBz[i]-gPAz[i])*(gPBz[i]-gPAz[i])));
    }

    // Per gathered pair fallback: only failed pairs rerun the exact solvers,
    // so a fallback pair is bit-identical to brute force (hybrid) or solved
    // by the 2D projection solver (hybrid2d, coplanar/parallel only).
    int failedCount = 0;
    int fCount = 0;
    int* fPos = nullptr;
    bool* fsolved = nullptr;
    if (use2dFallback)
    {
      /* compact the failed pairs so the SIMD block solver sees consecutive
       * triangles (its lanes load from contiguous SoA) */
      threadScratch.ensureFailed(nearCount);
      int* fIdx = threadScratch.fIdx.data();
      iREAL* fx = threadScratch.fx.data();
      iREAL* fy = threadScratch.fy.data();
      iREAL* fz = threadScratch.fz.data();
      bool* fsolvedLocal = threadScratch.fsolved.get();
      int* fPosLocal = threadScratch.fPos.data();
      fsolved = fsolvedLocal;
      fPos = fPosLocal;
      for (int j = 0; j < nearCount; ++j)
      {
        fPos[j] = -1;
        if (!gfailed[j * 3]) continue;
        const int i = j * 3;
        fPos[j] = fCount;
        fIdx[fCount] = j;
        fx[3*fCount]   = gx[i];
        fx[3*fCount+1] = gx[i+1];
        fx[3*fCount+2] = gx[i+2];
        fy[3*fCount]   = gy[i];
        fy[3*fCount+1] = gy[i+1];
        fy[3*fCount+2] = gy[i+2];
        fz[3*fCount]   = gz[i];
        fz[3*fCount+1] = gz[i+1];
        fz[3*fCount+2] = gz[i+2];
        fsolved[fCount] = false;
        ++fCount;
      }
      /* SIMD block pass over the failed set */
      static const bool forceScalar = getenv("HYBRID2D_SCALAR") != nullptr;
      for (int k = 0; forceScalar ? fCount : (k < fCount); k += simd::kSimdLanes)
      {
        if (forceScalar) break;
        const int lanes = std::min(simd::kSimdLanes, fCount - k);
        iREAL oPAx[simd::kSimdLanes], oPAy[simd::kSimdLanes], oPAz[simd::kSimdLanes];
        iREAL oPBx[simd::kSimdLanes], oPBy[simd::kSimdLanes], oPBz[simd::kSimdLanes];
        bool okL[simd::kSimdLanes];
        delta::contact::detection::coplanarParallelSolverBlock(
            xCoordinatesOfPointsOfGeometryA+(iA),
            yCoordinatesOfPointsOfGeometryA+(iA),
            zCoordinatesOfPointsOfGeometryA+(iA),
            fx, fy, fz, k, lanes,
            oPAx, oPAy, oPAz, oPBx, oPBy, oPBz, okL);
        for (int l = 0; l < lanes; ++l)
        {
          if (!okL[l]) continue;   /* degenerate/not parallel: scalar path */
          const int j = fIdx[k + l];
          const int i = j * 3;
          gPAx[i] = oPAx[l]; gPAy[i] = oPAy[l]; gPAz[i] = oPAz[l];
          gPBx[i] = oPBx[l]; gPBy[i] = oPBy[l]; gPBz[i] = oPBz[l];
          fsolved[k + l] = true;
        }
      }
    }
    for (int j=0; j<nearCount; ++j)
    {
      if (gfailed[j * 3])   /* block flags are stored per vertex offset */
      {
        failedCount++;
        const int i = j * 3;
        const int iB = nearIdx[j] * 3;
        bool solved2d = false;
        if (use2dFallback)
        {
          /* block pass already wrote witnesses for lanes it could solve */
          solved2d = fPos[j] >= 0 && fsolved[fPos[j]];
        }
        if (!solved2d)
        {
          if (use2dFallback)
          {
            solved2d = delta::contact::detection::coplanarParallelSolver(
                xCoordinatesOfPointsOfGeometryA+(iA),
                yCoordinatesOfPointsOfGeometryA+(iA),
                zCoordinatesOfPointsOfGeometryA+(iA),
                xCoordinatesOfPointsOfGeometryB+(iB),
                yCoordinatesOfPointsOfGeometryB+(iB),
                zCoordinatesOfPointsOfGeometryB+(iB),
                gPAx[i], gPAy[i], gPAz[i], gPBx[i], gPBy[i], gPBz[i]);
          }
          if (!solved2d)
          {
            bfSolver(xCoordinatesOfPointsOfGeometryA+(iA),
                     yCoordinatesOfPointsOfGeometryA+(iA),
                     zCoordinatesOfPointsOfGeometryA+(iA),
                     xCoordinatesOfPointsOfGeometryB+(iB),
                     yCoordinatesOfPointsOfGeometryB+(iB),
                     zCoordinatesOfPointsOfGeometryB+(iB),
                     gPAx[i], gPAy[i], gPAz[i], gPBx[i], gPBy[i], gPBz[i]);
          }
        }
        d[j] = std::sqrt(((gPBx[i]-gPAx[i])*(gPBx[i]-gPAx[i]))+((gPBy[i]-gPAy[i])*(gPBy[i]-gPAy[i]))+((gPBz[i]-gPAz[i])*(gPBz[i]-gPAz[i])));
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

    // Grab the contacts and insert them into the result (gathered order is
    // ascending iB, so the contact order matches the ungated run).
    std::vector<contactpoint>& nearestContactPoint = perTriangle[iA / 3];
    int hits = 0;
    for (int j=0; j<nearCount; ++j)
    {
      hits += (d[j] <= epsilonMargin);
    }
    nearestContactPoint.resize(hits);

    for (int j=0, next=0; j<nearCount; ++j)
    {
      if (d[j] <= epsilonMargin)
      {
        const int i = j * 3;
        const int iB = nearIdx[j] * 3;
        contactpoint cp(gPAx[i], gPAy[i], gPAz[i], epsilonA, particleA, gPBx[i], gPBy[i], gPBz[i], epsilonB, particleB, frictionA && frictionB);

        hardenNormal(cp,
                     xCoordinatesOfPointsOfGeometryA+(iA), yCoordinatesOfPointsOfGeometryA+(iA), zCoordinatesOfPointsOfGeometryA+(iA),
                     xCoordinatesOfPointsOfGeometryB+(iB), yCoordinatesOfPointsOfGeometryB+(iB), zCoordinatesOfPointsOfGeometryB+(iB),
                     d[j]);
        cp.triangleA = iA / 3;
        cp.triangleB = iB / 3;

        nearestContactPoint[next++] = cp;
      }
    }
  }

  std::vector<contactpoint> result;
  for (std::size_t t = 0; t < perTriangle.size(); t++)
    result.insert(result.end(), perTriangle[t].begin(), perTriangle[t].end());
  return result;
}
}  // namespace

std::vector<delta::contact::contactpoint> delta::contact::detection::hybridWithPerTriangleFallBack(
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
  return hybridImpl(xCoordinatesOfPointsOfGeometryA, yCoordinatesOfPointsOfGeometryA,
                    zCoordinatesOfPointsOfGeometryA, numberOfPointsOfGeometryA,
                    epsilonA, frictionA, particleA,
                    xCoordinatesOfPointsOfGeometryB, yCoordinatesOfPointsOfGeometryB,
                    zCoordinatesOfPointsOfGeometryB, numberOfPointsOfGeometryB,
                    epsilonB, frictionB, particleB, false /* bf fallback */);
}

std::vector<delta::contact::contactpoint> delta::contact::detection::hybrid2dWithPerTriangleFallBack(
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
  return hybridImpl(xCoordinatesOfPointsOfGeometryA, yCoordinatesOfPointsOfGeometryA,
                    zCoordinatesOfPointsOfGeometryA, numberOfPointsOfGeometryA,
                    epsilonA, frictionA, particleA,
                    xCoordinatesOfPointsOfGeometryB, yCoordinatesOfPointsOfGeometryB,
                    zCoordinatesOfPointsOfGeometryB, numberOfPointsOfGeometryB,
                    epsilonB, frictionB, particleB, true /* 2D fallback */);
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
        nearestContactPoint.triangleA = iA / 3;
        nearestContactPoint.triangleB = iB / 3;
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
        cp.triangleA = iA / 3;
        cp.triangleB = iB / 3;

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
        nearestContactPoint.triangleA = iA / 3;
        nearestContactPoint.triangleB = iB / 3;
        #ifdef OMPTriangle
          #pragma omp critical
        #endif
        result.push_back(nearestContactPoint);
      }
    }
  }
  return result;
}

