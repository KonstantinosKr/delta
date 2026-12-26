/*
 * Engine-level convex/BVH integration tests: convex cache refresh across
 * updatePosition and same-pose vertex edits, non-convex triangle-pair queries
 * (exact pair count, normals, no duplicates, agreement with brute force),
 * multi-obstacle BVH filtering, mixed convex/nonconvex/sphere pairs, and
 * obstacle BVH fingerprint rebuild / explicit invalidation.
 *
 * CHECK() rather than assert() because a Release build defines -DNDEBUG.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <set>
#include <utility>
#include <vector>

#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/convex_narrowphase.h"
#include "dim3/contact/detection/hardennormal.h"
#include "dim3/contact/detection/sphere.h"
#include "dim3/contact/detection/tri_bvh.h"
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
      std::fprintf(stderr, "FAIL %s:%d: |%g - %g| > %g\n",                 \
                   __FILE__, __LINE__, _a, _b, _t);                        \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

using delta::contact::contactpoint;
using delta::contact::detection::BvhAabb;
using delta::contact::detection::ConvexBody;
using delta::contact::detection::ConvexContact;
using delta::contact::detection::Point3;
using delta::contact::detection::TriBvh;
using delta::contact::detection::TriPair;
using delta::contact::detection::bfSolver;
using delta::contact::detection::convexContact;
using delta::contact::detection::makeConvexBodyFromTriangles;
using delta::core::data::Meta::CollisionModel;

using DeltaMesh = delta::geometry::mesh::Mesh;
using DeltaObject = delta::world::structure::Object;

namespace {

struct Soup
{
  std::vector<iREAL> x, y, z;
  int triangles() const { return static_cast<int>(x.size() / 3); }
};

static void addSoupTriangle(Soup& s, const Point3& a, const Point3& b,
                            const Point3& c)
{
  const Point3 pts[3] = {a, b, c};
  for (int k = 0; k < 3; ++k)
  {
    s.x.push_back(pts[k][0]);
    s.y.push_back(pts[k][1]);
    s.z.push_back(pts[k][2]);
  }
}

static void addSoupQuad(Soup& s, const Point3& a, const Point3& b,
                        const Point3& c, const Point3& d)
{
  addSoupTriangle(s, a, b, c);
  addSoupTriangle(s, a, c, d);
}

static Soup translatedSoup(const Soup& src, iREAL dx, iREAL dy, iREAL dz)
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

/* Outward-wound cube of half extent h, as a 12-triangle soup. */
static Soup makeCubeSoup(iREAL h)
{
  const Point3 p[8] = {
      {{-h, -h, -h}}, {{h, -h, -h}}, {{h, h, -h}}, {{-h, h, -h}},
      {{-h, -h, h}},  {{h, -h, h}},  {{h, h, h}},  {{-h, h, h}}};
  Soup s;
  addSoupQuad(s, p[0], p[3], p[2], p[1]);  /* bottom */
  addSoupQuad(s, p[4], p[5], p[6], p[7]);  /* top */
  addSoupQuad(s, p[0], p[1], p[5], p[4]);  /* front */
  addSoupQuad(s, p[1], p[2], p[6], p[5]);  /* right */
  addSoupQuad(s, p[2], p[3], p[7], p[6]);  /* back */
  addSoupQuad(s, p[3], p[0], p[4], p[7]);  /* left */
  return s;
}

/* Flip triangles whose normal points toward the average vertex. Used for
 * closed meshes whose faces are listed without consistent winding. */
static void orientSoupOutward(Soup& s)
{
  Point3 inside = {{0, 0, 0}};
  const int n = s.triangles();
  for (std::size_t i = 0; i < s.x.size(); ++i)
  {
    inside[0] += s.x[i];
    inside[1] += s.y[i];
    inside[2] += s.z[i];
  }
  for (int d = 0; d < 3; ++d) {inside[d] /= (iREAL)s.x.size();}
  for (int t = 0; t < n; ++t)
  {
    const int a = 3 * t, b = 3 * t + 1, c = 3 * t + 2;
    const iREAL u[3] = {s.x[b] - s.x[a], s.y[b] - s.y[a], s.z[b] - s.z[a]};
    const iREAL v[3] = {s.x[c] - s.x[a], s.y[c] - s.y[a], s.z[c] - s.z[a]};
    const iREAL nn[3] = {u[1] * v[2] - u[2] * v[1],
                         u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    const iREAL dot = nn[0] * (inside[0] - s.x[a]) +
                      nn[1] * (inside[1] - s.y[a]) +
                      nn[2] * (inside[2] - s.z[a]);
    if (dot > 0.0)
    {
      std::swap(s.x[b], s.x[c]);
      std::swap(s.y[b], s.y[c]);
      std::swap(s.z[b], s.z[c]);
    }
  }
}

/* Closed, consistently wound concave cube (same shape as the narrowphase
 * suite's notched cube); inertia/mass are well-defined for deriveForces(). */
static Soup makeNotchedCubeSoup()
{
  const iREAL h = 1.0;
  const Point3 p[9] = {
      {{-h, -h, -h}}, {{h, -h, -h}}, {{h, h, -h}}, {{-h, h, -h}},
      {{-h, -h, h}},  {{h, -h, h}},  {{h, h, h}},  {{-h, h, h}},
      {{0, 0, 0.2}}};
  Soup s;
  addSoupQuad(s, p[0], p[3], p[2], p[1]);
  addSoupQuad(s, p[0], p[1], p[5], p[4]);
  addSoupQuad(s, p[1], p[2], p[6], p[5]);
  addSoupQuad(s, p[2], p[3], p[7], p[6]);
  addSoupQuad(s, p[3], p[0], p[4], p[7]);
  addSoupTriangle(s, p[4], p[5], p[8]);
  addSoupTriangle(s, p[5], p[6], p[8]);
  addSoupTriangle(s, p[6], p[7], p[8]);
  addSoupTriangle(s, p[7], p[4], p[8]);
  orientSoupOutward(s);
  return s;
}

/* Horizontal open quad in the plane z = z0, x/y in [-h, h]. */
static Soup makeQuadSoup(iREAL h, iREAL z0)
{
  const Point3 a = {{-h, -h, z0}};
  const Point3 b = {{h, -h, z0}};
  const Point3 c = {{h, h, z0}};
  const Point3 d = {{-h, h, z0}};
  Soup s;
  addSoupQuad(s, a, b, c, d);
  return s;
}

/* Vertical open quad in the plane x = x0, y/z in [-h, h] (crosses makeQuadSoup). */
static Soup makeVerticalQuadSoup(iREAL h, iREAL x0)
{
  const Point3 a = {{x0, -h, -h}};
  const Point3 b = {{x0, h, -h}};
  const Point3 c = {{x0, h, h}};
  const Point3 d = {{x0, -h, h}};
  Soup s;
  addSoupQuad(s, a, b, c, d);
  return s;
}

static DeltaMesh* meshFromSoup(const Soup& s)
{
  std::vector<iREAL> x = s.x, y = s.y, z = s.z;
  return new DeltaMesh(x, y, z);
}

static DeltaObject soupObject(const Soup& s, const Point3& centre, int id,
                              bool obstacle, iREAL epsilon,
                              const Point3& linear = {{0, 0, 0}})
{
  std::array<iREAL, 3> c = {{centre[0], centre[1], centre[2]}};
  std::array<iREAL, 3> v = {{linear[0], linear[1], linear[2]}};
  std::array<iREAL, 3> zero = {{0, 0, 0}};
  return DeltaObject("mesh", id, meshFromSoup(s), c,
                     delta::geometry::material::MaterialType::WOOD,
                     obstacle, true, true, epsilon, v, zero);
}

static DeltaObject sphereObject(int id, const Point3& centre, iREAL radius,
                                iREAL epsilon,
                                const Point3& linear = {{0, 0, 0}})
{
  std::array<iREAL, 3> c = {{centre[0], centre[1], centre[2]}};
  std::array<iREAL, 3> v = {{linear[0], linear[1], linear[2]}};
  std::array<iREAL, 3> zero = {{0, 0, 0}};
  DeltaObject o("sphere", radius, id, c,
                delta::geometry::material::MaterialType::WOOD,
                false, true, true, epsilon, v, zero);
  const iREAL mass = 1000.0 * (4.0 / 3.0) * 3.14159265358979323846 *
                     radius * radius * radius;
  o.setMass(mass);
  return o;
}

static delta::core::data::Meta::Simulation engineMeta(CollisionModel model,
                                                      iREAL dt)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = model;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = false;
  meta.gravityVector = {{0, 0, 0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

static ConvexBody soupBody(delta::core::data::ParticleRecord& r)
{
  return makeConvexBodyFromTriangles(
      r._xCoordinates.data(), r._yCoordinates.data(),
      r._zCoordinates.data(), r.getNumberOfTriangles());
}

typedef std::set<std::pair<int, int> > PairSet;
static PairSet pairSet(const std::vector<std::pair<int, int> >& pairs)
{
  return PairSet(pairs.begin(), pairs.end());
}

static iREAL normalLength(const iREAL n[3])
{
  return std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
}

/* ---- 1. convex cache refresh across steps and same-pose vertex edits ---- */
static void testConvexRefreshMultiStep()
{
  const iREAL eps = 0.002;
  const Soup cube = makeCubeSoup(0.5);
  std::vector<DeltaObject> bodies;
  bodies.push_back(soupObject(cube, Point3{{0.0, 0.0, 0.0}}, 1, false, eps));
  bodies.push_back(soupObject(cube, Point3{{0.8, 0.0, 0.0}}, 2, false, eps));
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};

  delta::core::Engine engine(
      bodies, boundary, engineMeta(CollisionModel::Convex, 1e-4));
  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();

  for (int step = 0; step < 4; ++step)
  {
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);

    const ConvexContact oracle = convexContact(soupBody(recs[0]), soupBody(recs[1]));
    CHECK(oracle.intersecting);

    const iREAL x0Before = recs[0]._centre[0];
    const iREAL x1Before = recs[1]._centre[0];
    engine.deriveForces();
    const iREAL expected =
        delta::contact::forces::params().spring * oracle.depth;
    CHECK_NEAR(engine.getMaxForceMagnitude(), expected, 1e-3 * expected);
    engine.updatePosition();
    /* Bodies moved apart, so the next pass sees a different pose. */
    CHECK(recs[0]._centre[0] < x0Before);
    CHECK(recs[1]._centre[0] > x1Before);
  }

  /* Same-pose vertex edit: a stale classification/cached body would keep
   * reporting the old overlap after the second cube is moved in place. */
  const Soup cubeCopy = makeCubeSoup(0.5);
  std::vector<DeltaObject> editBodies;
  editBodies.push_back(soupObject(cubeCopy, Point3{{0, 0, 0}}, 3, false, eps));
  editBodies.push_back(soupObject(cubeCopy, Point3{{0.8, 0, 0}}, 4, false, eps));
  delta::core::Engine editEngine(
      editBodies, boundary, engineMeta(CollisionModel::Convex, 1e-4));
  editEngine.contactDetection();
  CHECK(editEngine.getContactPairs().size() == 1u);

  delta::core::data::ParticleRecord& moved =
      editEngine.getParticleRecords()[1];
  for (std::size_t i = 0; i < moved._xCoordinates.size(); ++i)
  {
    moved._xCoordinates[i] += 10.0;
    moved._yCoordinates[i] += 10.0;
    moved._zCoordinates[i] += 10.0;
  }
  /* Centre/halo unchanged, so the pair is still a broad-phase candidate; the
   * narrow phase must notice the same-pose vertex edit and drop the contact. */
  editEngine.contactDetection();
  CHECK(editEngine.getContactPairs().empty());
  std::printf("convex_engine: multi-step convex refresh and same-pose edit\n");
}

/* ---- 2. overlapping raw non-convex pair: queryPairs count/normal/dupes ---- */
static void testNonConvexRawOverlapPair()
{
  const iREAL eps = 0.01;
  const Soup horizontal = makeQuadSoup(0.5, 0.0);
  const Soup vertical = makeVerticalQuadSoup(0.5, 0.0);
  std::vector<DeltaObject> bodies;
  bodies.push_back(soupObject(horizontal, Point3{{0, 0, 0}}, 10, false, eps));
  bodies.push_back(soupObject(vertical, Point3{{0, 0, 0}}, 11, false, eps));
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};

  /* The two quads each have two triangles; every AABB overlaps its partner. */
  TriBvh bvhA, bvhB;
  bvhA.build(horizontal.x.data(), horizontal.y.data(), horizontal.z.data(),
             horizontal.triangles());
  bvhB.build(vertical.x.data(), vertical.y.data(), vertical.z.data(),
             vertical.triangles());
  std::vector<TriPair> pairs;
  bvhA.queryPairs(bvhB, pairs);
  CHECK(pairs.size() == 4u);
  std::sort(pairs.begin(), pairs.end(), [](const TriPair& a, const TriPair& b) {
    if (a.triangleA != b.triangleA) return a.triangleA < b.triangleA;
    return a.triangleB < b.triangleB;
  });
  pairs.erase(std::unique(pairs.begin(), pairs.end(), [](const TriPair& a, const TriPair& b) {
    return a.triangleA == b.triangleA && a.triangleB == b.triangleB;
  }), pairs.end());
  CHECK(pairs.size() == 4u);
  for (std::size_t p = 0; p < pairs.size(); ++p)
  {
    const int ba = 3 * pairs[p].triangleA;
    const int bb = 3 * pairs[p].triangleB;
    iREAL xPA, yPA, zPA, xPB, yPB, zPB;
    bfSolver(horizontal.x.data() + ba, horizontal.y.data() + ba,
             horizontal.z.data() + ba, vertical.x.data() + bb,
             vertical.y.data() + bb, vertical.z.data() + bb,
             xPA, yPA, zPA, xPB, yPB, zPB);
    const iREAL dx = xPB - xPA, dy = yPB - yPA, dz = zPB - zPA;
    const iREAL d = std::sqrt(dx * dx + dy * dy + dz * dz);
    contactpoint cp(xPA, yPA, zPA, eps, 10, xPB, yPB, zPB, eps, 11, false);
    hardenNormal(cp, horizontal.x.data() + ba, horizontal.y.data() + ba,
                 horizontal.z.data() + ba, vertical.x.data() + bb,
                 vertical.y.data() + bb, vertical.z.data() + bb, d);
    CHECK_NEAR(normalLength(cp.normal), 1.0, 1e-9);
  }

  /* Compare the convex model's non-convex BVH path with the brute-force model
   * (full triangle scan) on a closed concave mesh pair: same pair, same force
   * and same velocities, so the triangle-pair set has no duplicate or missing
   * contacts. The open quads above have no useful inertia for deriveForces. */
  const Soup notch = makeNotchedCubeSoup();
  const Soup notchB = translatedSoup(notch, 1.4, 0.0, 0.0);
  std::vector<DeltaObject> notchBodies;
  notchBodies.push_back(soupObject(notch, Point3{{0, 0, 0}}, 20, false, eps));
  notchBodies.push_back(soupObject(notchB, Point3{{1.4, 0, 0}}, 21, false, eps));
  delta::core::Engine bvhEngine(
      notchBodies, boundary, engineMeta(CollisionModel::Convex, 1e-5));
  bvhEngine.contactDetection();
  CHECK(bvhEngine.getContactPairs().size() == 1u);
  bvhEngine.deriveForces();
  const iREAL bvhMax = bvhEngine.getMaxForceMagnitude();
  const std::vector<delta::core::data::ParticleRecord> bvhRecs =
      bvhEngine.getParticleRecords();

  delta::core::Engine fullEngine(
      notchBodies, boundary, engineMeta(CollisionModel::BruteForce, 1e-5));
  fullEngine.contactDetection();
  CHECK(pairSet(fullEngine.getContactPairs()) ==
        pairSet(bvhEngine.getContactPairs()));
  fullEngine.deriveForces();
  CHECK(std::isfinite(bvhMax));
  CHECK_NEAR(bvhMax, fullEngine.getMaxForceMagnitude(),
             1e-9 * std::max<iREAL>(1.0, bvhMax));
  for (int p = 0; p < 2; ++p)
    for (int d = 0; d < 3; ++d)
      CHECK_NEAR(bvhRecs[p]._linearVelocity[d],
                 fullEngine.getParticleRecords()[p]._linearVelocity[d],
                 1e-9 * std::max<iREAL>(1.0,
                   std::fabs(bvhRecs[p]._linearVelocity[d])));

  std::printf("convex_engine: overlapping raw non-convex pair (4 unique pairs)\n");
}

/* ---- 3. multi-obstacle BVH filtering and brute-force equivalence -------- */
static void testMultiObstacleFiltering()
{
  const iREAL eps = 0.002;
  const iREAL radius = 0.03;
  const Soup floorA = makeQuadSoup(1.0, 0.0);
  const Soup floorB = translatedSoup(floorA, 6.0, 0.0, 0.0);

  std::vector<DeltaObject> bodies;
  bodies.push_back(soupObject(floorA, Point3{{0.0, 0.0, 0.0}}, 100, true, eps));
  bodies.push_back(soupObject(floorB, Point3{{6.0, 0.0, 0.0}}, 101, true, eps));
  bodies.push_back(sphereObject(2, Point3{{0.0, 0.0, radius - 0.001}},
                                radius, eps));
  bodies.push_back(sphereObject(3, Point3{{6.0, 0.0, radius - 0.001}},
                                radius, eps));
  const std::array<iREAL, 6> boundary = {{-20, -20, -20, 20, 20, 20}};

  delta::core::Engine engine(
      bodies, boundary, engineMeta(CollisionModel::Sphere, 1e-5));
  engine.contactDetection();
  const PairSet pairs = pairSet(engine.getContactPairs());
  CHECK(pairs.size() == 2u);
  CHECK(pairs.count(std::pair<int, int>(2, 100)) == 1);
  CHECK(pairs.count(std::pair<int, int>(3, 101)) == 1);
  /* No cross-obstacle leakage. */
  CHECK(pairs.count(std::pair<int, int>(2, 101)) == 0);
  CHECK(pairs.count(std::pair<int, int>(3, 100)) == 0);

  /* Full-mesh scan oracle: the obstacle BVH's filtered triangle subsequence is
   * in ascending triangle order, so the contacts and forces must match the
   * unfiltered sphereWithBarrierBA scan exactly. */
  std::vector<delta::core::data::ParticleRecord> initialRecs =
      engine.getParticleRecords();
  engine.deriveForces();
  const iREAL cachedMax = engine.getMaxForceMagnitude();
  std::vector<delta::core::data::ParticleRecord> cachedRecs =
      engine.getParticleRecords();
  CHECK(cachedRecs[2]._linearVelocity[2] > 0.0);
  CHECK(cachedRecs[3]._linearVelocity[2] > 0.0);

  for (int s = 0; s < 2; ++s)
  {
    const int si = 2 + s;
    const int oi = s;
    delta::core::data::ParticleRecord& sp = initialRecs[si];
    delta::core::data::ParticleRecord& ob = initialRecs[oi];
    std::vector<contactpoint> cps = delta::contact::detection::sphereWithBarrierBA(
        sp._centre[0], sp._centre[1], sp._centre[2], sp.getDiameter(),
        sp.getEpsilon(), sp.getIsFriction(), sp.getGlobalParticleID(),
        ob._xCoordinates.data(), ob._yCoordinates.data(), ob._zCoordinates.data(),
        ob.getNumberOfTriangles(), ob.getEpsilon(), ob.getIsFriction(),
        ob.getGlobalParticleID());
    CHECK(!cps.empty());
    /* addCollision() stores the flipped normal on the non-obstacle endpoint. */
    for (std::size_t c = 0; c < cps.size(); ++c)
      for (int d = 0; d < 3; ++d) {cps[c].normal[d] = -cps[c].normal[d];}

    iREAL posA[3] = {sp._centreOfMass[0], sp._centreOfMass[1], sp._centreOfMass[2]};
    iREAL refA[3] = {sp._refCentreOfMass[0], sp._refCentreOfMass[1], sp._refCentreOfMass[2]};
    iREAL angA[3] = {sp._angularVelocity[0], sp._angularVelocity[1], sp._angularVelocity[2]};
    iREAL refAngA[3] = {sp._refAngularVelocity[0], sp._refAngularVelocity[1], sp._refAngularVelocity[2]};
    iREAL linA[3] = {sp._linearVelocity[0], sp._linearVelocity[1], sp._linearVelocity[2]};
    iREAL posB[3] = {ob._centreOfMass[0], ob._centreOfMass[1], ob._centreOfMass[2]};
    iREAL refB[3] = {ob._refCentreOfMass[0], ob._refCentreOfMass[1], ob._refCentreOfMass[2]};
    iREAL angB[3] = {ob._angularVelocity[0], ob._angularVelocity[1], ob._angularVelocity[2]};
    iREAL refAngB[3] = {ob._refAngularVelocity[0], ob._refAngularVelocity[1], ob._refAngularVelocity[2]};
    iREAL linB[3] = {ob._linearVelocity[0], ob._linearVelocity[1], ob._linearVelocity[2]};
    std::array<iREAL, 9> invA = sp.getInverse();
    std::array<iREAL, 9> invB = ob.getInverse();
    iREAL rotA[9], rotB[9];
    for (int k = 0; k < 9; ++k) {rotA[k] = sp._orientation[k]; rotB[k] = ob._orientation[k];}
    iREAL force[3] = {0, 0, 0}, torque[3] = {0, 0, 0};
    delta::contact::forces::getContactsForces(
        cps, posA, refA, angA, refAngA, linA, sp.getMass(), invA.data(), rotA,
        (int)sp.getMaterial(), posB, refB, angB, refAngB, linB, ob.getMass(),
        invB.data(), rotB, (int)ob.getMaterial(), force, torque, true);
    const iREAL expectedVz = sp._linearVelocity[2] +
        1e-5 * force[2] / sp.getMass();
    CHECK_NEAR(cachedRecs[si]._linearVelocity[2], expectedVz,
               1e-6 * std::max<iREAL>(1.0, std::fabs(expectedVz)));
    const iREAL expectedMag = std::sqrt(force[0]*force[0] + force[1]*force[1] +
                                        force[2]*force[2]);
    CHECK_NEAR(cachedMax, expectedMag,
               1e-6 * std::max<iREAL>(1.0, expectedMag));
  }

  /* Brute-force candidate order / full scan agrees. */
  delta::core::Engine fresh(
      bodies, boundary, engineMeta(CollisionModel::Sphere, 1e-5));
  fresh.contactDetectionBruteForce();
  CHECK(pairSet(fresh.getContactPairs()) == pairs);
  fresh.deriveForces();
  CHECK_NEAR(cachedMax, fresh.getMaxForceMagnitude(),
             1e-9 * std::max<iREAL>(1.0, cachedMax));
  for (int p = 2; p < 4; ++p)
    for (int d = 0; d < 3; ++d)
      CHECK_NEAR(cachedRecs[p]._linearVelocity[d],
                 fresh.getParticleRecords()[p]._linearVelocity[d],
                 1e-9 * std::max<iREAL>(1.0,
                   std::fabs(cachedRecs[p]._linearVelocity[d])));

  std::printf("convex_engine: multi-obstacle filtering matches full scan\n");
}

/* ---- 4. mixed convex / nonconvex / sphere pairs -------------------------- */
static void testMixedPairs()
{
  const iREAL eps = 0.002;
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};

  /* Convex cube + non-convex vertical quad crossing it (mesh-mesh mixed). */
  {
    const Soup cube = makeCubeSoup(0.5);
    const Soup quad = makeVerticalQuadSoup(0.6, 0.0);
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(cube, Point3{{0, 0, 0}}, 1, false, eps));
    bodies.push_back(soupObject(quad, Point3{{0, 0, 0}}, 2, false, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Convex, 1e-5));
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    engine.deriveForces();
    CHECK(std::isfinite(engine.getMaxForceMagnitude()));
  }

  /* Convex cube + sphere (non-obstacle mesh vs sphere full scan). */
  {
    const iREAL radius = 0.05;
    const Soup cube = makeCubeSoup(0.5);
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(cube, Point3{{0, 0, 0}}, 3, false, eps));
    bodies.push_back(sphereObject(4, Point3{{0.5 + radius - 0.001, 0, 0}},
                                  radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Convex, 1e-5));
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    engine.deriveForces();
    engine.updatePosition();
    CHECK(engine.getParticleRecords()[1]._linearVelocity[0] > 0.0);
  }

  /* Non-convex quad + sphere. */
  {
    const iREAL radius = 0.03;
    const Soup quad = makeQuadSoup(1.0, 0.0);
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(quad, Point3{{0, 0, 0}}, 5, false, eps));
    bodies.push_back(sphereObject(6, Point3{{0, 0, radius - 0.001}},
                                  radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Convex, 1e-5));
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    engine.deriveForces();
    CHECK(engine.getMaxForceMagnitude() > 0.0);
  }

  /* Sphere + sphere through the convex model. */
  {
    const iREAL radius = 0.05;
    std::vector<DeltaObject> bodies;
    bodies.push_back(sphereObject(7, Point3{{0, 0, 0}}, radius, eps));
    bodies.push_back(sphereObject(8, Point3{{0.09, 0, 0}}, radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Convex, 1e-5));
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    engine.deriveForces();
    CHECK(engine.getParticleRecords()[0]._linearVelocity[0] < 0.0);
    CHECK(engine.getParticleRecords()[1]._linearVelocity[0] > 0.0);
  }

  std::printf("convex_engine: mixed convex/nonconvex/sphere pairs\n");
}

/* ---- 5. obstacle BVH fingerprint rebuild / explicit invalidation --------- */
static void testObstacleBvhRebuildAndInvalidation()
{
  const iREAL eps = 0.002;
  const iREAL radius = 0.03;
  const std::array<iREAL, 6> boundary = {{-20, -20, -20, 20, 20, 20}};

  /* (a) Same triangle count and unchanged centre: a vertex-only edit is picked
   * up only after invalidateObstacleBvh() rebuilds the index. */
  {
    Soup floor = makeQuadSoup(1.0, 0.0);
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(floor, Point3{{0, 0, 0}}, 40, true, eps));
    bodies.push_back(sphereObject(1, Point3{{0, 0, radius - 0.001}},
                                  radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Sphere, 1e-5));

    /* Move the obstacle geometry far while keeping its centre/halo at the
     * origin, then build the BVH on that first pass. */
    delta::core::data::ParticleRecord& obstacle =
        engine.getParticleRecords()[0];
    for (std::size_t i = 0; i < obstacle._zCoordinates.size(); ++i)
      obstacle._zCoordinates[i] -= 10.0;
    engine.contactDetection();  /* builds the BVH over the z=-10 floor */
    CHECK(engine.getContactPairs().empty());

    for (std::size_t i = 0; i < obstacle._zCoordinates.size(); ++i)
      obstacle._zCoordinates[i] += 10.0;
    engine.contactDetection();
    CHECK(engine.getContactPairs().empty());  /* stale index still misses */

    engine.invalidateObstacleBvh();
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    CHECK(pairSet(engine.getContactPairs()).count(std::pair<int, int>(1, 40)) == 1);
  }

  /* (b) Geometry snapshot change (triangle count) rebuilds automatically. */
  {
    Soup floor = makeQuadSoup(1.0, 0.0);
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(floor, Point3{{0, 0, 0}}, 41, true, eps));
    bodies.push_back(sphereObject(2, Point3{{0, 0, radius - 0.001}},
                                  radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Sphere, 1e-5));
    delta::core::data::ParticleRecord& obstacle =
        engine.getParticleRecords()[0];
    for (std::size_t i = 0; i < obstacle._zCoordinates.size(); ++i)
      obstacle._zCoordinates[i] -= 10.0;
    engine.contactDetection();  /* builds over the 2-triangle far floor */
    CHECK(engine.getContactPairs().empty());

    /* Replace with a 3-triangle floor at z = 0, same centre. */
    Soup floorNear = makeQuadSoup(1.0, 0.0);
    addSoupTriangle(floorNear,
                    Point3{{-1.0, -1.0, 0.0}},
                    Point3{{1.0, -1.0, 0.0}},
                    Point3{{0.0, 1.0, 0.0}});
    obstacle._xCoordinates = floorNear.x;
    obstacle._yCoordinates = floorNear.y;
    obstacle._zCoordinates = floorNear.z;
    CHECK(obstacle.getNumberOfTriangles() == 3);
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    CHECK(pairSet(engine.getContactPairs()).count(std::pair<int, int>(2, 41)) == 1);
  }

  /* (c) A metadata snapshot change (obstacle centre edit) rebuilds without an
   * explicit invalidation call. */
  {
    Soup floor = makeQuadSoup(1.0, 0.0);
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(floor, Point3{{0, 0, 0}}, 42, true, eps));
    bodies.push_back(sphereObject(3, Point3{{0, 0, radius - 0.001}},
                                  radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Sphere, 1e-5));
    delta::core::data::ParticleRecord& obstacle =
        engine.getParticleRecords()[0];
    for (std::size_t i = 0; i < obstacle._zCoordinates.size(); ++i)
      obstacle._zCoordinates[i] -= 10.0;
    engine.contactDetection();  /* BVH over the far floor */
    CHECK(engine.getContactPairs().empty());

    /* Bring the geometry back AND move the obstacle centre slightly (still a
     * broad-phase candidate): the snapshot changes, so ensureObstacleBvh()
     * rebuilds even though the triangle count is unchanged. */
    for (std::size_t i = 0; i < obstacle._zCoordinates.size(); ++i)
      obstacle._zCoordinates[i] += 10.0;
    obstacle._centre[0] += 0.1;
    engine.contactDetection();
    CHECK(engine.getContactPairs().size() == 1u);
    CHECK(pairSet(engine.getContactPairs()).count(std::pair<int, int>(3, 42)) == 1);
  }

  std::printf("convex_engine: obstacle BVH fingerprint rebuild and invalidation\n");
}

/* ---- 6. seam double-contact guard for pieces sharing a body ID ----------
 * Convex decomposition emits multiple convex mesh pieces that belong to one
 * rigid body and therefore share its global body ID. Contacts between those
 * pieces are internal seams, not external contacts. */
static void testSeamGuardSameBodyId()
{
  const iREAL eps = 0.002;
  const Soup cube = makeCubeSoup(0.5);
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};

  const CollisionModel models[2] = {CollisionModel::Convex,
                                    CollisionModel::BruteForce};
  for (int m = 0; m < 2; ++m)
  {
    /* Two overlapping convex pieces sharing body ID 7. */
    std::vector<DeltaObject> bodies;
    bodies.push_back(soupObject(cube, Point3{{0.0, 0.0, 0.0}}, 7, false, eps));
    bodies.push_back(soupObject(cube, Point3{{0.8, 0.0, 0.0}}, 7, false, eps));
    delta::core::Engine sameId(
        bodies, boundary, engineMeta(models[m], 1e-4));
    sameId.contactDetection();
    CHECK(sameId.getContactPairs().empty());
    CHECK(sameId.getState().getCollisions() == 0);
    sameId.deriveForces();
    CHECK(sameId.getMaxForceMagnitude() == 0.0);

    /* Same geometry with distinct body IDs is a real contact. */
    std::vector<DeltaObject> distinct;
    distinct.push_back(soupObject(cube, Point3{{0.0, 0.0, 0.0}}, 7, false, eps));
    distinct.push_back(soupObject(cube, Point3{{0.8, 0.0, 0.0}}, 8, false, eps));
    delta::core::Engine differentId(
        distinct, boundary, engineMeta(models[m], 1e-4));
    differentId.contactDetection();
    CHECK(differentId.getContactPairs().size() == 1u);
    CHECK(pairSet(differentId.getContactPairs()).count(
              std::pair<int, int>(7, 8)) == 1);

    /* Global ID 0 is the unassigned default, not a shared body identity:
     * distinct default-ID mesh bodies must still collide normally. */
    std::vector<DeltaObject> unassigned;
    unassigned.push_back(soupObject(cube, Point3{{0.0, 0.0, 0.0}}, 0, false, eps));
    unassigned.push_back(soupObject(cube, Point3{{0.8, 0.0, 0.0}}, 0, false, eps));
    delta::core::Engine defaultIds(
        unassigned, boundary, engineMeta(models[m], 1e-4));
    defaultIds.contactDetection();
    CHECK(defaultIds.getContactPairs().size() == 1u);
    CHECK(defaultIds.getState().getCollisions() == 1);
  }
  std::printf("convex_engine: same-ID mesh piece seam guard suppresses "
              "self-contact (Convex and BruteForce)\n");
}

/* ---- 7. partner identity uses local index as well as global ID ---------
 * Duplicate global IDs are legitimate: default-ID bodies all use 0, and convex
 * decomposition pieces share their body ID. Collision entries must therefore
 * match on both global ID and local particle index. */
static void testSharedIdPartnerMatching()
{
  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  const iREAL eps = 0.002;

  /* One body (id 10) contacting two peers that share id 0. */
  {
    const iREAL radius = 0.05;
    const iREAL spacing = 1.9 * (radius + eps);
    std::vector<DeltaObject> bodies;
    bodies.push_back(sphereObject(10, Point3{{0.0, 0.0, 0.0}}, radius, eps));
    bodies.push_back(sphereObject(0, Point3{{-spacing, 0.0, 0.0}}, radius, eps));
    bodies.push_back(sphereObject(0, Point3{{spacing, 0.0, 0.0}}, radius, eps));
    delta::core::Engine engine(
        bodies, boundary, engineMeta(CollisionModel::Sphere, 1e-5));
    engine.contactDetection();
    const std::vector<std::vector<delta::core::data::Meta::Collisions> >& act =
        engine.getActiveCollisions();
    CHECK(act.size() == 3u);
    CHECK(act[0].size() == 2u);   /* body 10 -> both id-0 peers */
    CHECK(act[1].size() == 1u);
    CHECK(act[2].size() == 1u);
    std::set<int> peerLocals;
    for (std::size_t c = 0; c < act[0].size(); ++c)
    {
      CHECK(act[0][c]._partner.globalParticleID == 0);
      peerLocals.insert(act[0][c]._partner.localParticleIndex);
    }
    CHECK(peerLocals == std::set<int>({1, 2}));
    CHECK(act[1][0]._partner.globalParticleID == 10);
    CHECK(act[1][0]._partner.localParticleIndex == 0);
    CHECK(act[2][0]._partner.globalParticleID == 10);
    CHECK(act[2][0]._partner.localParticleIndex == 0);
    CHECK(engine.getState().getCollisions() == 2);
    engine.deriveForces();
    const std::vector<delta::core::data::ParticleRecord>& recs =
        engine.getParticleRecords();
    for (std::size_t i = 0; i < recs.size(); ++i)
      for (int d = 0; d < 3; ++d)
        CHECK(std::isfinite(recs[i]._linearVelocity[d]));
  }

  /* Two overlapping convex/mesh pieces sharing body ID 7 both contact one
   * external floor body ID 8; their internal seam is suppressed but the two
   * external collisions stay distinct entries keyed by local index. */
  {
    const Soup cube = makeCubeSoup(0.5);
    const Soup floor = makeQuadSoup(2.0, 0.0);
    const CollisionModel models[2] = {CollisionModel::Convex,
                                      CollisionModel::BruteForce};
    for (int m = 0; m < 2; ++m)
    {
      const iREAL z = 0.5 - 0.001;   /* bottom face just overlaps the floor */
      std::vector<DeltaObject> bodies;
      bodies.push_back(soupObject(cube, Point3{{-0.4, 0.0, z}}, 7, false, eps));
      bodies.push_back(soupObject(cube, Point3{{0.4, 0.0, z}}, 7, false, eps));
      bodies.push_back(soupObject(floor, Point3{{0.0, 0.0, 0.0}}, 8, false, eps));
      delta::core::Engine engine(
          bodies, boundary, engineMeta(models[m], 1e-4));
      engine.contactDetection();
      const std::vector<std::vector<delta::core::data::Meta::Collisions> >& act =
          engine.getActiveCollisions();
      CHECK(act.size() == 3u);
      CHECK(act[0].size() == 1u);   /* piece 0 -> external body */
      CHECK(act[1].size() == 1u);   /* piece 1 -> external body */
      CHECK(act[2].size() == 2u);   /* external body -> both pieces */
      CHECK(act[0][0]._partner.globalParticleID == 8);
      CHECK(act[0][0]._partner.localParticleIndex == 2);
      CHECK(act[1][0]._partner.globalParticleID == 8);
      CHECK(act[1][0]._partner.localParticleIndex == 2);
      std::set<int> pieceLocals;
      for (std::size_t c = 0; c < act[2].size(); ++c)
      {
        CHECK(act[2][c]._partner.globalParticleID == 7);
        pieceLocals.insert(act[2][c]._partner.localParticleIndex);
      }
      CHECK(pieceLocals == std::set<int>({0, 1}));
      CHECK(engine.getState().getCollisions() == 2);
      engine.deriveForces();
    }
  }
  std::printf("convex_engine: shared-global-ID partners match by local index\n");
}

}  // namespace

int main()
{
  testConvexRefreshMultiStep();
  testNonConvexRawOverlapPair();
  testMultiObstacleFiltering();
  testMixedPairs();
  testObstacleBvhRebuildAndInvalidation();
  testSeamGuardSameBodyId();
  testSharedIdPartnerMatching();
  std::printf("convex_engine_test: all checks passed\n");
  return 0;
}
