/*
 * Phase 1 multi-point contact manifold tests.
 *
 * One executable, four ctest cases selected by argv[1]:
 *   cube_floor        cube on a floor quad -> 4-point face manifold
 *   cube_stack        two cubes settle on a floor without sinking/tipping
 *   convex_cube_pair  GJK/EPA convex cube pair -> 4-point support-face manifold
 *   normal_continuity face normals stay continuous and reference selection
 *                     stays stable under small pose perturbations
 *
 * CHECK() rather than assert() because Release builds define -DNDEBUG.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "core/BodySpec.h"
#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/convex_narrowphase.h"
#include "dim3/contact/detection/manifold.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/geometry/material.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

#define CHECK_NEAR(a, b, tol)                                              \
  do {                                                                     \
    const iREAL _a = (a), _b = (b), _t = (tol);                            \
    if (!(std::fabs(_a - _b) <= _t)) {                                     \
      std::fprintf(stderr, "FAIL %s:%d: |%.17g - %.17g| > %g\n",           \
                   __FILE__, __LINE__, _a, _b, _t);                        \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

using delta::contact::contactpoint;
using delta::contact::detection::ContactBodyView;
using delta::contact::detection::ConvexBody;
using delta::contact::detection::ConvexContact;
using delta::contact::detection::ManifoldSource;
using delta::contact::detection::Point3;
using delta::contact::detection::buildContactManifolds;
using delta::contact::detection::convexContact;
using delta::contact::detection::makeConvexBody;
using delta::core::data::Meta::CollisionModel;
using DeltaObject = delta::world::structure::Object;
using DeltaMesh = delta::geometry::mesh::Mesh;

namespace {

struct Soup
{
  std::vector<iREAL> x, y, z;
  int triangles() const { return (int)(x.size() / 3); }
};

void addTri(Soup& s, const Point3& a, const Point3& b, const Point3& c)
{
  const Point3 p[3] = {a, b, c};
  for (int k = 0; k < 3; ++k)
  {
    s.x.push_back(p[k][0]);
    s.y.push_back(p[k][1]);
    s.z.push_back(p[k][2]);
  }
}

void addQuad(Soup& s, const Point3& a, const Point3& b, const Point3& c,
             const Point3& d)
{
  addTri(s, a, b, c);
  addTri(s, a, c, d);
}

Soup makeCubeSoup(iREAL h)
{
  const Point3 p[8] = {
      {{-h, -h, -h}}, {{h, -h, -h}}, {{h, h, -h}}, {{-h, h, -h}},
      {{-h, -h, h}},  {{h, -h, h}},  {{h, h, h}},  {{-h, h, h}}};
  Soup s;
  addQuad(s, p[0], p[3], p[2], p[1]);
  addQuad(s, p[4], p[5], p[6], p[7]);
  addQuad(s, p[0], p[1], p[5], p[4]);
  addQuad(s, p[1], p[2], p[6], p[5]);
  addQuad(s, p[2], p[3], p[7], p[6]);
  addQuad(s, p[3], p[0], p[4], p[7]);
  return s;
}

Soup makeFloorSoup(iREAL h)
{
  const Point3 a = {{-h, -h, 0.0}};
  const Point3 b = {{h, -h, 0.0}};
  const Point3 c = {{h, h, 0.0}};
  const Point3 d = {{-h, h, 0.0}};
  Soup s;
  addQuad(s, a, b, c, d);
  return s;
}

/* n x n grid of unit cells in the z=0 plane; triangle original index is
 * (i*n + j)*2 + {0,1}, same order as the mesh triangle soup. */
Soup makeGridFloorSoup(int n, iREAL cell)
{
  Soup s;
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j)
    {
      const iREAL x0 = i * cell, x1 = x0 + cell;
      const iREAL y0 = j * cell, y1 = y0 + cell;
      const Point3 a = {{x0, y0, 0.0}};
      const Point3 b = {{x1, y0, 0.0}};
      const Point3 c = {{x1, y1, 0.0}};
      const Point3 d = {{x0, y1, 0.0}};
      addQuad(s, a, b, c, d);
    }
  return s;
}

Soup translated(const Soup& src, iREAL dx, iREAL dy, iREAL dz)
{
  Soup s = src;
  for (std::size_t i = 0; i < s.x.size(); ++i)
  {
    s.x[i] += dx;
    s.y[i] += dy;
    s.z[i] += dz;
  }
  return s;
}

/* Reverse every triangle's winding (consistent inward-wound closed mesh). */
Soup flippedWinding(Soup s)
{
  for (std::size_t t = 0; t + 2 < s.x.size(); t += 3)
  {
    std::swap(s.x[t + 1], s.x[t + 2]);
    std::swap(s.y[t + 1], s.y[t + 2]);
    std::swap(s.z[t + 1], s.z[t + 2]);
  }
  return s;
}

DeltaMesh* meshFromSoup(const Soup& s)
{
  std::vector<iREAL> x = s.x, y = s.y, z = s.z;
  return new DeltaMesh(x, y, z);
}

DeltaObject rawMeshBody(const Soup& s, const Point3& centre, int id,
                        bool obstacle, iREAL epsilon, bool friction = true)
{
  std::array<iREAL, 3> c = {{centre[0], centre[1], centre[2]}};
  std::array<iREAL, 3> zero = {{0, 0, 0}};
  return DeltaObject("mesh", id, meshFromSoup(s), c,
                     delta::geometry::material::MaterialType::WOOD,
                     obstacle, friction, true, epsilon, zero, zero);
}

DeltaObject specMeshBody(const Soup& s, const Point3& centre, int id,
                         bool obstacle, iREAL epsilon, iREAL density)
{
  DeltaMesh* mesh = meshFromSoup(s);
  delta::core::BodySpec spec =
      delta::core::BodySpec::withMesh(mesh, {{centre[0], centre[1], centre[2]}})
          .id(id).epsilon(epsilon).density(density);
  if (obstacle) spec.obstacle();
  return spec.build();
}

delta::core::data::Meta::Simulation metaFor(CollisionModel model, iREAL dt,
                                            bool gravity)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = model;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = gravity;
  meta.gravityVector = {{0.0, 0.0, -10.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

/* Collect contact points for particle local index `local` against partner
 * global id `partnerId`, from the engine's active collision lists. */
std::vector<contactpoint> contactsAgainst(delta::core::Engine& engine,
                                          int local, int partnerId)
{
  std::vector<contactpoint> out;
  const std::vector<std::vector<delta::core::data::Meta::Collisions> >& act =
      engine.getActiveCollisions();
  if (local < 0 || local >= (int)act.size()) return out;
  for (std::size_t i = 0; i < act[local].size(); ++i)
  {
    if (act[local][i]._partner.globalParticleID == partnerId)
      out.insert(out.end(), act[local][i]._contactPoints.begin(),
                 act[local][i]._contactPoints.end());
  }
  return out;
}

ConvexBody cubeBody(iREAL half)
{
  std::vector<Point3> v;
  for (int ix = 0; ix < 2; ++ix)
    for (int iy = 0; iy < 2; ++iy)
      for (int iz = 0; iz < 2; ++iz)
        v.push_back(Point3{{(ix ? half : -half), (iy ? half : -half),
                            (iz ? half : -half)}});
  ConvexBody b;
  b.vertices = v;
  return b;
}

ConvexBody translatedBody(const ConvexBody& src, iREAL dx, iREAL dy, iREAL dz)
{
  ConvexBody b = src;
  for (std::size_t i = 0; i < b.vertices.size(); ++i)
  {
    b.vertices[i][0] += dx;
    b.vertices[i][1] += dy;
    b.vertices[i][2] += dz;
  }
  return b;
}

ConvexBody rotatedAboutX(const ConvexBody& src, const Point3& centre, iREAL a)
{
  ConvexBody b = src;
  const iREAL c = std::cos(a), s = std::sin(a);
  for (std::size_t i = 0; i < b.vertices.size(); ++i)
  {
    const iREAL y = b.vertices[i][1] - centre[1];
    const iREAL z = b.vertices[i][2] - centre[2];
    b.vertices[i][1] = centre[1] + c * y - s * z;
    b.vertices[i][2] = centre[2] + s * y + c * z;
  }
  return b;
}

void checkFinite(const contactpoint& cp)
{
  for (int d = 0; d < 3; ++d)
  {
    CHECK(std::isfinite(cp.x[d]));
    CHECK(std::isfinite(cp.normal[d]));
    CHECK(std::isfinite(cp.P[d]));
    CHECK(std::isfinite(cp.Q[d]));
    CHECK(std::isfinite(cp.localAnchorA[d]));
    CHECK(std::isfinite(cp.localAnchorB[d]));
  }
  CHECK(std::isfinite(cp.depth) && cp.depth >= 0.0);
}

void checkManifoldShape(const std::vector<contactpoint>& pts, int expectedCount,
                        const iREAL expectedNormal[3])
{
  CHECK((int)pts.size() == expectedCount);
  if (pts.empty()) return;
  const int id = pts[0].manifoldId;
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    checkFinite(pts[i]);
    CHECK(pts[i].manifoldId == id);
    CHECK(pts[i].manifoldCount == expectedCount);
    CHECK(pts[i].featureTypeA != delta::contact::ContactFeatureNone);
    CHECK(pts[i].featureTypeB != delta::contact::ContactFeatureNone);
    const iREAL nd = pts[i].normal[0] * expectedNormal[0] +
                     pts[i].normal[1] * expectedNormal[1] +
                     pts[i].normal[2] * expectedNormal[2];
    CHECK(nd > 0.999);
  }
  for (int i = 0; i < (int)pts.size(); ++i)
    for (int j = i + 1; j < (int)pts.size(); ++j)
    {
      iREAL d2 = 0.0;
      for (int d = 0; d < 3; ++d)
      {
        const iREAL delta = pts[i].x[d] - pts[j].x[d];
        d2 += delta * delta;
      }
      CHECK(d2 > 1e-12);
    }
}

/* Normal stiffness summed over a 4-point manifold equals a single point with
 * the same depth; the manifold is not four times stiffer. */
void testForceNormalization()
{
  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 1000.0;
  p.dashpot = 0.0;
  p.friction = 0.0;
  delta::contact::forces::setParams(p);

  iREAL posA[3] = {0, 0, 0}, posB[3] = {0, 0, -1};
  iREAL ang[3] = {0, 0, 0}, lin[3] = {0, 0, 0};
  iREAL inv[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
  iREAL rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const iREAL depth = 0.01;
  contactpoint base;
  base.normal[0] = 0; base.normal[1] = 0; base.normal[2] = 1;
  base.depth = depth;
  base.friction = false;

  std::vector<contactpoint> one(1, base);
  one[0].manifoldCount = 1;
  std::vector<contactpoint> four(4, base);
  for (int i = 0; i < 4; ++i)
  {
    four[i].x[0] = (i & 1) ? 0.5 : -0.5;
    four[i].x[1] = (i & 2) ? 0.5 : -0.5;
    four[i].manifoldCount = 4;
  }
  iREAL f1[3] = {0, 0, 0}, t1[3] = {0, 0, 0};
  iREAL f4[3] = {0, 0, 0}, t4[3] = {0, 0, 0};
  delta::contact::forces::getContactsForces(
      one, posA, posA, ang, ang, lin, 1.0, inv, rot, 0,
      posB, posB, ang, ang, lin, 1.0, inv, rot, 0, f1, t1, false);
  delta::contact::forces::getContactsForces(
      four, posA, posA, ang, ang, lin, 1.0, inv, rot, 0,
      posB, posB, ang, ang, lin, 1.0, inv, rot, 0, f4, t4, false);
  const iREAL expected = p.spring * depth;
  CHECK_NEAR(f1[2], expected, 1e-9);
  CHECK_NEAR(f4[2], expected, 1e-9);
  /* Symmetric normal forces cancel torque about the centre. */
  CHECK_NEAR(t4[0], 0.0, 1e-9);
  CHECK_NEAR(t4[1], 0.0, 1e-9);

  /* Damping is not N times larger either. */
  p.dashpot = 0.5;
  delta::contact::forces::setParams(p);
  lin[2] = 0.1;
  f1[0] = f1[1] = f1[2] = 0;
  f4[0] = f4[1] = f4[2] = 0;
  delta::contact::forces::getContactsForces(
      one, posA, posA, ang, ang, lin, 10.0, inv, rot, 0,
      posB, posB, ang, ang, lin, 10.0, inv, rot, 0, f1, t1, false);
  delta::contact::forces::getContactsForces(
      four, posA, posA, ang, ang, lin, 10.0, inv, rot, 0,
      posB, posB, ang, ang, lin, 10.0, inv, rot, 0, f4, t4, false);
  CHECK(f4[2] > 0.0);
  CHECK(f4[2] <= f1[2] * 1.0001);
  delta::contact::forces::setParams(saved);
}

/* ---- case 1: cube on floor -> 4-point manifold ------------------------- */
void testCubeFloor()
{
  const iREAL eps = 0.002;
  const std::array<iREAL, 6> boundary = {{-5, -5, -5, 5, 5, 5}};
  Soup floor = makeFloorSoup(2.0);
  Soup cube = makeCubeSoup(0.5);
  std::vector<DeltaObject> bodies;
  bodies.push_back(rawMeshBody(floor, Point3{{0, 0, 0}}, 10, true, eps));
  /* Bottom face 0.0005 above the floor: inside the acceptance margin. */
  bodies.push_back(rawMeshBody(cube, Point3{{0, 0, 0.5005}}, 11, false, eps));

  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::BruteForce, 1e-4, false));
  engine.contactDetection();
  const std::vector<contactpoint> allPts = contactsAgainst(engine, 1, 10);
  std::vector<contactpoint> pts;
  for (std::size_t i = 0; i < allPts.size(); ++i)
    if (allPts[i].manifoldCount == 4) pts.push_back(allPts[i]);
  const iREAL up[3] = {0, 0, 1};
  checkManifoldShape(pts, 4, up);
  iREAL minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    minX = std::min(minX, pts[i].x[0]);
    maxX = std::max(maxX, pts[i].x[0]);
    minY = std::min(minY, pts[i].x[1]);
    maxY = std::max(maxY, pts[i].x[1]);
    CHECK(pts[i].featureTypeA == delta::contact::ContactFeatureFace);
    CHECK(pts[i].featureTypeB == delta::contact::ContactFeatureFace);
    CHECK(pts[i].x[2] >= -1e-9 && pts[i].x[2] <= 0.002);
    /* Local anchors are body-local, not the world point. */
    const iREAL m = std::fabs(pts[i].localAnchorA[0]) +
                    std::fabs(pts[i].localAnchorA[1]) +
                    std::fabs(pts[i].localAnchorA[2]);
    CHECK(m > 0.1);
  }
  CHECK_NEAR(maxX - minX, 1.0, 1e-6);
  CHECK_NEAR(maxY - minY, 1.0, 1e-6);

  /* Same geometry through the convex model's mixed/convex pair path: the
   * non-convex floor still gets the mesh manifold. */
  std::vector<DeltaObject> bodies2;
  bodies2.push_back(rawMeshBody(floor, Point3{{0, 0, 0}}, 20, true, eps));
  bodies2.push_back(rawMeshBody(cube, Point3{{0, 0, 0.5005}}, 21, false, eps));
  delta::core::Engine convexEngine(
      bodies2, boundary, metaFor(CollisionModel::Convex, 1e-4, false));
  convexEngine.contactDetection();
  const std::vector<contactpoint> allPts2 = contactsAgainst(convexEngine, 1, 20);
  std::vector<contactpoint> pts2;
  for (std::size_t i = 0; i < allPts2.size(); ++i)
    if (allPts2[i].manifoldCount == 4) pts2.push_back(allPts2[i]);
  checkManifoldShape(pts2, 4, up);

  testForceNormalization();
  std::printf("cube_floor OK: 4-point face manifold (BruteForce and Convex)\n");
}

/* ---- case 2: cube stack settles ---------------------------------------- */
void testCubeStack()
{
  const iREAL eps = 0.006;
  const std::array<iREAL, 6> boundary = {{-5, -5, -5, 5, 5, 5}};
  Soup floor = makeFloorSoup(3.0);
  Soup cube = makeCubeSoup(0.5);
  std::vector<DeltaObject> bodies;
  bodies.push_back(specMeshBody(floor, Point3{{0, 0, 0}}, 30, true, eps, 10.0));
  bodies.push_back(specMeshBody(cube, Point3{{0, 0, 0.5003}}, 31, false, eps, 10.0));
  bodies.push_back(specMeshBody(cube, Point3{{0, 0, 1.5006}}, 32, false, eps, 10.0));

  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 2.0e5;
  p.dashpot = 0.5;
  p.friction = 0.5;
  delta::contact::forces::setParams(p);

  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Convex, 5e-4, true));
  const int steps = 1200;
  for (int step = 0; step < steps; ++step) engine.iterate();

  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  CHECK(recs.size() == 3u);
  for (std::size_t i = 0; i < recs.size(); ++i)
  {
    for (int d = 0; d < 3; ++d)
    {
      CHECK(std::isfinite(recs[i]._centre[d]));
      CHECK(std::isfinite(recs[i]._linearVelocity[d]));
      CHECK(std::isfinite(recs[i]._angularVelocity[d]));
    }
  }
  const std::array<iREAL, 3>& c1 = recs[1]._centre;
  const std::array<iREAL, 3>& c2 = recs[2]._centre;
  /* Both cubes stay stacked near their resting heights and do not drift or
   * tip away. */
  CHECK(c1[2] > 0.45 && c1[2] < 0.56);
  CHECK(c2[2] > 1.42 && c2[2] < 1.56);
  CHECK(c2[2] - c1[2] > 0.9 && c2[2] - c1[2] < 1.1);
  CHECK(std::fabs(c1[0]) < 0.05 && std::fabs(c1[1]) < 0.05);
  CHECK(std::fabs(c2[0]) < 0.05 && std::fabs(c2[1]) < 0.05);
  const iREAL v2 = std::sqrt(recs[2]._linearVelocity[0] *
                                 recs[2]._linearVelocity[0] +
                             recs[2]._linearVelocity[1] *
                                 recs[2]._linearVelocity[1] +
                             recs[2]._linearVelocity[2] *
                                 recs[2]._linearVelocity[2]);
  CHECK(v2 < 0.05);
  CHECK(!engine.getContactPairs().empty());

  /* Cube/cube convex face contact carries a 4-point manifold. */
  const std::vector<contactpoint> cubePair = contactsAgainst(engine, 2, 31);
  if (!cubePair.empty())
  {
    const iREAL up[3] = {0, 0, 1};
    checkManifoldShape(cubePair, 4, up);
  }
  delta::contact::forces::setParams(saved);
  std::printf("cube_stack OK: 2-cube stack settles at z=%.4f, %.4f, |v2|=%.3g\n",
              c1[2], c2[2], v2);
}

/* ---- case 3: convex GJK/EPA cube pair ---------------------------------- */
void testConvexCubePair()
{
  const iREAL eps = 0.002;
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  Soup cube = makeCubeSoup(0.5);
  std::vector<DeltaObject> bodies;
  bodies.push_back(rawMeshBody(cube, Point3{{0, 0, 0}}, 1, false, eps));
  bodies.push_back(rawMeshBody(cube, Point3{{0.8, 0, 0}}, 2, false, eps));

  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Convex, 1e-4, false));
  engine.contactDetection();
  const std::vector<contactpoint> aPts = contactsAgainst(engine, 0, 2);
  const std::vector<contactpoint> bPts = contactsAgainst(engine, 1, 1);
  const iREAL minusX[3] = {-1, 0, 0};
  const iREAL plusX[3] = {1, 0, 0};
  checkManifoldShape(aPts, 4, minusX);
  checkManifoldShape(bPts, 4, plusX);
  for (std::size_t i = 0; i < aPts.size(); ++i)
  {
    CHECK_NEAR(aPts[i].x[0], 0.4, 1e-9);
    CHECK_NEAR(aPts[i].depth, 0.2, 1e-9);
    CHECK(std::fabs(aPts[i].x[1]) <= 0.500001);
    CHECK(std::fabs(aPts[i].x[2]) <= 0.500001);
    CHECK(aPts[i].featureTypeA == delta::contact::ContactFeatureFace);
    CHECK(aPts[i].featureTypeB == delta::contact::ContactFeatureFace);
  }

  /* Total normal force equals one single-point spring of the same depth. */
  engine.deriveForces();
  const iREAL expected =
      delta::contact::forces::params().spring * 0.2;
  CHECK_NEAR(engine.getMaxForceMagnitude(), expected, 1e-3 * expected);

  /* Vertex-only convex bodies (no mesh triangles) take the same support-face
   * path through buildContactManifolds(ConvexSupport). */
  ConvexBody ca = cubeBody(0.5);
  ConvexBody cb = translatedBody(ca, 0.8, 0.0, 0.0);
  ConvexContact r = convexContact(ca, cb);
  CHECK(r.intersecting);
  contactpoint cp(r.pointA[0], r.pointA[1], r.pointA[2], eps, 1,
                  r.pointB[0], r.pointB[1], r.pointB[2], eps, 2, false);
  for (int d = 0; d < 3; ++d) cp.normal[d] = r.normal[d];
  cp.depth = r.depth;
  std::vector<contactpoint> pts(1, cp);
  ContactBodyView va, vb;
  va.convex = &ca;
  va.globalId = 1;
  vb.convex = &cb;
  vb.globalId = 2;
  buildContactManifolds(pts, va, vb, ManifoldSource::ConvexSupport);
  checkManifoldShape(pts, 4, minusX);

  std::printf("convex_cube_pair OK: 4-point convex support manifold, force=%g\n",
              engine.getMaxForceMagnitude());
}

/* ---- case 4: normal continuity / stable reference face ----------------- */
void testNormalContinuity()
{
  const iREAL eps = 0.002;
  const ConvexBody baseA = cubeBody(0.5);
  const ConvexBody baseB = translatedBody(baseA, 0.8, 0.0, 0.0);
  iREAL prev[3] = {0, 0, 0};
  bool havePrev = false;
  for (int sample = 0; sample < 41; ++sample)
  {
    const iREAL a = -0.04 + 0.002 * sample;       /* rotate about contact normal */
    const iREAL yOff = 0.05 * std::sin(0.7 * sample);
    ConvexBody ca = baseA;
    ConvexBody cb = rotatedAboutX(baseB, Point3{{0.8, yOff, 0}}, a);
    for (std::size_t i = 0; i < cb.vertices.size(); ++i)
      cb.vertices[i][1] += yOff;
    ConvexContact r = convexContact(ca, cb);
    CHECK(r.intersecting);
    const iREAL expectedN[3] = {-1.0, 0.0, 0.0};
    CHECK(r.normal[0] * expectedN[0] + r.normal[1] * expectedN[1] +
              r.normal[2] * expectedN[2] > 0.99);

    contactpoint cp(r.pointA[0], r.pointA[1], r.pointA[2], eps, 1,
                    r.pointB[0], r.pointB[1], r.pointB[2], eps, 2, false);
    for (int d = 0; d < 3; ++d) cp.normal[d] = r.normal[d];
    cp.depth = r.depth;
    std::vector<contactpoint> pts(1, cp);
    ContactBodyView va, vb;
    va.convex = &ca; va.globalId = 1;
    vb.convex = &cb; vb.globalId = 2;
    buildContactManifolds(pts, va, vb, ManifoldSource::ConvexSupport);
    const iREAL n[3] = {pts[0].normal[0], pts[0].normal[1], pts[0].normal[2]};
    checkManifoldShape(pts, 4, expectedN);
    CHECK(n[0] < -0.999);
    CHECK(std::fabs(n[1]) < 1e-3 && std::fabs(n[2]) < 1e-3);
    if (havePrev)
    {
      const iREAL d = n[0] * prev[0] + n[1] * prev[1] + n[2] * prev[2];
      CHECK(d > 0.9999);
    }
    for (int d = 0; d < 3; ++d) prev[d] = n[d];
    havePrev = true;
  }

  /* Reversing body ids / order keeps a deterministic reference face: the
   * contact normal still points from B toward A with the same sign convention. */
  {
    ConvexBody ca = cubeBody(0.5);
    ConvexBody cb = translatedBody(ca, 0.8, 0.0, 0.0);
    ConvexContact r = convexContact(ca, cb);
    contactpoint cp(r.pointA[0], r.pointA[1], r.pointA[2], eps, 1,
                    r.pointB[0], r.pointB[1], r.pointB[2], eps, 2, false);
    for (int d = 0; d < 3; ++d) cp.normal[d] = r.normal[d];
    cp.depth = r.depth;
    std::vector<contactpoint> p1(1, cp), p2(1, cp);
    ContactBodyView v1a, v1b, v2a, v2b;
    v1a.convex = &ca; v1a.globalId = 1;
    v1b.convex = &cb; v1b.globalId = 2;
    buildContactManifolds(p1, v1a, v1b, ManifoldSource::ConvexSupport);
    /* Swap roles and negate the input normal accordingly. */
    for (int d = 0; d < 3; ++d) p2[0].normal[d] = -r.normal[d];
    v2a.convex = &cb; v2a.globalId = 1;
    v2b.convex = &ca; v2b.globalId = 2;
    buildContactManifolds(p2, v2a, v2b, ManifoldSource::ConvexSupport);
    const iREAL nx[3] = {-1, 0, 0};
    const iREAL px[3] = {1, 0, 0};
    checkManifoldShape(p1, 4, nx);
    checkManifoldShape(p2, 4, px);
    /* The same physical face wins the reference-selection tie-break through
     * the lower global id, so the two runs mirror each other exactly. */
    CHECK_NEAR(p1[0].featureIndexB, p2[0].featureIndexA, 0.0);
  }

  std::printf("normal_continuity OK: 41 pose samples keep a continuous face normal\n");
}

/* ---- case 6: inward-wound convex cube pair -----------------------------
 * classifyConvexMesh accepts consistently inward-wound closed meshes, so the
 * convex support manifold must orient triangle normals outward before choosing
 * the support face. Unequal cubes make swapped opposite-face selection shift
 * the manifold off the real contact plane. */
void testConvexInwardWinding()
{
  const iREAL eps = 0.002;
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  Soup cubeA = flippedWinding(makeCubeSoup(0.5));
  Soup cubeB = flippedWinding(makeCubeSoup(0.3));
  std::vector<DeltaObject> bodies;
  bodies.push_back(rawMeshBody(cubeA, Point3{{0, 0, 0}}, 60, false, eps));
  bodies.push_back(rawMeshBody(cubeB, Point3{{0.7, 0, 0}}, 61, false, eps));

  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Convex, 1e-4, false));
  engine.contactDetection();
  const std::vector<contactpoint> pts = contactsAgainst(engine, 0, 61);
  const iREAL minusX[3] = {-1, 0, 0};
  checkManifoldShape(pts, 4, minusX);

  const std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    /* A right face x=0.5, B left face x=0.4 (overlap 0.1), midpoint 0.45. */
    CHECK_NEAR(pts[i].P[0], 0.5, 1e-9);
    CHECK_NEAR(pts[i].Q[0], 0.4, 1e-9);
    CHECK_NEAR(pts[i].x[0], 0.45, 1e-9);
    CHECK_NEAR(pts[i].depth, 0.1, 1e-9);
    CHECK_NEAR(pts[i].localAnchorA[0], pts[i].P[0] - recs[0]._centreOfMass[0], 1e-9);
    CHECK_NEAR(pts[i].localAnchorB[0], pts[i].Q[0] - recs[1]._centreOfMass[0], 1e-9);
  }
  std::printf("convex_inward_winding OK: inward-wound support face gives P=0.5 Q=0.4\n");
}

/* ---- case 7: sphere-on-mesh BA keeps body-local P/Q anchors -------------
 * When the obstacle mesh is candidate A and the sphere is candidate B,
 * sphereWithBarrierBA must build P/master on the mesh and Q/slave on the
 * sphere, otherwise localAnchorA/B are computed against the wrong bodies. */
void testSphereMeshBAAnchors()
{
  const iREAL eps = 0.002;
  const iREAL radius = 0.05;
  const std::array<iREAL, 6> boundary = {{-5, -5, -5, 5, 5, 5}};
  Soup floor = makeCubeSoup(1.0);
  std::vector<DeltaObject> bodies;
  bodies.push_back(rawMeshBody(floor, Point3{{0, 0, 0}}, 70, true, eps));
  const std::array<iREAL, 3> sc = {{0.2, 0.3, 1.0 + radius - 0.001}};
  DeltaObject sphere("sphere", radius, 71, sc,
                     delta::geometry::material::MaterialType::WOOD,
                     false, true, true, eps, {{0, 0, 0}}, {{0, 0, 0}});
  sphere.setMass(1.0);
  bodies.push_back(sphere);

  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Sphere, 1e-4, false));
  engine.contactDetection();
  const std::vector<contactpoint> pts = contactsAgainst(engine, 1, 70);
  CHECK(!pts.empty());
  const std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  const std::array<iREAL, 3>& comA = recs[0]._centreOfMass;
  const std::array<iREAL, 3>& comB = recs[1]._centreOfMass;
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    const contactpoint& cp = pts[i];
    CHECK(cp.master == 70 && cp.slave == 71);
    CHECK(cp.featureTypeA == delta::contact::ContactFeatureFace);
    CHECK(cp.featureTypeB == delta::contact::ContactFeatureSphere);
    CHECK_NEAR(cp.P[2], 1.0, 1e-12);       /* triangle point on top face */
    const iREAL dx = cp.Q[0] - comB[0];
    const iREAL dy = cp.Q[1] - comB[1];
    const iREAL dz = cp.Q[2] - comB[2];
    CHECK_NEAR(std::sqrt(dx*dx + dy*dy + dz*dz), radius, 1e-9);
    for (int d = 0; d < 3; ++d)
    {
      CHECK_NEAR(cp.localAnchorA[d], cp.P[d] - comA[d], 1e-9);
      CHECK_NEAR(cp.localAnchorB[d], cp.Q[d] - comB[d], 1e-9);
    }
  }
  std::printf("sphere_mesh_anchors OK: BA P/Q and local anchors match A=mesh B=sphere\n");
}

/* ---- case 5: BVH-filtered obstacle keeps original triangle indices -------
 * The obstacle grid is large; the BVH returns only the triangles near the cube
 * (original indices near the end of the 800-triangle mesh). Narrowphase runs
 * on the compacted arrays, so before the manifold builder the contacts must be
 * remapped back to original full-mesh indices or the face clusters read the
 * wrong triangles. */
void testFilteredObstacle()
{
  const iREAL eps = 0.002;
  const std::array<iREAL, 6> boundary = {{-20, -20, -20, 40, 40, 20}};
  const int n = 20;
  const iREAL cell = 1.0;
  Soup grid = makeGridFloorSoup(n, cell);
  CHECK(grid.triangles() == 2 * n * n);
  Soup cube = makeCubeSoup(0.5);
  const iREAL cx = 18.5, cy = 10.5;
  auto checkOriginalTriangle = [&](const contactpoint& cp, int tri)
  {
    CHECK(tri >= 0 && tri < grid.triangles());
    const int base = 3 * tri;
    const iREAL vx = (grid.x[base] + grid.x[base + 1] + grid.x[base + 2]) / 3.0;
    const iREAL vy = (grid.y[base] + grid.y[base + 1] + grid.y[base + 2]) / 3.0;
    const iREAL vz = (grid.z[base] + grid.z[base + 1] + grid.z[base + 2]) / 3.0;
    CHECK_NEAR(vz, 0.0, 1e-12);
    CHECK(std::fabs(vx - cx) < 2.5);
    CHECK(std::fabs(vy - cy) < 2.5);
    CHECK(tri != 0);  /* the filtered list must not start at original 0 here */
    (void)cp;
  };

  /* --- HybridOnTrianglePairs mesh-mesh path with ObstacleBvh filtering --- */
  {
    std::vector<DeltaObject> bodies;
    /* Grid mesh centroid is (10, 10, 0); passing that as the body centre keeps
     * the grid in place at x,y in [0, 20]. */
    bodies.push_back(rawMeshBody(grid, Point3{{10.0, 10.0, 0.0}}, 40, true, eps));
    bodies.push_back(rawMeshBody(cube, Point3{{cx, cy, 0.5005}}, 41, false, eps));
    delta::core::Engine engine(
        bodies, boundary,
        metaFor(CollisionModel::HybridOnTrianglePairs, 1e-4, false));
    engine.contactDetection();
    const std::vector<contactpoint> all = contactsAgainst(engine, 1, 40);
    std::vector<contactpoint> manifold;
    for (std::size_t i = 0; i < all.size(); ++i)
      if (all[i].manifoldCount == 4) manifold.push_back(all[i]);

    const iREAL up[3] = {0, 0, 1};
    checkManifoldShape(manifold, 4, up);
    for (std::size_t i = 0; i < manifold.size(); ++i)
    {
      checkOriginalTriangle(manifold[i], manifold[i].triangleA);
      CHECK(manifold[i].featureTypeA ==
            delta::contact::ContactFeatureFace);
      CHECK(manifold[i].featureIndexA == manifold[i].triangleA);
      CHECK(manifold[i].triangleB >= 0 && manifold[i].triangleB < 12);
      CHECK(manifold[i].featureIndexB == manifold[i].triangleB);
      CHECK_NEAR(manifold[i].x[0], cx, 0.75);
      CHECK_NEAR(manifold[i].x[1], cy, 0.75);
    }
  }

  /* --- Sphere model sphere-on-filtered-obstacle path --- */
  {
    const iREAL radius = 0.05;
    std::vector<DeltaObject> bodies;
    bodies.push_back(rawMeshBody(grid, Point3{{10.0, 10.0, 0.0}}, 50, true, eps));
    delta::world::structure::Object sphere(
        "sphere", radius, 51, {{cx, cy, radius + 0.0005}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, eps, {{0, 0, 0}}, {{0, 0, 0}});
    const iREAL mass = 20000.0 * (4.0 / 3.0) * 3.14159265358979323846 *
                       radius * radius * radius;
    sphere.setMass(mass);
    bodies.push_back(sphere);

    delta::core::Engine engine(
        bodies, boundary, metaFor(CollisionModel::Sphere, 1e-4, false));
    engine.contactDetection();
    const std::vector<contactpoint> pts = contactsAgainst(engine, 1, 50);
    CHECK(!pts.empty());
    for (std::size_t i = 0; i < pts.size(); ++i)
    {
      CHECK(pts[i].featureTypeA == delta::contact::ContactFeatureFace);
      if (pts[i].triangleA >= 0)
      {
        checkOriginalTriangle(pts[i], pts[i].triangleA);
        CHECK(pts[i].featureIndexA == pts[i].triangleA);
      }
    }
  }

  std::printf("filtered_obstacle OK: remapped original triangle indices + 4-point manifold\n");
}

}  // namespace

int main(int argc, char** argv)
{
  const std::string which = argc > 1 ? argv[1] : "";
  if (which == "cube_floor") testCubeFloor();
  else if (which == "cube_stack") testCubeStack();
  else if (which == "convex_cube_pair") testConvexCubePair();
  else if (which == "normal_continuity") testNormalContinuity();
  else if (which == "filtered_obstacle") testFilteredObstacle();
  else if (which == "convex_inward_winding") testConvexInwardWinding();
  else if (which == "sphere_mesh_anchors") testSphereMeshBAAnchors();
  else
  {
    std::fprintf(stderr, "usage: %s cube_floor|cube_stack|convex_cube_pair|normal_continuity|filtered_obstacle|convex_inward_winding|sphere_mesh_anchors\n",
                 argv[0]);
    return 2;
  }
  return 0;
}
