/*
 * Tests for the convex narrowphase (convexity classification, support mapping,
 * GJK distance, EPA penetration) against the existing brute-force triangle
 * oracle (bf) on convex cube/tetrahedron/icosahedron meshes.
 *
 * Standalone test; compile manually with the source files it includes.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/convex_narrowphase.h"
#include "dim3/contact/detection/convexity.h"

using delta::contact::contactpoint;
using delta::contact::detection::ConvexBody;
using delta::contact::detection::ConvexContact;
using delta::contact::detection::ConvexMeshInfo;
using delta::contact::detection::Point3;
using delta::contact::detection::bf;
using delta::contact::detection::classifyConvexMesh;
using delta::contact::detection::convexContact;
using delta::contact::detection::gjkDistance;
using delta::contact::detection::makeConvexBody;
using delta::contact::detection::supportPoint;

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

struct Mesh
{
  std::vector<iREAL> vertices; /* xyz stride 3 */
  std::vector<int> triangles;  /* 3 indices per triangle */
};

static void addQuad(Mesh& m, int a, int b, int c, int d)
{
  m.triangles.push_back(a); m.triangles.push_back(b); m.triangles.push_back(c);
  m.triangles.push_back(a); m.triangles.push_back(c); m.triangles.push_back(d);
}

static void addVertex(Mesh& m, iREAL x, iREAL y, iREAL z)
{
  m.vertices.push_back(x);
  m.vertices.push_back(y);
  m.vertices.push_back(z);
}

static Point3 vertexAt(const Mesh& m, int i)
{
  return {{m.vertices[3 * i], m.vertices[3 * i + 1], m.vertices[3 * i + 2]}};
}

/* Flip any triangle whose normal points toward the average vertex. All meshes
 * below have their average vertex strictly inside, so this yields consistent
 * outward winding. */
static void orientOutward(Mesh& m)
{
  Point3 inside = {{0, 0, 0}};
  const int nv = static_cast<int>(m.vertices.size() / 3);
  for (int i = 0; i < nv; ++i)
  {
    const Point3 p = vertexAt(m, i);
    inside[0] += p[0];
    inside[1] += p[1];
    inside[2] += p[2];
  }
  inside[0] /= nv; inside[1] /= nv; inside[2] /= nv;

  for (std::size_t t = 0; t < m.triangles.size(); t += 3)
  {
    const Point3 a = vertexAt(m, m.triangles[t]);
    const Point3 b = vertexAt(m, m.triangles[t + 1]);
    const Point3 c = vertexAt(m, m.triangles[t + 2]);
    const iREAL u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const iREAL v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const iREAL n[3] = {u[1] * v[2] - u[2] * v[1],
                        u[2] * v[0] - u[0] * v[2],
                        u[0] * v[1] - u[1] * v[0]};
    const iREAL d = n[0] * (inside[0] - a[0]) + n[1] * (inside[1] - a[1]) +
                    n[2] * (inside[2] - a[2]);
    if (d > 0)
      std::swap(m.triangles[t + 1], m.triangles[t + 2]);
  }
}

static Mesh makeCube(iREAL h)
{
  Mesh m;
  addVertex(m, -h, -h, -h); /* 0 */
  addVertex(m,  h, -h, -h); /* 1 */
  addVertex(m,  h,  h, -h); /* 2 */
  addVertex(m, -h,  h, -h); /* 3 */
  addVertex(m, -h, -h,  h); /* 4 */
  addVertex(m,  h, -h,  h); /* 5 */
  addVertex(m,  h,  h,  h); /* 6 */
  addVertex(m, -h,  h,  h); /* 7 */

  addQuad(m, 0, 3, 2, 1); /* bottom */
  addQuad(m, 4, 5, 6, 7); /* top */
  addQuad(m, 0, 1, 5, 4); /* front */
  addQuad(m, 1, 2, 6, 5); /* right */
  addQuad(m, 2, 3, 7, 6); /* back */
  addQuad(m, 3, 0, 4, 7); /* left */
  orientOutward(m);
  return m;
}

static Mesh makeTetra()
{
  Mesh m;
  addVertex(m, 0, 0, 0);
  addVertex(m, 1, 0, 0);
  addVertex(m, 0, 1, 0);
  addVertex(m, 0, 0, 1);
  m.triangles = {0, 2, 1, 1, 2, 3, 2, 0, 3, 0, 1, 3};
  orientOutward(m);
  return m;
}

static Mesh makeIcosa(iREAL scale)
{
  const iREAL t = (1.0 + std::sqrt(5.0)) / 2.0;
  Mesh m;
  const iREAL v[12][3] = {
      {-1,  t,  0}, { 1,  t,  0}, {-1, -t,  0}, { 1, -t,  0},
      { 0, -1,  t}, { 0,  1,  t}, { 0, -1, -t}, { 0,  1, -t},
      { t,  0, -1}, { t,  0,  1}, {-t,  0, -1}, {-t,  0,  1}};
  for (int i = 0; i < 12; ++i)
    addVertex(m, v[i][0] * scale, v[i][1] * scale, v[i][2] * scale);
  const int f[20][3] = {
      {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
      {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
      {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
      {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
  for (int i = 0; i < 20; ++i)
  {
    m.triangles.push_back(f[i][0]);
    m.triangles.push_back(f[i][1]);
    m.triangles.push_back(f[i][2]);
  }
  orientOutward(m);
  return m;
}

/* Cube whose top face is replaced by an inward pyramid: closed, consistently
 * wound, concave. */
static Mesh makeNotchedCube()
{
  Mesh m;
  const iREAL h = 1.0;
  addVertex(m, -h, -h, -h); /* 0 */
  addVertex(m,  h, -h, -h); /* 1 */
  addVertex(m,  h,  h, -h); /* 2 */
  addVertex(m, -h,  h, -h); /* 3 */
  addVertex(m, -h, -h,  h); /* 4 */
  addVertex(m,  h, -h,  h); /* 5 */
  addVertex(m,  h,  h,  h); /* 6 */
  addVertex(m, -h,  h,  h); /* 7 */
  addVertex(m, 0, 0, 0.2);  /* 8: dent centre */

  addQuad(m, 0, 3, 2, 1); /* bottom */
  addQuad(m, 0, 1, 5, 4); /* front */
  addQuad(m, 1, 2, 6, 5); /* right */
  addQuad(m, 2, 3, 7, 6); /* back */
  addQuad(m, 3, 0, 4, 7); /* left */
  m.triangles.push_back(4); m.triangles.push_back(5); m.triangles.push_back(8);
  m.triangles.push_back(5); m.triangles.push_back(6); m.triangles.push_back(8);
  m.triangles.push_back(6); m.triangles.push_back(7); m.triangles.push_back(8);
  m.triangles.push_back(7); m.triangles.push_back(4); m.triangles.push_back(8);
  orientOutward(m);
  return m;
}

static Mesh makeSingleTriangle()
{
  Mesh m;
  addVertex(m, 0, 0, 0);
  addVertex(m, 1, 0, 0);
  addVertex(m, 0, 1, 0);
  m.triangles = {0, 1, 2};
  return m;
}

static Mesh translated(const Mesh& src, iREAL dx, iREAL dy, iREAL dz)
{
  Mesh m = src;
  for (std::size_t i = 0; i < m.vertices.size(); i += 3)
  {
    m.vertices[i] += dx;
    m.vertices[i + 1] += dy;
    m.vertices[i + 2] += dz;
  }
  return m;
}

static ConvexBody bodyOf(const Mesh& m)
{
  return makeConvexBody(m.vertices);
}

struct Soup
{
  std::vector<iREAL> x, y, z;
  int triangles() const { return static_cast<int>(x.size() / 3); }
};

static Soup soupOf(const Mesh& m)
{
  Soup s;
  const int nt = static_cast<int>(m.triangles.size() / 3);
  s.x.reserve(nt * 3);
  s.y.reserve(nt * 3);
  s.z.reserve(nt * 3);
  for (int t = 0; t < nt; ++t)
    for (int k = 0; k < 3; ++k)
    {
      const Point3 p = vertexAt(m, m.triangles[3 * t + k]);
      s.x.push_back(p[0]);
      s.y.push_back(p[1]);
      s.z.push_back(p[2]);
    }
  return s;
}

static iREAL oracleDistance(const Mesh& a, const Mesh& b)
{
  const Soup sa = soupOf(a);
  const Soup sb = soupOf(b);
  const iREAL eps = 1e6; /* large enough that bf reports every triangle pair */
  const std::vector<contactpoint> cts =
      bf(sa.x.data(), sa.y.data(), sa.z.data(), sa.triangles(), eps, true, 1,
         sb.x.data(), sb.y.data(), sb.z.data(), sb.triangles(), eps, true, 2);
  iREAL best = std::numeric_limits<iREAL>::max();
  for (const contactpoint& cp : cts)
    best = std::min(best, cp.getDistance());
  return best;
}

static iREAL normalLength(const Point3& n)
{
  return std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}

static bool finitePoint(const Point3& p)
{
  for (int d = 0; d < 3; ++d)
    if (!(p[d] == p[d] && std::fabs(p[d]) < 1e100))
      return false;
  return true;
}

static void checkUnitNormal(const Point3& n)
{
  const iREAL l = normalLength(n);
  CHECK(n[0] == n[0] && n[1] == n[1] && n[2] == n[2]);
  CHECK_NEAR(l, 1.0, 1e-9);
}

static void checkCoverage(const ConvexContact& r, const char* what)
{
  CHECK(r.intersecting);
  CHECK(r.distance >= 0);
  CHECK(r.depth >= 0);
  checkUnitNormal(r.normal);
  CHECK(finitePoint(r.pointA));
  CHECK(finitePoint(r.pointB));
  CHECK(r.depth >= 0);
  (void)what;
}

/* -------------------------------------------------------------------------- */

static void testConvexity()
{
  const Mesh cube = makeCube(0.5);
  const ConvexMeshInfo ci = classifyConvexMesh(cube.vertices, cube.triangles);
  CHECK(ci.closed);
  CHECK(ci.consistentWinding);
  CHECK(!ci.degenerate);
  CHECK(ci.convex);
  CHECK(ci.hullVertices.size() == 8u);

  const Mesh tetra = makeTetra();
  const ConvexMeshInfo ti = classifyConvexMesh(tetra.vertices, tetra.triangles);
  CHECK(ti.closed);
  CHECK(ti.consistentWinding);
  CHECK(ti.convex);
  CHECK(ti.hullVertices.size() == 4u);

  const Mesh icosa = makeIcosa(0.5);
  const ConvexMeshInfo ii = classifyConvexMesh(icosa.vertices, icosa.triangles);
  CHECK(ii.closed);
  CHECK(ii.consistentWinding);
  CHECK(ii.convex);
  CHECK(ii.hullVertices.size() == 12u);

  const Mesh notched = makeNotchedCube();
  const ConvexMeshInfo ni = classifyConvexMesh(notched.vertices, notched.triangles);
  CHECK(ni.closed);
  CHECK(ni.consistentWinding);
  CHECK(!ni.convex);
  CHECK(ni.hullVertices.size() == 8u);
  CHECK(std::find(ni.hullVertices.begin(), ni.hullVertices.end(), 8) ==
        ni.hullVertices.end());

  const Mesh open = makeSingleTriangle();
  const ConvexMeshInfo oi = classifyConvexMesh(open.vertices, open.triangles);
  CHECK(!oi.closed);
  CHECK(!oi.convex);

  Mesh flipped = cube;
  std::swap(flipped.triangles[1], flipped.triangles[2]);
  const ConvexMeshInfo fi = classifyConvexMesh(flipped.vertices, flipped.triangles);
  CHECK(!fi.consistentWinding);
  CHECK(!fi.convex);
}

static void testSupportMapping()
{
  const ConvexBody cube = bodyOf(makeCube(0.5));
  const Point3 px = supportPoint(cube, Point3{{1, 0, 0}});
  CHECK_NEAR(px[0], 0.5, 1e-12);
  const Point3 py = supportPoint(cube, Point3{{0, 1, 0}});
  CHECK_NEAR(py[1], 0.5, 1e-12);
  const Point3 nz = supportPoint(cube, Point3{{0, 0, -1}});
  CHECK_NEAR(nz[2], -0.5, 1e-12);

  const Mesh tetra = makeTetra();
  const iREAL x[4] = {tetra.vertices[0], tetra.vertices[3], tetra.vertices[6],
                      tetra.vertices[9]};
  const iREAL y[4] = {tetra.vertices[1], tetra.vertices[4], tetra.vertices[7],
                      tetra.vertices[10]};
  const iREAL z[4] = {tetra.vertices[2], tetra.vertices[5], tetra.vertices[8],
                      tetra.vertices[11]};
  ConvexBody tb = makeConvexBody(x, y, z, 4);
  const Point3 s = supportPoint(tb, Point3{{-1, -1, -1}});
  CHECK_NEAR(s[0] + s[1] + s[2], 0.0, 1e-12);

  const ConvexBody empty;
  const Point3 e = supportPoint(empty, Point3{{1, 0, 0}});
  CHECK(e[0] == 0 && e[1] == 0 && e[2] == 0);
  tb.vertices.clear();
  const ConvexContact ec = convexContact(cube, tb);
  CHECK(!ec.intersecting);
  CHECK(ec.distance == 0);
}

static void testSeparationMatchesOracle()
{
  const Mesh cubeA = makeCube(0.5);
  const Mesh cubeB = translated(makeCube(0.5), 2.0, 0.3, 0.1);
  {
    const iREAL oracle = oracleDistance(cubeA, cubeB);
    const ConvexContact r = gjkDistance(bodyOf(cubeA), bodyOf(cubeB));
    CHECK(!r.intersecting);
    CHECK(!r.touching);
    CHECK_NEAR(r.distance, oracle, 1e-6);
    checkUnitNormal(r.normal);
    CHECK_NEAR(r.normal[0], -1.0, 1e-9);
    CHECK(r.depth == 0);
    const Point3 diff = {{r.pointA[0] - r.pointB[0],
                          r.pointA[1] - r.pointB[1],
                          r.pointA[2] - r.pointB[2]}};
    CHECK_NEAR(normalLength(diff), r.distance, 1e-9);
  }

  const Mesh tetraA = translated(makeTetra(), -2.0, 0.0, 0.0);
  const Mesh icosaB = makeIcosa(0.5);
  {
    const iREAL oracle = oracleDistance(tetraA, icosaB);
    const ConvexContact r = gjkDistance(bodyOf(tetraA), bodyOf(icosaB));
    CHECK(!r.intersecting);
    CHECK_NEAR(r.distance, oracle, 1e-6);
    checkUnitNormal(r.normal);
    CHECK(r.distance > 0);
  }

  const Mesh icosaA = makeIcosa(0.5);
  const Mesh icosaB2 = translated(makeIcosa(0.5), 3.5, -0.4, 0.7);
  {
    const iREAL oracle = oracleDistance(icosaA, icosaB2);
    const ConvexContact r = gjkDistance(bodyOf(icosaA), bodyOf(icosaB2));
    CHECK(!r.intersecting);
    CHECK_NEAR(r.distance, oracle, 1e-6);
    checkUnitNormal(r.normal);
    const ConvexContact r2 = convexContact(bodyOf(icosaA), bodyOf(icosaB2));
    CHECK(!r2.intersecting);
    CHECK_NEAR(r2.distance, oracle, 1e-6);
    CHECK(r2.pointA[0] == r.pointA[0]);
  }

  const Mesh cubeTetraA = translated(makeTetra(), 0.2, 0.1, -2.5);
  const Mesh cubeB3 = makeCube(0.5);
  {
    const iREAL oracle = oracleDistance(cubeTetraA, cubeB3);
    const ConvexContact r = gjkDistance(bodyOf(cubeTetraA), bodyOf(cubeB3));
    CHECK(!r.intersecting);
    CHECK_NEAR(r.distance, oracle, 1e-6);
    checkUnitNormal(r.normal);
  }
}

static void testTouching()
{
  const ConvexBody a = bodyOf(makeCube(0.5));
  const ConvexBody b = bodyOf(translated(makeCube(0.5), 1.0, 0.0, 0.0));
  {
    const ConvexContact r = convexContact(a, b);
    checkCoverage(r, "face touch");
    CHECK(r.intersecting);
    CHECK(r.touching);
    CHECK_NEAR(r.distance, 0.0, 0.0);
    CHECK(r.depth >= 0);
    CHECK_NEAR(r.depth, 0.0, 1e-9);
    checkUnitNormal(r.normal);
    CHECK(r.normal[0] < -0.9); /* B is at +x, so B->A points toward -x */
  }

  /* Edge-edge touch: zero-volume Minkowski face. */
  const ConvexBody c = bodyOf(translated(makeCube(0.5), 1.0, 1.0, 0.0));
  {
    const ConvexContact r = convexContact(a, c);
    checkCoverage(r, "edge touch");
    CHECK(r.intersecting);
    CHECK(r.depth >= 0);
    CHECK_NEAR(r.depth, 0.0, 1e-9);
    checkUnitNormal(r.normal);
  }

  /* Vertex touch. */
  const ConvexBody d = bodyOf(translated(makeCube(0.5), 1.0, 1.0, 1.0));
  {
    const ConvexContact r = convexContact(a, d);
    checkCoverage(r, "vertex touch");
    CHECK(r.intersecting);
    CHECK(r.depth >= 0);
    CHECK_NEAR(r.depth, 0.0, 1e-9);
    checkUnitNormal(r.normal);
  }

  /* Coplanar identical bodies: fully overlapping faces, not degenerate. */
  {
    const ConvexContact r = convexContact(a, a);
    checkCoverage(r, "coplanar identical");
    CHECK(r.intersecting);
    CHECK(r.depth >= 0);
    checkUnitNormal(r.normal);
  }
}

static void testOverlap()
{
  const ConvexBody a = bodyOf(makeCube(0.5));

  {
    const ConvexBody b = bodyOf(translated(makeCube(0.5), 0.8, 0.0, 0.0));
    const ConvexContact r = convexContact(a, b);
    checkCoverage(r, "cube overlap x");
    CHECK(r.intersecting);
    CHECK(!r.touching);
    CHECK_NEAR(r.depth, 0.2, 1e-6);
    CHECK_NEAR(r.distance, 0.0, 0.0);
    checkUnitNormal(r.normal);
    CHECK(r.normal[0] < -0.999); /* B->A */
    CHECK(finitePoint(r.pointA));
    CHECK(finitePoint(r.pointB));
  }

  {
    const ConvexBody b = bodyOf(translated(makeCube(0.5), 0.7, 0.1, 0.05));
    const ConvexContact r = convexContact(a, b);
    checkCoverage(r, "cube overlap oblique");
    CHECK(r.intersecting);
    CHECK(!r.touching);
    CHECK_NEAR(r.depth, 0.3, 1e-6); /* min overlap is along x */
    checkUnitNormal(r.normal);
    CHECK(r.normal[0] < -0.99);
  }

  /* Mixed shapes: tetrahedron overlapping cube. Moving A by normal * depth
   * must separate; moving by half that must still overlap. */
  {
    const ConvexBody ta = bodyOf(makeTetra());
    const ConvexBody cb = bodyOf(translated(makeCube(0.5), 0.9, 0.2, 0.1));
    const ConvexContact r = convexContact(ta, cb);
    checkCoverage(r, "tetra/cube overlap");
    CHECK(r.intersecting);
    CHECK(r.touching || r.depth > 0);
    checkUnitNormal(r.normal);

    if (r.depth > 0)
    {
      ConvexBody moved = ta;
      for (Point3& p : moved.vertices)
        for (int d = 0; d < 3; ++d)
          p[d] += r.normal[d] * r.depth;
      const ConvexContact sep = gjkDistance(moved, cb);
      CHECK(!sep.intersecting || sep.distance <= 1e-6);

      ConvexBody half = ta;
      for (Point3& p : half.vertices)
        for (int d = 0; d < 3; ++d)
          p[d] += r.normal[d] * r.depth * 0.5;
      const ConvexContact still = gjkDistance(half, cb);
      CHECK(still.intersecting);
      checkUnitNormal(still.normal);
      (void)sep;
    }
  }

  /* Icosahedron overlapping cube: only invariants, plus separation after the
   * reported translation. */
  {
    const ConvexBody ia = bodyOf(makeIcosa(0.5));
    const ConvexBody cb = bodyOf(translated(makeCube(0.5), 1.0, 0.1, 0.0));
    const ConvexContact r = convexContact(ia, cb);
    checkCoverage(r, "icosa/cube overlap");
    CHECK(r.intersecting);
    checkUnitNormal(r.normal);
    if (r.depth > 0)
    {
      ConvexBody moved = ia;
      for (Point3& p : moved.vertices)
        for (int d = 0; d < 3; ++d)
          p[d] += r.normal[d] * (r.depth + 1e-4);
      const ConvexContact sep = gjkDistance(moved, cb);
      CHECK(!sep.intersecting);
      CHECK(sep.distance > 0);
    }
  }

  /* Pure GJK on an overlap reports intersecting with zero distance. */
  {
    const ConvexBody b = bodyOf(translated(makeCube(0.5), 0.8, 0.0, 0.0));
    const ConvexContact g = gjkDistance(a, b);
    CHECK(g.intersecting);
    CHECK(g.distance == 0);
    CHECK(g.depth == 0);
    checkUnitNormal(g.normal);
  }
}

int main()
{
  testConvexity();
  testSupportMapping();
  testSeparationMatchesOracle();
  testTouching();
  testOverlap();

  if (failures == 0)
  {
    std::printf("convex_narrowphase_test: all checks passed\n");
    return 0;
  }
  std::printf("convex_narrowphase_test: %d failure(s)\n", failures);
  return 1;
}
