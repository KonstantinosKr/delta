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
#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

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
using delta::contact::detection::makeConvexBodyFromTriangles;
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

static void addTri(Mesh& m, int a, int b, int c)
{
  m.triangles.push_back(a); m.triangles.push_back(b); m.triangles.push_back(c);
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

/* Cube with one top corner cut off by a slanted plane: closed, convex, 10
 * hull vertices. The resulting pentagonal top face is split into three
 * coplanar triangles fanning from vertex 4, so the coplanar patch is
 * asymmetric and its extra boundary vertices 7/8 are support-extreme (unlike
 * an interior face-centre vertex, which strict '>' support selection never
 * returns). */
static Mesh makeFaceSplitCube()
{
  Mesh m;
  addVertex(m, -0.5, -0.5, -0.5); /* 0 */
  addVertex(m,  0.5, -0.5, -0.5); /* 1 */
  addVertex(m,  0.5,  0.5, -0.5); /* 2 */
  addVertex(m, -0.5,  0.5, -0.5); /* 3 */
  addVertex(m, -0.5, -0.5,  0.5); /* 4 */
  addVertex(m,  0.5, -0.5,  0.5); /* 5 */
  addVertex(m, -0.5,  0.5,  0.5); /* 6 */
  addVertex(m,  0.5, 0.25,  0.5); /* 7 cut vertex on top edge */
  addVertex(m, 0.25,  0.5,  0.5); /* 8 cut vertex on top edge */
  addVertex(m,  0.5,  0.5, 0.25); /* 9 cut vertex on vertical edge */

  addQuad(m, 0, 3, 2, 1); /* bottom */
  addQuad(m, 0, 1, 5, 4); /* front */
  addQuad(m, 3, 0, 4, 6); /* left */
  /* right pentagon 1,2,9,7,5 */
  addTri(m, 1, 2, 9); addTri(m, 1, 9, 7); addTri(m, 1, 7, 5);
  /* back pentagon 2,3,6,8,9 */
  addTri(m, 2, 3, 6); addTri(m, 2, 6, 8); addTri(m, 2, 8, 9);
  /* top pentagon 4,5,7,8,6, fan from 4 */
  addTri(m, 4, 5, 7); addTri(m, 4, 7, 8); addTri(m, 4, 8, 6);
  /* cut face */
  addTri(m, 7, 9, 8);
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

static Mesh rotated(const Mesh& src, const Point3& axisIn, iREAL angle)
{
  Point3 axis = axisIn;
  const iREAL al = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] +
                             axis[2] * axis[2]);
  for (int d = 0; d < 3; ++d)
    axis[d] /= al;
  const iREAL c = std::cos(angle);
  const iREAL s = std::sin(angle);

  Mesh m = src;
  for (std::size_t i = 0; i < m.vertices.size(); i += 3)
  {
    const Point3 p = {{m.vertices[i], m.vertices[i + 1], m.vertices[i + 2]}};
    const iREAL axp[3] = {axis[1] * p[2] - axis[2] * p[1],
                          axis[2] * p[0] - axis[0] * p[2],
                          axis[0] * p[1] - axis[1] * p[0]};
    const iREAL adp = axis[0] * p[0] + axis[1] * p[1] + axis[2] * p[2];
    for (int d = 0; d < 3; ++d)
      m.vertices[i + d] = p[d] * c + axp[d] * s + axis[d] * adp * (1 - c);
  }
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

  const Mesh split = makeFaceSplitCube();
  const ConvexMeshInfo si = classifyConvexMesh(split.vertices, split.triangles);
  CHECK(si.closed);
  CHECK(si.consistentWinding);
  CHECK(!si.degenerate);
  CHECK(si.convex);
  CHECK(si.hullVertices.size() == 10u);
  CHECK(std::find(si.hullVertices.begin(), si.hullVertices.end(), 8) !=
        si.hullVertices.end());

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
    CHECK(!g.touching); /* GJK cannot establish zero penetration */
    checkUnitNormal(g.normal);
  }
}

static void testMakeConvexBodyTriangleConvention()
{
  const iREAL x[6] = {0, 1, 0, 0, 1, 0};
  const iREAL y[6] = {0, 0, 1, 0, 0, 1};
  const iREAL z[6] = {0, 0, 0, 1, 1, 1};

  const ConvexBody byTriangles = makeConvexBodyFromTriangles(x, y, z, 2);
  CHECK(byTriangles.vertices.size() == 6u);
  CHECK_NEAR(byTriangles.vertices[3][2], 1.0, 0.0);
  CHECK_NEAR(byTriangles.vertices[5][1], 1.0, 0.0);

  /* The pointer overload takes a vertex count: 6 vertices, not 2 triangles. */
  const ConvexBody byVertices = makeConvexBody(x, y, z, 6);
  CHECK(byVertices.vertices.size() == 6u);
  for (std::size_t i = 0; i < 6u; ++i)
    CHECK(byVertices.vertices[i][2] == byTriangles.vertices[i][2]);

  const ConvexBody asCount = makeConvexBody(x, y, z, 2);
  CHECK(asCount.vertices.size() == 2u);
  CHECK(makeConvexBodyFromTriangles(x, y, z, 0).vertices.empty());
  CHECK(makeConvexBodyFromTriangles(nullptr, y, z, 1).vertices.empty());
}

static void testLargeCoordinates()
{
  const iREAL offsets[3] = {1e6, 1e8, 1e9};
  for (int oi = 0; oi < 3; ++oi)
  {
    const iREAL off = offsets[oi];
    const ConvexBody a = bodyOf(translated(makeCube(0.5), off, off, off));

    /* Small gap that the old origin-based tolerance treated as touching. */
    {
      const ConvexBody b =
          bodyOf(translated(makeCube(0.5), off + 1.001, off, off));
      const ConvexContact r = gjkDistance(a, b);
      CHECK(!r.intersecting);
      CHECK(!r.touching);
      CHECK(r.distance > 0);
      CHECK_NEAR(r.distance, 0.001, 1e-5);
      checkUnitNormal(r.normal);
      CHECK_NEAR(r.normal[0], -1.0, 1e-4);
      const ConvexContact rc = convexContact(a, b);
      CHECK(!rc.intersecting);
      CHECK(!rc.touching);
      CHECK_NEAR(rc.distance, 0.001, 1e-5);
    }

    /* Clear separation with an offset across the other axes as well. */
    {
      const ConvexBody b =
          bodyOf(translated(makeCube(0.5), off + 2.0, off + 0.3, off + 0.1));
      const ConvexContact r = gjkDistance(a, b);
      CHECK(!r.intersecting);
      CHECK(!r.touching);
      CHECK_NEAR(r.distance, 1.0, 1e-4);
      checkUnitNormal(r.normal);
      CHECK_NEAR(r.normal[0], -1.0, 1e-4);
      const Point3 diff = {{r.pointA[0] - r.pointB[0],
                            r.pointA[1] - r.pointB[1],
                            r.pointA[2] - r.pointB[2]}};
      CHECK_NEAR(normalLength(diff), r.distance, 1e-4);
    }

    /* Overlap depth must not be swallowed by the offset-dependent tolerance. */
    {
      const ConvexBody b = bodyOf(translated(makeCube(0.5), off + 0.8, off, off));
      const ConvexContact r = convexContact(a, b);
      checkCoverage(r, "large coordinate overlap");
      CHECK(r.intersecting);
      CHECK(!r.touching);
      CHECK_NEAR(r.depth, 0.2, 1e-4);
      CHECK(r.normal[0] < -0.999);
      const Point3 diff = {{r.pointA[0] - r.pointB[0],
                            r.pointA[1] - r.pointB[1],
                            r.pointA[2] - r.pointB[2]}};
      CHECK_NEAR(diff[0], -r.normal[0] * r.depth, 1e-4);
      CHECK_NEAR(diff[1], -r.normal[1] * r.depth, 1e-4);
      CHECK_NEAR(diff[2], -r.normal[2] * r.depth, 1e-4);
    }
  }
}

static void testNearFloorGap()
{
  /* Offset-relative contact floor (8*eps*max|vertex|): at 1e9 this is ~3e-6,
   * so a representable 1e-5 gap must stay separated while a 1e-5 overlap is
   * still detected, and exact touching at the large offset stays touching. */
  const iREAL offsets[2] = {1e8, 1e9};
  for (int oi = 0; oi < 2; ++oi)
  {
    const iREAL off = offsets[oi];
    const ConvexBody a = bodyOf(translated(makeCube(0.5), off, off, off));

    {
      const ConvexBody b = bodyOf(
          translated(makeCube(0.5), off + 1.0 + 1e-5, off, off));
      const ConvexContact g = gjkDistance(a, b);
      CHECK(!g.intersecting);
      CHECK(!g.touching);
      CHECK_NEAR(g.distance, 1e-5, 1e-6);
      checkUnitNormal(g.normal);
      const ConvexContact r = convexContact(a, b);
      CHECK(!r.intersecting);
      CHECK(!r.touching);
      CHECK_NEAR(r.distance, 1e-5, 1e-6);
    }

    {
      const ConvexBody b = bodyOf(
          translated(makeCube(0.5), off + 1.0 - 1e-5, off, off));
      const ConvexContact r = convexContact(a, b);
      checkCoverage(r, "near-floor overlap");
      CHECK(r.intersecting);
      CHECK(!r.touching);
      CHECK_NEAR(r.depth, 1e-5, 1e-6);
      CHECK(r.normal[0] < -0.999);
    }

    {
      const ConvexBody b = bodyOf(
          translated(makeCube(0.5), off + 1.0, off, off));
      const ConvexContact r = convexContact(a, b);
      CHECK(r.intersecting);
      CHECK(r.touching);
      CHECK_NEAR(r.depth, 0.0, 1e-9);
      checkUnitNormal(r.normal);
    }
  }
}

static void checkWitnessInvariant(const ConvexContact& r, iREAL tol,
                                  const char* what)
{
  CHECK(r.intersecting);
  CHECK(r.depth > 1e-3);
  checkUnitNormal(r.normal);
  CHECK(finitePoint(r.pointA));
  CHECK(finitePoint(r.pointB));
  const Point3 diff = {{r.pointA[0] - r.pointB[0],
                        r.pointA[1] - r.pointB[1],
                        r.pointA[2] - r.pointB[2]}};
  CHECK_NEAR(normalLength(diff), r.depth, tol);
  CHECK_NEAR(diff[0], -r.normal[0] * r.depth, tol);
  CHECK_NEAR(diff[1], -r.normal[1] * r.depth, tol);
  CHECK_NEAR(diff[2], -r.normal[2] * r.depth, tol);
  (void)what;
}

static void testWitnessInvariant()
{
  const Mesh box = makeCube(0.5);
  {
    const ConvexContact r = convexContact(
        bodyOf(box), bodyOf(translated(box, 0.8, 0.0, 0.0)));
    checkWitnessInvariant(r, 1e-6, "face-face overlap");
  }
  {
    const Mesh rb =
        translated(rotated(box, Point3{{0, 0, 1}}, 0.6), 0.9, 0.1, 0.0);
    const ConvexContact r = convexContact(bodyOf(box), bodyOf(rb));
    checkWitnessInvariant(r, 1e-6, "rotated box z overlap");
  }
  {
    const Mesh ra = rotated(box, Point3{{0, 1, 0}}, 0.4);
    const Mesh rb = translated(rotated(box, Point3{{1, 1, 0.5}}, 0.7),
                               0.75, 0.35, 0.15);
    const ConvexContact r = convexContact(bodyOf(ra), bodyOf(rb));
    checkWitnessInvariant(r, 1e-6, "rotated boxes overlap");
  }
  {
    /* Split coplanar top face against a box translated sideways and up: q
     * lands strictly inside one coplanar split triangle rather than on its
     * edge, so clamping q to the selected face alone (old finish logic)
     * violates the witness invariant while the coplanar-patch search holds. */
    const Mesh split = makeFaceSplitCube();
    const ConvexContact r = convexContact(
        bodyOf(split), bodyOf(translated(box, -0.25, -0.10, 0.8)));
    checkWitnessInvariant(r, 1e-6, "coplanar split face overlap");
  }
}

/* -------------------------------------------------------------------------- */
/* Engine-level production wiring: Convex collision model and obstacle BVH.   */

using DeltaMesh = delta::geometry::mesh::Mesh;
using DeltaObject = delta::world::structure::Object;

static DeltaMesh* toDeltaMesh(const Mesh& m)
{
  const Soup s = soupOf(m);
  std::vector<iREAL> x = s.x, y = s.y, z = s.z;
  return new DeltaMesh(x, y, z);
}

static DeltaObject meshObject(const Mesh& localMesh, const Point3& centre,
                              int id, bool obstacle, iREAL epsilon)
{
  std::array<iREAL, 3> c = {{centre[0], centre[1], centre[2]}};
  std::array<iREAL, 3> zero = {{0.0, 0.0, 0.0}};
  return DeltaObject("mesh", id, toDeltaMesh(localMesh), c,
                     delta::geometry::material::MaterialType::WOOD,
                     obstacle, true, true, epsilon, zero, zero);
}

static delta::core::data::Meta::Simulation engineMeta(
    delta::core::data::Meta::CollisionModel model, iREAL dt)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = model;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = false;
  meta.gravityVector = {{0.0, 0.0, 0.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

static Mesh makeQuad(iREAL h)
{
  Mesh m;
  addVertex(m, -h, -h, 0.0);
  addVertex(m,  h, -h, 0.0);
  addVertex(m,  h,  h, 0.0);
  addVertex(m, -h,  h, 0.0);
  m.triangles = {0, 1, 2, 0, 2, 3};
  orientOutward(m);
  return m;
}

static void testEngineConvexCubes()
{
  const iREAL eps = 0.002;
  const Mesh cube = makeCube(0.5);
  const Mesh cubeB = translated(cube, 0.8, 0.0, 0.0);
  const ConvexContact oracle = convexContact(bodyOf(cube), bodyOf(cubeB));
  CHECK(oracle.intersecting);
  CHECK_NEAR(oracle.depth, 0.2, 1e-6);
  CHECK(oracle.normal[0] < -0.99);

  std::vector<DeltaObject> bodies;
  bodies.push_back(meshObject(cube, Point3{{0.0, 0.0, 0.0}}, 1, false, eps));
  bodies.push_back(meshObject(cube, Point3{{0.8, 0.0, 0.0}}, 2, false, eps));

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  delta::core::Engine engine(
      bodies, boundary,
      engineMeta(delta::core::data::Meta::CollisionModel::Convex, 1e-4));

  engine.contactDetection();
  CHECK(engine.getContactPairs().size() == 1u);
  CHECK(engine.getState().getCollisions() == 1);

  engine.deriveForces();
  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  const iREAL expectedForce =
      delta::contact::forces::params().spring * oracle.depth;
  CHECK_NEAR(engine.getMaxForceMagnitude(), expectedForce,
             1e-3 * expectedForce);
  CHECK(recs[0]._linearVelocity[0] < 0.0);  /* A pushed along B->A (-x) */
  CHECK(recs[1]._linearVelocity[0] > 0.0);  /* B pushed the other way */

  const iREAL sepBefore = recs[1]._centre[0] - recs[0]._centre[0];
  engine.updatePosition();
  const iREAL sepAfter = recs[1]._centre[0] - recs[0]._centre[0];
  CHECK(sepAfter > sepBefore);
}

static void testEngineNonConvexPair()
{
  const iREAL eps = 0.002;
  const Mesh quad = makeQuad(1.0);
  const ConvexMeshInfo info = classifyConvexMesh(quad.vertices, quad.triangles);
  CHECK(!info.convex);

  /* z gap 0.001 is inside epsA+epsB but outside the raw triangle AABBs, so
   * this also exercises the epsilon-margin query on top of TriBvh::queryPairs. */
  std::vector<DeltaObject> bodies;
  bodies.push_back(meshObject(quad, Point3{{0.0, 0.0, 0.0}}, 10, false, eps));
  bodies.push_back(meshObject(quad, Point3{{0.0, 0.0, 0.001}}, 11, false, eps));

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  delta::core::Engine engine(
      bodies, boundary,
      engineMeta(delta::core::data::Meta::CollisionModel::Convex, 1e-5));
  engine.contactDetection();
  CHECK(engine.getContactPairs().size() == 1u);
  CHECK(engine.getState().getCollisions() == 1);
}

static void testEngineObstacleBvh()
{
  const iREAL eps = 0.002;
  const iREAL radius = 0.03;
  const Mesh floor = makeQuad(1.0);

  std::vector<DeltaObject> bodies;
  bodies.push_back(meshObject(floor, Point3{{0.0, 0.0, 0.0}}, 20, true, eps));
  const iREAL mass = 1000.0 * (4.0 / 3.0) * 3.14159265358979323846 *
                     radius * radius * radius;
  DeltaObject sphere("sphere", radius, 21,
                     {{0.0, 0.0, radius - 0.001}},
                     delta::geometry::material::MaterialType::WOOD,
                     false, true, true, eps, {{0, 0, 0}}, {{0, 0, 0}});
  sphere.setMass(mass);
  bodies.push_back(sphere);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  delta::core::Engine engine(
      bodies, boundary,
      engineMeta(delta::core::data::Meta::CollisionModel::Sphere, 1e-5));
  engine.contactDetection();
  CHECK(engine.getContactPairs().size() == 1u);
  CHECK(engine.getState().getCollisions() == 1);

  engine.deriveForces();
  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  CHECK(recs[1]._linearVelocity[2] > 0.0);  /* pushed away from floor (+z) */
}

int main()
{
  testConvexity();
  testSupportMapping();
  testMakeConvexBodyTriangleConvention();
  testSeparationMatchesOracle();
  testTouching();
  testOverlap();
  testLargeCoordinates();
  testNearFloorGap();
  testWitnessInvariant();
  testEngineConvexCubes();
  testEngineNonConvexPair();
  testEngineObstacleBvh();

  if (failures == 0)
  {
    std::printf("convex_narrowphase_test: all checks passed\n");
    return 0;
  }
  std::printf("convex_narrowphase_test: %d failure(s)\n", failures);
  return 1;
}
