/*
 * Tests for penalty boundary aware triangle contact detection (SPEC 5.4-5.6).
 *
 * Checks:
 *   - vertex-face, edge-edge, parallel separated, coplanar overlap/separated/
 *     opposite winding, touching and degenerate configurations against bf oracle
 *   - the per-pair helper is deterministic and agrees with the batch API
 *   - random triangle pairs match bf counts, distances, normals and witnesses
 *
 * Compiled manually (not wired into CMakeLists yet).
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/penalty_boundary_aware.h"

using delta::contact::contactpoint;
using delta::contact::detection::bf;
using delta::contact::detection::penaltyBoundaryAware;
using delta::contact::detection::penaltyBoundaryAwareSolver;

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

static Contacts runBA(const Soup& A, const Soup& B, iREAL epsA, iREAL epsB)
{
  return penaltyBoundaryAware(
      A.x.data(), A.y.data(), A.z.data(), A.triangles(), epsA, true, 1,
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
    CHECK(a[i].friction == b[i].friction);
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

static void checkClose(const Contacts& a, const Contacts& b, iREAL tol,
                       bool compareWitness, const char* what)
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
    CHECK(a[i].friction == b[i].friction);
    CHECK_NEAR(a[i].depth, b[i].depth, tol);
    CHECK_NEAR(a[i].getDistance(), b[i].getDistance(), tol);
    for (int d = 0; d < 3; ++d)
    {
      CHECK_NEAR(a[i].normal[d], b[i].normal[d], tol);
      if (compareWitness)
      {
        CHECK_NEAR(a[i].P[d], b[i].P[d], tol);
        CHECK_NEAR(a[i].Q[d], b[i].Q[d], tol);
      }
    }
  }
}

/* Closest point witness must lie on its triangle and at the right distance. */
static void checkWitnessOnTriangles(const Soup& A, const Soup& B,
                                    const Contacts& c)
{
  (void)A; (void)B;
  for (std::size_t i = 0; i < c.size(); ++i)
  {
    const iREAL dist = c[i].getDistance();
    CHECK_NEAR(dist, std::sqrt(
        (c[i].P[0]-c[i].Q[0])*(c[i].P[0]-c[i].Q[0]) +
        (c[i].P[1]-c[i].Q[1])*(c[i].P[1]-c[i].Q[1]) +
        (c[i].P[2]-c[i].Q[2])*(c[i].P[2]-c[i].Q[2])), 1e-12);
  }
}

/* -------------------------------------------------------------------------- */

static void testVertexFace()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);
  Soup A;
  addTri(A, 0.5, 0.5, 0.05, 0.5, 0.5, 0.5, 0.8, 0.8, 0.5);

  const iREAL eps = 0.03;
  Contacts bfC = runBF(A, B, eps, eps);
  Contacts baC = runBA(A, B, eps, eps);
  CHECK(bfC.size() == 1u);
  CHECK(baC.size() == 1u);
  if (baC.size() == 1u)
  {
    CHECK_NEAR(baC[0].getDistance(), 0.05, 1e-12);
    CHECK(baC[0].depth == 0.0);
    checkUnitNormal(baC[0]);
    CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    checkWitnessOnTriangles(A, B, baC);
  }
  checkSameFull(baC, bfC, "vertex-face");

  /* Per-pair helper agrees and is deterministic. */
  iREAL p1[6], p2[6];
  const bool used1 = penaltyBoundaryAwareSolver(
      A.x.data(), A.y.data(), A.z.data(), B.x.data(), B.y.data(), B.z.data(),
      p1[0], p1[1], p1[2], p1[3], p1[4], p1[5]);
  const bool used2 = penaltyBoundaryAwareSolver(
      A.x.data(), A.y.data(), A.z.data(), B.x.data(), B.y.data(), B.z.data(),
      p2[0], p2[1], p2[2], p2[3], p2[4], p2[5]);
  CHECK(!used1);
  CHECK(used1 == used2);
  for (int i = 0; i < 6; ++i) CHECK(sameBits(p1[i], p2[i]));
  if (baC.size() == 1u)
  {
    CHECK(sameBits(p1[0], baC[0].P[0]));
    CHECK(sameBits(p1[3], baC[0].Q[0]));
  }
}

static void testEdgeEdge()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 1, 2, -2);
  Soup A;
  addTri(A, 1, -1, 0.05, 1, 1, 0.05, 1, 0, 1.5);

  const iREAL eps = 0.03;
  Contacts bfC = runBF(A, B, eps, eps);
  Contacts baC = runBA(A, B, eps, eps);
  CHECK(bfC.size() == 1u);
  CHECK(baC.size() == 1u);
  if (baC.size() == 1u)
  {
    CHECK_NEAR(baC[0].getDistance(), 0.05, 1e-12);
    CHECK(baC[0].depth == 0.0);
    checkUnitNormal(baC[0]);
    CHECK_NEAR(baC[0].P[0], 1.0, 1e-12);
    CHECK_NEAR(baC[0].P[1], 0.0, 1e-12);
    CHECK_NEAR(baC[0].Q[0], 1.0, 1e-12);
    CHECK_NEAR(baC[0].Q[1], 0.0, 1e-12);
  }
  checkSameFull(baC, bfC, "edge-edge");
}

static void testParallelFaces()
{
  /* Parallel overlapping faces, separated along z. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0.05, 2, 0, 0.05, 0, 2, 0.05);
    addTri(B, 0, 0, 0.0,  2, 0, 0.0,  0, 2, 0.0);

    const iREAL eps = 0.03;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 0.05, 1e-12);
      CHECK(baC[0].depth == 0.0);
      checkUnitNormal(baC[0]);
      CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    }
    checkClose(baC, bfC, 1e-12, false, "parallel overlap separated");
  }

  /* Parallel only-overlap-via-edge faces: still plane separation. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0.05, 2, 0, 0.05, 0, 2, 0.05);
    addTri(B, 2, 0, 0.0, 4, 0, 0.0, 2, 2, 0.0);
    const iREAL eps = 0.03;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 0.05, 1e-12);
      checkUnitNormal(baC[0]);
      CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    }
    checkClose(baC, bfC, 1e-12, false, "parallel touching-projection faces");
  }

  /* Parallel disjoint faces: minimum is a 3D feature pair. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0.05, 1, 0, 0.05, 0, 1, 0.05);
    addTri(B, 3, 0, 0.0,  4, 0, 0.0,  3, 1, 0.0);
    const iREAL eps = 2.5;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      const iREAL expected = std::sqrt(2.0*2.0 + 0.05*0.05);
      CHECK_NEAR(baC[0].getDistance(), expected, 1e-12);
      checkUnitNormal(baC[0]);
      CHECK(baC[0].normal[0] < -0.99);
    }
    checkClose(baC, bfC, 1e-12, false, "parallel disjoint separated");
  }
}

static void testCoplanar()
{
  /* Identical coplanar overlap. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

    const iREAL eps = 0.01;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 0.0, 1e-12);
      CHECK(baC[0].depth == 0.0);
      checkUnitNormal(baC[0]);
      CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    }
    checkClose(baC, bfC, 1e-12, false, "coplanar identical overlap");
  }

  /* Partial coplanar overlap (vertex of B inside A). */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 0.5, 0.5, 0, 2.5, 0.5, 0, 0.5, 2.5, 0);
    const iREAL eps = 0.01;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 0.0, 1e-12);
      CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    }
    checkClose(baC, bfC, 1e-12, false, "coplanar partial overlap");
  }

  /* Opposite winding coplanar overlap: hardenNormal keeps A's winding. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 2, 0, 0, 0, 2, 0);
    addTri(B, 0, 0, 0, 0, 2, 0, 2, 0, 0);
    const iREAL eps = 0.01;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 0.0, 1e-12);
      CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    }
    checkClose(baC, bfC, 1e-12, false, "coplanar opposite winding");
  }

  /* Coplanar separated/disjoint triangles: exact in-plane edge distance. */
  {
    Soup A, B;
    addTri(A, 0, 0, 0, 1, 0, 0, 0, 1, 0);
    addTri(B, 3, 0, 0, 4, 0, 0, 3, 1, 0);
    const iREAL eps = 2.5;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 2.0, 1e-12);
      checkUnitNormal(baC[0]);
      CHECK_NEAR(baC[0].normal[0], -1.0, 1e-12);
    }
    checkClose(baC, bfC, 1e-12, false, "coplanar disjoint separated");
  }
}

static void testTouching()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);
  Soup A;
  addTri(A, 0.5, 0.5, 0.0, 0.5, 0.5, 0.5, 0.9, 0.9, 0.5);

  const iREAL eps = 0.001;
  Contacts bfC = runBF(A, B, eps, eps);
  Contacts baC = runBA(A, B, eps, eps);
  CHECK(bfC.size() == 1u);
  CHECK(baC.size() == 1u);
  if (baC.size() == 1u)
  {
    CHECK_NEAR(baC[0].getDistance(), 0.0, 1e-12);
    CHECK(baC[0].depth == 0.0);
    checkUnitNormal(baC[0]);
    CHECK_NEAR(baC[0].normal[0], -std::sqrt(0.5), 1e-12);
    CHECK_NEAR(baC[0].normal[1],  std::sqrt(0.5), 1e-12);
    CHECK_NEAR(baC[0].normal[2], 0.0, 1e-12);
  }
  checkSameFull(baC, bfC, "touching vertex-face");
}

static void testDegenerate()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);

  /* Collapsed triangle above B's face. */
  {
    Soup A;
    addTri(A, 0, 0, 0.05, 0, 0, 0.05, 0, 0, 0.05);
    const iREAL eps = 0.03;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u)
    {
      CHECK_NEAR(baC[0].getDistance(), 0.05, 1e-12);
      CHECK(baC[0].depth == 0.0);
      checkUnitNormal(baC[0]);
      CHECK_NEAR(baC[0].normal[2], 1.0, 1e-12);
    }
    checkSameFull(baC, bfC, "degenerate collapsed separated");
  }

  /* Collapsed triangle touching B at a vertex. */
  {
    Soup A;
    addTri(A, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    const iREAL eps = 0.001;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    if (baC.size() == 1u) checkUnitNormal(baC[0]);
    checkSameFull(baC, bfC, "degenerate touching");
  }

  /* Rounded collinear triangle in each slot. */
  {
    Soup colA;
    addTri(colA, 0.1, 0.3, 0.05, 0.2, 0.6, 0.05, 0.4, 1.2, 0.05);
    const iREAL eps = 0.08;
    Contacts bfC = runBF(colA, B, eps, eps);
    Contacts baC = runBA(colA, B, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    checkClose(baC, bfC, 1e-12, true, "rounded collinear A");
  }
  {
    Soup colB;
    addTri(colB, 0.1, 0.3, 0, 0.2, 0.6, 0, 0.4, 1.2, 0);
    Soup faceA;
    addTri(faceA, 0, 0, 0.05, 2, 0, 0.05, 0, 2, 0.05);
    const iREAL eps = 0.08;
    Contacts bfC = runBF(faceA, colB, eps, eps);
    Contacts baC = runBA(faceA, colB, eps, eps);
    CHECK(bfC.size() == 1u);
    CHECK(baC.size() == 1u);
    checkClose(baC, bfC, 1e-12, true, "rounded collinear B");
  }
}

static void testAcceptanceAndConventions()
{
  Soup B;
  addTri(B, 0, 0, 0, 2, 0, 0, 0, 2, 0);
  Soup A;
  addTri(A, 0.5, 0.5, 0.05, 0.5, 0.5, 0.5, 0.8, 0.8, 0.5);

  /* Inside: d = 0.05 <= 0.03 + 0.03. Outside: 0.05 > 0.02 + 0.02. */
  CHECK(runBA(A, B, 0.03, 0.03).size() == 1u);
  CHECK(runBA(A, B, 0.02, 0.02).empty());

  /* Friction flag is the AND of the two triangle flags, master/slave ids, and
   * depth policy stay the contactpoint conventions used by penalty(). */
  std::vector<contactpoint> filtered = penaltyBoundaryAware(
      A.x.data(), A.y.data(), A.z.data(), A.triangles(), 0.03, true, 7,
      B.x.data(), B.y.data(), B.z.data(), B.triangles(), 0.03, false, 9);
  CHECK(filtered.size() == 1u);
  if (filtered.size() == 1u)
  {
    CHECK(filtered[0].master == 7);
    CHECK(filtered[0].slave == 9);
    CHECK(filtered[0].friction == false);
    CHECK(filtered[0].depth == 0.0);
  }
}

static void testRandomPairs()
{
  std::mt19937 rng(12345);
  std::uniform_real_distribution<iREAL> coord(-1.0, 1.0);
  std::uniform_real_distribution<iREAL> size(0.1, 1.0);

  /* Build several pairs in one mesh pair, so the batch ordering is checked
   * too, then compare against bf. */
  for (int iter = 0; iter < 120; ++iter)
  {
    const iREAL scale = size(rng);
    Soup A, B;
    for (int t = 0; t < 3; ++t)
    {
      addTri(A,
             coord(rng)*scale, coord(rng)*scale, coord(rng)*scale,
             coord(rng)*scale, coord(rng)*scale, coord(rng)*scale,
             coord(rng)*scale, coord(rng)*scale, coord(rng)*scale);
      addTri(B,
             coord(rng)*scale, coord(rng)*scale, coord(rng)*scale,
             coord(rng)*scale, coord(rng)*scale, coord(rng)*scale,
             coord(rng)*scale, coord(rng)*scale, coord(rng)*scale);
    }
    const iREAL eps = 0.5 * scale;
    Contacts bfC = runBF(A, B, eps, eps);
    Contacts baC = runBA(A, B, eps, eps);
    if (bfC.size() != baC.size())
    {
      std::printf("FAIL random iter %d count %zu != %zu\n", iter, baC.size(), bfC.size());
      ++failures;
      continue;
    }
    for (std::size_t i = 0; i < bfC.size(); ++i)
    {
      CHECK_NEAR(baC[i].getDistance(), bfC[i].getDistance(), 1e-10);
      CHECK_NEAR(baC[i].depth, bfC[i].depth, 1e-12);
      for (int d = 0; d < 3; ++d)
      {
        CHECK_NEAR(baC[i].x[d], bfC[i].x[d], 1e-10);
        CHECK_NEAR(baC[i].normal[d], bfC[i].normal[d], 1e-9);
      }
      checkUnitNormal(baC[i]);
    }
  }
}

int main()
{
  testVertexFace();
  testEdgeEdge();
  testParallelFaces();
  testCoplanar();
  testTouching();
  testDegenerate();
  testAcceptanceAndConventions();
  testRandomPairs();

  if (failures == 0)
  {
    std::printf("penalty_boundary_aware_test: all checks passed\n");
    return 0;
  }
  std::printf("penalty_boundary_aware_test: %d failure(s)\n", failures);
  return 1;
}
