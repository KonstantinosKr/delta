/*
 * Direct triangle-triangle narrowphase tests (SPEC section 2, thesis 5.4-5.6).
 *
 * Checks:
 *   - unequal triangle counts do not read/write past the SoA arrays
 *   - hybrid matches brute force bit-for-bit on analytic configurations
 *     (vertex-face, edge-edge, parallel/coplanar, touching, degenerate)
 *   - fallback statistics are recorded
 *   - contact depth carries no constant epsilon preload for separated triangles
 *   - hybrid() emits a valid normal at zero distance (plain penalty has
 *     no fallback and emits nothing there)
 *   - a zero-depth approaching contact can still push through the force path
 *
 * Wired into CMakeLists as delta_narrowphase_test (ctest name: narrowphase);
 * CHECK() is used because Release builds define -DNDEBUG.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/ContactParams.h"
#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/hybrid.h"
#include "dim3/contact/detection/penalty.h"
#include "dim3/contact/forces/forces.h"

using delta::contact::contactpoint;
using delta::contact::detection::bf;
using delta::contact::detection::penalty;
using delta::contact::detection::hybridWithPerTriangleFallBack;
using delta::contact::detection::hybrid2dWithPerTriangleFallBack;
using delta::contact::detection::hybridWithPerBatchFallBack;
using delta::contact::detection::cleanHybridStatistics;
using delta::contact::detection::getPenaltyFails;
using delta::contact::detection::getBatchFails;
using delta::contact::detection::penaltyStat;
using delta::contact::detection::cleanPenaltyStatistics;
using delta::contact::detection::getPenaltyIterationStatistics;

typedef std::vector<contactpoint> Contacts;

static int failures = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                                  \
  do {                                                                         \
    const iREAL _a = (a), _b = (b), _t = (tol);                                \
    if (!(std::fabs(_a - _b) <= _t)) {                                         \
      std::printf("FAIL %s:%d  |%g - %g| > %g\n", __FILE__, __LINE__, _a, _b, _t); \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

struct Soup
{
  std::vector<iREAL> x, y, z;
  int triangles() const { return static_cast<int>(x.size() / 3); }
};

static void addTri(Soup& s,
                   iREAL ax, iREAL ay, iREAL az,
                   iREAL bx, iREAL by, iREAL bz,
                   iREAL cx, iREAL cy, iREAL cz)
{
  s.x.push_back(ax); s.y.push_back(ay); s.z.push_back(az);
  s.x.push_back(bx); s.y.push_back(by); s.z.push_back(bz);
  s.x.push_back(cx); s.y.push_back(cy); s.z.push_back(cz);
}

static Contacts runBF(const Soup& A, const Soup& B, iREAL epsA, iREAL epsB)
{
  return bf(A.x.data(), A.y.data(), A.z.data(), A.triangles(), epsA, true, 1,
            B.x.data(), B.y.data(), B.z.data(), B.triangles(), epsB, true, 2);
}

static Contacts runHybrid(const Soup& A, const Soup& B, iREAL epsA, iREAL epsB)
{
  return hybridWithPerTriangleFallBack(
      A.x.data(), A.y.data(), A.z.data(), A.triangles(), epsA, true, 1,
      B.x.data(), B.y.data(), B.z.data(), B.triangles(), epsB, true, 2);
}

static Contacts runHybridBatch(const Soup& A, const Soup& B, iREAL epsA, iREAL epsB)
{
  return hybridWithPerBatchFallBack(
      A.x.data(), A.y.data(), A.z.data(), A.triangles(), epsA, true, 1,
      B.x.data(), B.y.data(), B.z.data(), B.triangles(), epsB, true, 2);
}

static Contacts runHybrid2d(const Soup& A, const Soup& B, iREAL epsA, iREAL epsB)
{
  return hybrid2dWithPerTriangleFallBack(
      A.x.data(), A.y.data(), A.z.data(), A.triangles(), epsA, true, 1,
      B.x.data(), B.y.data(), B.z.data(), B.triangles(), epsB, true, 2);
}

static Contacts runPenalty(const Soup& A, const Soup& B, iREAL epsA, iREAL epsB)
{
  return penalty(A.x.data(), A.y.data(), A.z.data(), A.triangles(), epsA, true, 1,
                 B.x.data(), B.y.data(), B.z.data(), B.triangles(), epsB, true, 2);
}

static bool sameBits(iREAL a, iREAL b)
{
  return std::memcmp(&a, &b, sizeof(iREAL)) == 0;
}

static bool isFiniteReal(iREAL v)
{
  return v == v && v < 1.0e300 && v > -1.0e300;
}

static void checkUnitNormal(const contactpoint& cp)
{
  const iREAL len = std::sqrt(cp.normal[0]*cp.normal[0] +
                              cp.normal[1]*cp.normal[1] +
                              cp.normal[2]*cp.normal[2]);
  CHECK(isFiniteReal(len));
  CHECK_NEAR(len, 1.0, 1e-9);
}

static void checkSameFull(const Contacts& a, const Contacts& b, const char* what)
{
  if (a.size() != b.size())
  {
    std::printf("FAIL %s: count %zu != %zu\n", what, a.size(), b.size());
    ++failures;
    return;
  }
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    CHECK(a[i].master == b[i].master);
    CHECK(a[i].slave == b[i].slave);
    CHECK(sameBits(a[i].depth, b[i].depth));
    CHECK(sameBits(a[i].getDistance(), b[i].getDistance()));
    for (int d = 0; d < 3; ++d)
    {
      CHECK(sameBits(a[i].x[d], b[i].x[d]));
      CHECK(sameBits(a[i].normal[d], b[i].normal[d]));
      CHECK(sameBits(a[i].P[d], b[i].P[d]));
      CHECK(sameBits(a[i].Q[d], b[i].Q[d]));
    }
  }
}

/* Parallel/coplanar penalty solutions need not choose the same point on a flat
 * face as brute force, but the distance, normal and depth must match exactly. */
static void checkSameDistanceAndNormal(const Contacts& a, const Contacts& b,
                                       const char* what)
{
  if (a.size() != b.size())
  {
    std::printf("FAIL %s: count %zu != %zu\n", what, a.size(), b.size());
    ++failures;
    return;
  }
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    CHECK(a[i].master == b[i].master);
    CHECK(a[i].slave == b[i].slave);
    CHECK(sameBits(a[i].depth, b[i].depth));
    CHECK(sameBits(a[i].getDistance(), b[i].getDistance()));
    for (int d = 0; d < 3; ++d)
      CHECK(sameBits(a[i].normal[d], b[i].normal[d]));
  }
}

/* Same as checkSameDistanceAndNormal, but tolerates the roundoff-level normal
 * noise the Newton solver leaves on a near-flat face (thin triangles). */
static void checkSameDistanceAndNormalNear(const Contacts& a, const Contacts& b,
                                          iREAL tol, const char* what)
{
  if (a.size() != b.size())
  {
    std::printf("FAIL %s: count %zu != %zu\n", what, a.size(), b.size());
    ++failures;
    return;
  }
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    CHECK(a[i].master == b[i].master);
    CHECK(a[i].slave == b[i].slave);
    CHECK(sameBits(a[i].depth, b[i].depth));
    CHECK(sameBits(a[i].getDistance(), b[i].getDistance()));
    for (int d = 0; d < 3; ++d)
      CHECK_NEAR(a[i].normal[d], b[i].normal[d], tol);
  }
}

/* -------------------------------------------------------------------------- */

static void testUnequalTriangleCounts()
{
  Soup ground;
  addTri(ground, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  Soup spike;
  addTri(spike, 0.5, 0.5, 0.001, 0.5, 0.5, 1.0, 0.9, 0.9, 1.0);

  /* A = 1 triangle, B = 4: the old loop walked A with B's count (OOB read). */
  Soup fourGround;
  for (int i = 0; i < 4; ++i)
    addTri(fourGround, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  const iREAL eps = 0.0011;
  Contacts bf1 = runBF(spike, fourGround, eps, eps);
  Contacts hy1 = runHybrid(spike, fourGround, eps, eps);
  Contacts hb1 = runHybridBatch(spike, fourGround, eps, eps);
  CHECK(bf1.size() == 4u);
  checkSameFull(bf1, hy1, "unequal A=1 B=4 per-triangle");
  checkSameFull(bf1, hb1, "unequal A=1 B=4 per-batch");

  /* A = 4 triangles, B = 1: the old loop stopped at B's count and missed A. */
  Soup fourSpike;
  for (int i = 0; i < 4; ++i)
    addTri(fourSpike, 0.5, 0.5, 0.001, 0.5, 0.5, 1.0, 0.9, 0.9, 1.0);

  Contacts bf2 = runBF(fourSpike, ground, eps, eps);
  Contacts hy2 = runHybrid(fourSpike, ground, eps, eps);
  Contacts hb2 = runHybridBatch(fourSpike, ground, eps, eps);
  CHECK(bf2.size() == 4u);
  checkSameFull(bf2, hy2, "unequal A=4 B=1 per-triangle");
  checkSameFull(bf2, hb2, "unequal A=4 B=1 per-batch");
}

static void testVertexFace()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  /* Closest point of A is its lower vertex, projecting into B's face. */
  Soup A;
  addTri(A, 0.5, 0.5, 0.05, 0.5, 0.5, 0.5, 0.8, 0.8, 0.5);

  const iREAL eps = 0.03;
  Contacts bfC = runBF(A, B, eps, eps);
  Contacts hyC = runHybrid(A, B, eps, eps);
  CHECK(bfC.size() == 1u);
  if (bfC.size() == 1u)
  {
    CHECK_NEAR(bfC[0].getDistance(), 0.05, 1e-12);
    CHECK(bfC[0].depth == 0.0);                 /* no epsilon preload */
    checkUnitNormal(bfC[0]);
    CHECK_NEAR(bfC[0].normal[2], 1.0, 1e-12);   /* B -> A */
  }
  checkSameFull(bfC, hyC, "vertex-face");
}

static void testEdgeEdge()
{
  /* Two wedges whose only closest feature pair is the crossing at (1, 0): the
   * faces tilt away from each other so the minimiser is unique and lies on
   * both edges. */
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 1, 2, -2);

  Soup A;
  addTri(A, 1, -1, 0.05, 1, 1, 0.05, 1, 0, 1.5);

  const iREAL eps = 0.03;
  Contacts bfC = runBF(A, B, eps, eps);
  cleanHybridStatistics();
  Contacts hyC = runHybrid(A, B, eps, eps);
  CHECK(bfC.size() == 1u);
  if (bfC.size() == 1u)
  {
    CHECK_NEAR(bfC[0].getDistance(), 0.05, 1e-12);
    CHECK(bfC[0].depth == 0.0);
    checkUnitNormal(bfC[0]);
    CHECK_NEAR(bfC[0].P[0], 1.0, 1e-12);
    CHECK_NEAR(bfC[0].P[1], 0.0, 1e-12);
    CHECK_NEAR(bfC[0].Q[0], 1.0, 1e-12);
    CHECK_NEAR(bfC[0].Q[1], 0.0, 1e-12);
  }
  checkSameFull(bfC, hyC, "edge-edge");
  CHECK(getPenaltyFails() >= 1);
}

static void testParallelAndCoplanar()
{
  /* Parallel overlapping faces, separated by 0.05. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0.05, 2, 0, 0.05, 0, 2, 0.05);
    addTri(B, 0, 0, 0.0,  2, 0, 0.0,  0, 2, 0.0);

    const iREAL eps = 0.03;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts hyC = runHybrid(A, B, eps, eps);
    Contacts hbC = runHybridBatch(A, B, eps, eps);
    Contacts penC = runPenalty(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(hyC.size() == 1u);
    if (bfC.size() == 1u)
    {
      CHECK_NEAR(bfC[0].getDistance(), 0.05, 1e-12);
      CHECK(bfC[0].depth == 0.0);
      checkUnitNormal(bfC[0]);
      CHECK_NEAR(bfC[0].normal[2], 1.0, 1e-12);
    }
    checkSameDistanceAndNormal(bfC, hyC, "parallel faces");
    checkSameDistanceAndNormal(bfC, hbC, "parallel faces per-batch");
    /* Parallel separated faces are NOT within the coplanar tolerance: Newton
     * converges and plain penalty (no fallback) still matches bf exactly. */
    checkSameDistanceAndNormal(bfC, penC, "parallel faces penalty");
  }

  /* Coplanar identical triangles: distance zero, winding normal is valid. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

    const iREAL eps = 0.01;
    cleanHybridStatistics();
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts hyC = runHybrid(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(hyC.size() == 1u);
    if (bfC.size() == 1u)
    {
      CHECK_NEAR(bfC[0].getDistance(), 0.0, 1e-12);
      CHECK(bfC[0].depth == 0.0);
      checkUnitNormal(bfC[0]);
    }
    checkSameFull(bfC, hyC, "coplanar overlap");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);
  }
}

static void testCoplanarFastPath()
{
  /* Coplanar but disjoint: the same plane still forces the bf fallback. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 2.02, 0, 0, 4.02, 0, 0, 2.02, 2, 0);
    const iREAL eps = 0.03;

    cleanHybridStatistics();
    cleanPenaltyStatistics();
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts hyC = runHybrid(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    if (bfC.size() == 1u)
    {
      CHECK_NEAR(bfC[0].getDistance(), 0.02, 1e-12);
      CHECK(bfC[0].depth == 0.0);
      checkUnitNormal(bfC[0]);
      CHECK_NEAR(bfC[0].normal[0], -1.0, 1e-12);
    }
    checkSameFull(bfC, hyC, "coplanar separated hybrid");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    cleanHybridStatistics();
    Contacts hbC = runHybridBatch(A, B, eps, eps);
    checkSameFull(bfC, hbC, "coplanar separated per-batch");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    Contacts penC = runPenalty(A, B, eps, eps);
    /* Plain penalty has no fallback: coplanar separated pairs fail and emit
     * no contact. */
    CHECK(penC.empty());

    cleanPenaltyStatistics();
    /* penaltyStat shares plain penalty's no-fallback contract. */
    Contacts statC = penaltyStat(A.x.data(), A.y.data(), A.z.data(), A.triangles(),
                                 eps, true, 1, B.x.data(), B.y.data(), B.z.data(),
                                 B.triangles(), eps, true, 2);
    CHECK(statC.empty());
    std::vector<int> iterations = getPenaltyIterationStatistics();
    CHECK(iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1));
    if (iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1))
      CHECK(iterations[MaxNumberOfNewtonIterations] == 1);
  }

  /* Opposite winding on the same plane: |nA x nB| is unchanged. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 0, 0, 0, 0, 2, 0, 2, 0, 0);
    const iREAL eps = 0.01;

    cleanHybridStatistics();
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts hyC = runHybrid(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    if (bfC.size() == 1u)
    {
      CHECK_NEAR(bfC[0].getDistance(), 0.0, 1e-12);
      CHECK(bfC[0].depth == 0.0);
      checkUnitNormal(bfC[0]);
      CHECK_NEAR(bfC[0].normal[2], 1.0, 1e-12);   /* A winding, B -> A */
    }
    checkSameFull(bfC, hyC, "opposite-winding coplanar hybrid");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    cleanHybridStatistics();
    Contacts hbC = runHybridBatch(A, B, eps, eps);
    checkSameFull(bfC, hbC, "opposite-winding coplanar per-batch");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    Contacts penC = runPenalty(A, B, eps, eps);
    /* Plain penalty has no fallback: coplanar pairs emit no contact. */
    CHECK(penC.empty());
  }

  /* Coplanar detection is scale-relative across spanning decades. */
  const iREAL scales[3] = {1.0, 1.0e-3, 1.0e-8};
  for (int si = 0; si < 3; ++si)
  {
    const iREAL s = scales[si];
    const iREAL eps = 0.03 * s;
    char label[96];

    Soup A, B;
    addTri(A, 0, 0, 0, 2*s, 0, 0, 0, 2*s, 0);
    addTri(B, 2.02*s, 0, 0, 4.02*s, 0, 0, 2.02*s, 2*s, 0);
    std::snprintf(label, sizeof label, "coplanar separated scale s=%g", s);

    cleanHybridStatistics();
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts hyC = runHybrid(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    if (bfC.size() == 1u)
    {
      CHECK_NEAR(bfC[0].getDistance(), 0.02*s, 1e-12*s);
      CHECK(bfC[0].depth == 0.0);
      checkUnitNormal(bfC[0]);
      CHECK_NEAR(bfC[0].normal[0], -1.0, 1e-9);
    }
    checkSameFull(bfC, hyC, label);
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    Contacts penC = runPenalty(A, B, eps, eps);
    /* Plain penalty has no fallback: coplanar pairs emit no contact. */
    CHECK(penC.empty());
  }

  /* Far coplanar pair: the AABB separation is beyond the 2*eps margin. Since
   * the gate is hoisted before the penalty attempt, the pair is never
   * attempted at all (and never falls back to bf) — same result as bf (no
   * contact within margin), and no penalty fail is counted for it. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 3.0, 3.0, 0, 5.0, 3.0, 0, 3.0, 5.0, 0);
    const iREAL eps = 0.03;               /* margin 0.06 << AABB gap 1.0 */
    cleanHybridStatistics();
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts hyC = runHybrid(A, B, eps, eps);
    CHECK(bfC.empty());
    CHECK(hyC.empty());
    CHECK(getPenaltyFails() == 0);        /* gate hoisted: never attempted */

    /* hybrid2d behaves the same on far pairs. */
    cleanHybridStatistics();
    Contacts h2d = runHybrid2d(A, B, eps, eps);
    CHECK(h2d.empty());
    CHECK(getPenaltyFails() == 0);
  }

  /* hybrid2d: coplanar separated pair is solved by the 2D projection solver
   * instead of bf — same distance within tolerance, not bit-identical. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 2.02, 0, 0, 4.02, 0, 0, 2.02, 2, 0);
    const iREAL eps = 0.03;
    cleanHybridStatistics();
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts h2d = runHybrid2d(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    if (bfC.size() == 1u && h2d.size() == 1u)
    {
      CHECK_NEAR(bfC[0].getDistance(), h2d[0].getDistance(), 1e-12);
      CHECK_NEAR(bfC[0].getDistance(), 0.02, 1e-12);
      checkUnitNormal(h2d[0]);
    }
    else
    {
      std::printf("FAIL hybrid2d coplanar separated: bf %zu, hybrid2d %zu\n",
                  bfC.size(), h2d.size());
      ++failures;
    }
    /* A non-coplanar pair must still match bf bit-for-bit. */
    Soup C;
    addTri(C, 0.5, 0.5, 0.05, 0.5, 0.5, 0.5, 0.8, 0.8, 0.5);
    Contacts bfC2 = runBF(C, B, eps, eps);
    Contacts h2d2 = runHybrid2d(C, B, eps, eps);
    checkSameFull(bfC2, h2d2, "hybrid2d non-coplanar bit-identical");
  }
}

static void testTouching()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  Soup A;  /* vertex exactly on B's plane */
  addTri(A, 0.5, 0.5, 0.0, 0.5, 0.5, 0.5, 0.9, 0.9, 0.5);

  const iREAL eps = 0.001;
  cleanHybridStatistics();
  Contacts bfC = runBF(A, B, eps, eps);
  Contacts hyC = runHybrid(A, B, eps, eps);
  CHECK(bfC.size() == 1u);
  if (bfC.size() == 1u)
  {
    CHECK_NEAR(bfC[0].getDistance(), 0.0, 1e-12);
    CHECK(bfC[0].depth == 0.0);
    checkUnitNormal(bfC[0]);
  }
  checkSameFull(bfC, hyC, "touching vertex-face");
  CHECK(getPenaltyFails() == 1);
  CHECK(getBatchFails() == 1);
}

static void testDegenerateAndFallbackStats()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  Soup collapsed;
  addTri(collapsed, 0, 0, 0.05, 0, 0, 0.05, 0, 0, 0.05);

  const iREAL eps = 0.03;
  cleanHybridStatistics();
  Contacts bfSep = runBF(collapsed, B, eps, eps);
  Contacts hySep = runHybrid(collapsed, B, eps, eps);
  CHECK(bfSep.size() == 1u);
  if (bfSep.size() == 1u)
  {
    CHECK_NEAR(bfSep[0].getDistance(), 0.05, 1e-12);
    CHECK(bfSep[0].depth == 0.0);
    checkUnitNormal(bfSep[0]);                 /* B winding fallback normal */
  }
  checkSameFull(bfSep, hySep, "degenerate collapsed separated");
  CHECK(getPenaltyFails() >= 1);
  CHECK(getBatchFails() >= 1);

  /* Degenerate triangle touching B at a vertex: d == 0, normal still valid. */
  Soup pointAtVertex;
  addTri(pointAtVertex, 0, 0, 0, 0, 0, 0, 0, 0, 0);

  cleanHybridStatistics();
  Contacts bfTouch = runBF(pointAtVertex, B, 0.001, 0.001);
  Contacts hyTouch = runHybrid(pointAtVertex, B, 0.001, 0.001);
  CHECK(bfTouch.size() == 1u);
  if (bfTouch.size() == 1u) checkUnitNormal(bfTouch[0]);
  checkSameFull(bfTouch, hyTouch, "degenerate touching");
  CHECK(getPenaltyFails() >= 1);
}

static void testRoundedCollinearFallback()
{
  Soup ground;
  addTri(ground, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  /* Distinct vertices collinear on y=3x with rounded decimal coordinates:
   * exact area is zero but the binary cross product residual is ~1.9e-34. */
  {
    Soup colA;
    addTri(colA, 0.1, 0.3, 0.05, 0.2, 0.6, 0.05, 0.4, 1.2, 0.05);
    const iREAL eps = 0.08;

    cleanHybridStatistics();
    Contacts bfC = runBF(colA, ground, eps, eps);
    Contacts hyC = runHybrid(colA, ground, eps, eps);
    CHECK(bfC.size() == 1u);
    checkSameFull(bfC, hyC, "rounded collinear A per-triangle");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    cleanHybridStatistics();
    Contacts hbC = runHybridBatch(colA, ground, eps, eps);
    checkSameFull(bfC, hbC, "rounded collinear A per-batch");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    /* Second penaltySolver overload (penaltyStat) reports Max iterations. */
    cleanPenaltyStatistics();
    (void)penaltyStat(colA.x.data(), colA.y.data(), colA.z.data(), colA.triangles(),
                      eps, true, 1, ground.x.data(), ground.y.data(), ground.z.data(),
                      ground.triangles(), eps, true, 2);
    std::vector<int> iterations = getPenaltyIterationStatistics();
    CHECK(iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1));
    if (iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1))
      CHECK(iterations[MaxNumberOfNewtonIterations] == 1);
  }

  {
    /* B is the rounded collinear triangle; A is non-degenerate above it. */
    Soup colB;
    addTri(colB, 0.1, 0.3, 0, 0.2, 0.6, 0, 0.4, 1.2, 0);
    Soup faceA;
    addTri(faceA, 0, 0, 0.05, 2, 0, 0.05, 0, 2, 0.05);
    const iREAL eps = 0.08;

    cleanHybridStatistics();
    Contacts bfC = runBF(faceA, colB, eps, eps);
    Contacts hyC = runHybrid(faceA, colB, eps, eps);
    CHECK(bfC.size() == 1u);
    checkSameFull(bfC, hyC, "rounded collinear B per-triangle");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    cleanHybridStatistics();
    Contacts hbC = runHybridBatch(faceA, colB, eps, eps);
    checkSameFull(bfC, hbC, "rounded collinear B per-batch");
    CHECK(getPenaltyFails() == 1);
    CHECK(getBatchFails() == 1);

    cleanPenaltyStatistics();
    (void)penaltyStat(faceA.x.data(), faceA.y.data(), faceA.z.data(), faceA.triangles(),
                      eps, true, 1, colB.x.data(), colB.y.data(), colB.z.data(),
                      colB.triangles(), eps, true, 2);
    std::vector<int> iterations = getPenaltyIterationStatistics();
    CHECK(iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1));
    if (iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1))
      CHECK(iterations[MaxNumberOfNewtonIterations] == 1);
  }
}

static void testScaleSweepPenaltyPath()
{
  const iREAL scales[3] = {1.0, 1.0e-3, 1.0e-8};
  for (int si = 0; si < 3; ++si)
  {
    const iREAL s = scales[si];
    const iREAL eps = 0.03 * s;
    char label[96];

    /* Valid right triangle pair a fixed fraction of the scale apart. */
    {
      Soup A, B;
      addTri(A, 0, 0, 0.05*s, 2*s, 0, 0.05*s, 0, 2*s, 0.05*s);
      addTri(B, 0, 0, 0,      2*s, 0, 0,       0, 2*s, 0);
      std::snprintf(label, sizeof label, "scale sweep right s=%g", s);

      cleanHybridStatistics();
      Contacts bfC = runBF(A, B, eps, eps);
      Contacts hyC = runHybrid(A, B, eps, eps);
      CHECK(bfC.size() == 1u);
      checkSameDistanceAndNormalNear(bfC, hyC, 1e-12, label);
      CHECK(getPenaltyFails() == 0);
      CHECK(getBatchFails() == 0);

      cleanPenaltyStatistics();
      (void)penaltyStat(A.x.data(), A.y.data(), A.z.data(), A.triangles(),
                        eps, true, 1, B.x.data(), B.y.data(), B.z.data(),
                        B.triangles(), eps, true, 2);
      std::vector<int> iterations = getPenaltyIterationStatistics();
      CHECK(iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1));
      if (iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1))
        CHECK(iterations[MaxNumberOfNewtonIterations] == 0);
    }

    /* Valid thin triangle, height/base = 1e-10: far above the sin <= 1e-12
     * degeneracy cutoff, so it must stay on the penalty path. */
    {
      Soup A, B;
      const iREAL h = 2.0e-10 * s;
      addTri(A, 0, 0, 0.05*s, 2*s, 0, 0.05*s, 0, h, 0.05*s);
      addTri(B, 0, 0, 0,      2*s, 0, 0,       0, 2*s, 0);
      std::snprintf(label, sizeof label, "scale sweep thin s=%g", s);

      cleanHybridStatistics();
      Contacts bfC = runBF(A, B, eps, eps);
      Contacts hyC = runHybrid(A, B, eps, eps);
      CHECK(bfC.size() == 1u);
      checkSameDistanceAndNormalNear(bfC, hyC, 1e-12, label);
      CHECK(getPenaltyFails() == 0);
      CHECK(getBatchFails() == 0);

      cleanPenaltyStatistics();
      (void)penaltyStat(A.x.data(), A.y.data(), A.z.data(), A.triangles(),
                        eps, true, 1, B.x.data(), B.y.data(), B.z.data(),
                        B.triangles(), eps, true, 2);
      std::vector<int> iterations = getPenaltyIterationStatistics();
      CHECK(iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1));
      if (iterations.size() == static_cast<std::size_t>(MaxNumberOfNewtonIterations + 1))
        CHECK(iterations[MaxNumberOfNewtonIterations] == 0);
    }
  }
}

static void testPenaltyNormalAtZeroAndForcePush()
{
  /* Identical coplanar pair: closest distance exactly zero. Plain penalty
   * has no fallback and emits nothing here; the exact zero-depth contact
   * (hardened normal, force push) is hybrid's fallback contract. */
  Soup A, B;
  addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  Contacts pen = runHybrid(A, B, 0.01, 0.01);
  CHECK(pen.size() == 1u);
  if (pen.size() == 1u)
  {
    CHECK(pen[0].depth == 0.0);
    checkUnitNormal(pen[0]);                   /* hardenNormal at d == 0 */

    /* Zero depth does not mean zero force on approach: the dashpot term still
     * pushes along the normal, which is why the normal must stay valid. */
    iREAL normal[3] = {pen[0].normal[0], pen[0].normal[1], pen[0].normal[2]};
    iREAL vij[3] = {0.0, 0.0, 1.0};            /* approaching along +normal */
    iREAL f[3] = {0.0, 0.0, 0.0};
    iREAL forc = 0.0;
    delta::contact::forces::springSphere(normal, pen[0].depth, vij, 1.0, 1.0, f, forc);
    CHECK(forc > 0.0);
    CHECK(f[0]*normal[0] + f[1]*normal[1] + f[2]*normal[2] > 0.0);
  }
}

int main()
{
  testUnequalTriangleCounts();
  testVertexFace();
  testEdgeEdge();
  testParallelAndCoplanar();
  testCoplanarFastPath();
  testTouching();
  testDegenerateAndFallbackStats();
  testRoundedCollinearFallback();
  testScaleSweepPenaltyPath();
  testPenaltyNormalAtZeroAndForcePush();

  if (failures == 0)
  {
    std::printf("narrowphase_test: all checks passed\n");
    return 0;
  }
  std::printf("narrowphase_test: %d failure(s)\n", failures);
  return 1;
}
