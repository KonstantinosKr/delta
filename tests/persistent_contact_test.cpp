/*
 * Phase 2 persistent contact cache and static friction tests.
 *
 * One executable, four ctest cases selected by argv[1]:
 *   slope_stick_slip   block on a slope sticks below static mu and slides above
 *   no_history_leak    cached tangential/normal history is dropped on separation
 *                      and broadphase rebuild, and never carried into recontact
 *   parallel_determinism 1 vs N OpenMP threads give bit-identical results with
 *                      persistent contact history active
 *   legacy_law         legacy velocity-damping law is selectable and reproduces
 *                      the old instantaneous Coulomb damping
 *
 * CHECK() rather than assert() because Release builds define -DNDEBUG.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "core/BodySpec.h"
#include "core/ContactParams.h"
#include "core/Parallel.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/contact/contactpoint.h"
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
using delta::core::data::Meta::CollisionModel;
using DeltaObject = delta::world::structure::Object;
using DeltaMesh = delta::geometry::mesh::Mesh;

namespace {

DeltaMesh* makeBoxMesh(iREAL hx, iREAL hy, iREAL hz, iREAL angleY = 0.0)
{
  const iREAL c = std::cos(angleY), s = std::sin(angleY);
  const iREAL raw[8][3] = {{-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz},
                           {-hx, hy, -hz}, {-hx, -hy, hz},  {hx, -hy, hz},
                           {hx, hy, hz},    {-hx, hy, hz}};
  iREAL v[8][3];
  for (int i = 0; i < 8; ++i)
  {
    v[i][0] = c * raw[i][0] + s * raw[i][2];
    v[i][1] = raw[i][1];
    v[i][2] = -s * raw[i][0] + c * raw[i][2];
  }
  const int quads[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4},
                           {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
  std::vector<iREAL> xs, ys, zs;
  for (int q = 0; q < 6; ++q)
  {
    const int* f = quads[q];
    const int tri[2][3] = {{f[0], f[1], f[2]}, {f[0], f[2], f[3]}};
    for (int t = 0; t < 2; ++t)
      for (int k = 0; k < 3; ++k)
      {
        xs.push_back(v[tri[t][k]][0]);
        ys.push_back(v[tri[t][k]][1]);
        zs.push_back(v[tri[t][k]][2]);
      }
  }
  return new DeltaMesh(xs, ys, zs);
}

DeltaObject meshBody(DeltaMesh* mesh, const std::array<iREAL, 3>& centre,
                     int id, bool obstacle, iREAL eps, iREAL density)
{
  delta::core::BodySpec spec =
      delta::core::BodySpec::withMesh(mesh, centre).id(id).epsilon(eps).density(density);
  if (obstacle) spec.obstacle();
  return spec.build();
}

void setThreads(int n)
{
#if DELTA_OMP
  omp_set_num_threads(n);
#else
  (void)n;
#endif
}

delta::core::data::Meta::Simulation metaFor(CollisionModel model, iREAL dt,
                                            const std::array<iREAL, 3>& gravity)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = model;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = true;
  meta.gravityVector = gravity;
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

/* A block resting on an inclined box floor. Local box meshes are rotated about
 * y by theta so their +z face normal becomes n = (sin theta, 0, cos theta). */
struct SlopeResult
{
  iREAL downhillDisplacement = 0.0;
  iREAL finalDownhillSpeed = 0.0;
};

SlopeResult runSlope(iREAL theta, iREAL mu, int steps)
{
  const iREAL c = std::cos(theta), s = std::sin(theta);
  const std::array<iREAL, 3> n = {{s, 0.0, c}};
  const std::array<iREAL, 3> downhill = {{c, 0.0, -s}};
  const iREAL eps = 0.005;
  const iREAL floorHalfThick = 0.1;

  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 2.0e5;
  p.dashpot = 0.5;
  p.friction = mu;
  p.frictionLaw = delta::core::ContactLaw::PersistentTangentialSpring;
  delta::contact::forces::setParams(p);

  std::vector<DeltaObject> bodies;
  bodies.push_back(meshBody(makeBoxMesh(2.0, 2.0, floorHalfThick, theta),
                            {{0.0, 0.0, 0.0}}, 1, true, eps, 10.0));
  const iREAL blockHalf = 0.15;
  const iREAL overlap = 0.001;
  const iREAL offset = floorHalfThick + blockHalf - overlap;
  const std::array<iREAL, 3> blockCentre = {{n[0] * offset, n[1] * offset,
                                             n[2] * offset}};
  DeltaObject block = meshBody(makeBoxMesh(blockHalf, blockHalf, blockHalf, theta),
                               blockCentre, 2, false, eps, 1000.0);
  /* Isolate translational static friction: the flat penalty manifold gives
   * every clipped face point the same normal force, so a real cube would also
   * rock under the friction torque. A translation-only block pins the stick /
   * slip threshold without that unrelated rotational degree of freedom. */
  iREAL zeroInverse[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
  block.setInverse(zeroInverse);
  bodies.push_back(block);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  const iREAL dt = 2e-4;
  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Convex, dt, {{0.0, 0.0, -10.0}}));

  const std::array<iREAL, 3> start = blockCentre;
  for (int i = 0; i < steps; ++i) engine.iterate();
  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  const std::array<iREAL, 3>& pos = recs[1]._centre;
  SlopeResult out;
  out.downhillDisplacement = (pos[0] - start[0]) * downhill[0] +
                             (pos[1] - start[1]) * downhill[1] +
                             (pos[2] - start[2]) * downhill[2];
  out.finalDownhillSpeed = recs[1]._linearVelocity[0] * downhill[0] +
                           recs[1]._linearVelocity[1] * downhill[1] +
                           recs[1]._linearVelocity[2] * downhill[2];
  delta::contact::forces::setParams(saved);
  return out;
}

void testSlope()
{
  /* mu = 0.5 -> static threshold atan(0.5) = 26.57 deg. */
  const iREAL mu = 0.5;
  const SlopeResult stick = runSlope(18.0 * 3.14159265358979323846 / 180.0, mu, 1000);
  const SlopeResult slide = runSlope(35.0 * 3.14159265358979323846 / 180.0, mu, 1000);
  std::printf("slope: stick d=%.6g v=%.3g; slide d=%.6g v=%.3g\n",
              stick.downhillDisplacement, stick.finalDownhillSpeed,
              slide.downhillDisplacement, slide.finalDownhillSpeed);
  /* Below static mu: the tangential spring holds the block near its start;
   * the small equilibrium spring stretch (~mg sin(theta)/k_t) is expected. */
  CHECK(std::fabs(stick.downhillDisplacement) < 0.006);
  CHECK(std::fabs(stick.finalDownhillSpeed) < 0.02);
  /* Above static mu: the Coulomb cap is exceeded and the block slides. */
  CHECK(slide.downhillDisplacement > 0.02);
  CHECK(slide.finalDownhillSpeed > 0.05);
}

contactpoint firstContact(delta::core::Engine& engine, int localBody, int partnerId)
{
  contactpoint out;
  const std::vector<std::vector<delta::core::data::Meta::Collisions> >& act =
      engine.getActiveCollisions();
  if (localBody < 0 || localBody >= (int)act.size()) return out;
  for (std::size_t c = 0; c < act[localBody].size(); ++c)
  {
    if (act[localBody][c]._partner.globalParticleID != partnerId) continue;
    if (!act[localBody][c]._contactPoints.empty())
      return act[localBody][c]._contactPoints[0];
  }
  return out;
}

void testNoHistoryLeak()
{
  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 2.0e5;
  p.dashpot = 0.5;
  p.friction = 0.5;
  p.frictionLaw = delta::core::ContactLaw::PersistentTangentialSpring;
  delta::contact::forces::setParams(p);

  const iREAL radius = 0.05;
  const iREAL eps = 0.005;
  std::vector<DeltaObject> bodies;
  bodies.push_back(meshBody(makeBoxMesh(2.0, 2.0, 0.1, 0.0),
                            {{0.0, 0.0, -0.1}}, 10, true, eps, 10.0));
  DeltaObject sphere("sphere", radius, 11, {{0.0, 0.0, radius - 0.001}},
                     delta::geometry::material::MaterialType::WOOD,
                     false, true, true, eps, {{1.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  sphere.setMass(1.0);
  bodies.push_back(sphere);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Convex, 1e-4, {{0.0, 0.0, -10.0}}));

  for (int step = 0; step < 4; ++step) engine.iterate();
  CHECK(engine.getContactCacheSize() > 0u);
  const contactpoint before = firstContact(engine, 1, 10);
  CHECK(before.persistent.active);
  CHECK(std::sqrt(before.persistent.xi[0] * before.persistent.xi[0] +
                  before.persistent.xi[1] * before.persistent.xi[1]) > 1e-9);
  CHECK(before.persistent.normalForce > 0.0);

  /* Trigger a broadphase rebuild by teleporting the sphere away; no contact
   * survives, so the cached history must be pruned completely. */
  const int rebuildsBefore = engine.getBroadphaseRebuildCount();
  auto& recs = engine.getParticleRecords();
  recs[1]._centre = {{5.0, 5.0, 5.0}};
  recs[1]._centreOfMass = {{5.0, 5.0, 5.0}};
  recs[1]._linearVelocity = {{0.0, 0.0, 0.0}};
  recs[1]._angularVelocity = {{0.0, 0.0, 0.0}};
  recs[1]._refAngularVelocity = {{0.0, 0.0, 0.0}};
  engine.iterate();
  CHECK(engine.getBroadphaseRebuildCount() > rebuildsBefore);
  CHECK(engine.getContactCacheSize() == 0u);
  CHECK(engine.getActiveCollisions()[1].empty());

  /* Recontact at the original feature with zero tangential velocity: the new
   * contact must start with zero xi and zero normal-force history. */
  recs[1]._centre = {{0.0, 0.0, radius - 0.001}};
  recs[1]._centreOfMass = {{0.0, 0.0, radius - 0.001}};
  recs[1]._linearVelocity = {{0.0, 0.0, 0.0}};
  recs[1]._angularVelocity = {{0.0, 0.0, 0.0}};
  recs[1]._refAngularVelocity = {{0.0, 0.0, 0.0}};
  engine.iterate();
  CHECK(engine.getContactCacheSize() > 0u);
  const contactpoint after = firstContact(engine, 1, 10);
  CHECK(after.persistent.active);
  CHECK_NEAR(after.persistent.xi[0], 0.0, 1e-15);
  CHECK_NEAR(after.persistent.xi[1], 0.0, 1e-15);
  CHECK(after.persistent.normalForce > 0.0);
  CHECK_NEAR(after.persistent.previousNormalForce, 0.0, 1e-15);

  /* Explicit cache clear also drops everything. */
  engine.clearContactCache();
  CHECK(engine.getContactCacheSize() == 0u);

  delta::contact::forces::setParams(saved);
  std::printf("no_history_leak OK: history pruned across rebuild/recontact\n");
}

std::vector<DeltaObject> makeParallelScene(iREAL radius, iREAL eps)
{
  std::vector<DeltaObject> bodies;
  bodies.push_back(meshBody(makeBoxMesh(2.0, 2.0, 0.1, 0.0),
                            {{0.0, 0.0, -0.1}}, 1, true, eps, 10.0));
  const int side = 8;
  const iREAL spacing = 1.9 * (radius + eps);
  const iREAL mass = 1000.0 * (4.0 / 3.0) * 3.14159265358979323846 *
                     radius * radius * radius;
  int id = 2;
  for (int i = 0; i < side; ++i)
    for (int j = 0; j < side; ++j)
      for (int k = 0; k < side; ++k)
      {
        DeltaObject o("sphere", radius, id++,
                      {{0.1 + spacing * i, 0.1 + spacing * j,
                        radius - 0.001 + spacing * k}},
                      delta::geometry::material::MaterialType::WOOD,
                      false, true, true, eps, {{0.5, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
        o.setMass(mass);
        bodies.push_back(o);
      }
  return bodies;
}

struct ParallelOutcome
{
  std::vector<std::array<iREAL, 3> > centre;
  std::vector<std::array<iREAL, 3> > velocity;
  std::vector<std::pair<int, int> > pairs;
  std::size_t cacheSize = 0;
};

ParallelOutcome runParallelScene(int threads, int steps)
{
  setThreads(threads);
  const iREAL radius = 0.03;
  const iREAL eps = 0.002;
  std::vector<DeltaObject> bodies = makeParallelScene(radius, eps);
  delta::core::Engine engine(
      bodies, {{-2, -2, -2, 3, 3, 3}},
      metaFor(CollisionModel::Sphere, 1e-5, {{0.0, 0.0, -10.0}}));
  for (int i = 0; i < steps; ++i) engine.iterate();
  ParallelOutcome out;
  out.pairs = engine.getContactPairs();
  out.cacheSize = engine.getContactCacheSize();
  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  for (std::size_t i = 0; i < recs.size(); ++i)
  {
    if (recs[i].getIsObstacle()) continue;
    out.centre.push_back(recs[i]._centre);
    out.velocity.push_back(recs[i]._linearVelocity);
  }
  return out;
}

void testParallelDeterminism()
{
  const int threads = std::max(1, delta::core::parallel::threads());
  const ParallelOutcome one = runParallelScene(1, 5);
  const ParallelOutcome many = runParallelScene(threads, 5);
  CHECK(one.centre.size() >= (std::size_t)delta::core::parallel::kForkJoinGrain);
  CHECK(one.pairs.size() > (std::size_t)delta::core::parallel::kForkJoinGrainPairs);
  CHECK(one.cacheSize > 0u);
  CHECK(one.cacheSize == many.cacheSize);
  CHECK(one.pairs == many.pairs);
  CHECK(one.centre.size() == many.centre.size());
  for (std::size_t p = 0; p < one.centre.size(); ++p)
    for (int d = 0; d < 3; ++d)
    {
      CHECK(one.centre[p][d] == many.centre[p][d]);
      CHECK(one.velocity[p][d] == many.velocity[p][d]);
    }
  std::printf("parallel_determinism OK: %zu contacts, %zu bodies bit-identical at 1/%d threads\n",
              one.cacheSize, one.centre.size(), threads);
}

void testSharedGlobalIds()
{
  /* Default-unassigned bodies all carry global ID 0. Distinct local pairs must
   * keep separate cache keys and entries, otherwise history can bleed between
   * unrelated contacts. */
  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 2.0e5;
  p.dashpot = 0.5;
  p.friction = 0.5;
  p.frictionLaw = delta::core::ContactLaw::PersistentTangentialSpring;
  delta::contact::forces::setParams(p);

  const iREAL radius = 0.05;
  const iREAL eps = 0.005;
  const iREAL spacing = 1.95 * radius;
  std::vector<DeltaObject> bodies;
  for (int pair = 0; pair < 2; ++pair)
  {
    for (int side = 0; side < 2; ++side)
    {
      const iREAL x = pair * 1.0 + side * spacing;
      DeltaObject o = delta::core::BodySpec::sphere(
                          {{x, 0.0, 0.0}}, radius)
                          .epsilon(eps)
                          .density(1000.0)
                          .velocity({{0.0, 0.2, 0.0}})
                          .build();
      CHECK(o.getGlobalParticleId() == 0);
      bodies.push_back(o);
    }
  }
  delta::core::Engine engine(
      bodies, {{-1, -1, -1, 3, 1, 1}},
      metaFor(CollisionModel::Sphere, 1e-4, {{0.0, 0.0, 0.0}}));
  for (int step = 0; step < 3; ++step) engine.iterate();

  const auto& entries = engine.getContactCache().entries();
  CHECK(!entries.empty());
  std::set<std::pair<int, int> > pairs;
  for (auto it = entries.begin(); it != entries.end(); ++it)
  {
    const auto& key = it->first;
    CHECK(key.bodyLow == 0 && key.bodyHigh == 0);
    CHECK(key.localLow >= 0 && key.localLow < key.localHigh);
    pairs.insert(std::make_pair(key.localLow, key.localHigh));
    for (std::size_t i = 0; i < it->second.size(); ++i)
    {
      CHECK(it->second[i].localLow == key.localLow);
      CHECK(it->second[i].localHigh == key.localHigh);
    }
  }
  CHECK(pairs.size() >= 2u);
  CHECK(engine.getContactCacheSize() > 0u);

  delta::contact::forces::setParams(saved);
  std::printf("shared_global_ids OK: %zu distinct local pairs cached under gid 0\n",
              pairs.size());
}

void testLegacyLaw()
{
  const delta::core::ContactParams saved = delta::contact::forces::params();
  const iREAL radius = 0.05;
  const iREAL eps = 0.005;
  const iREAL mass = 1.0;

  auto runPair = [&](delta::core::ContactLaw law, std::array<iREAL, 3>& vA,
                     std::array<iREAL, 3>& vB)
  {
    delta::core::ContactParams p;
    p.spring = 1000.0;
    p.dashpot = 0.0;
    p.friction = 0.5;
    p.frictionLaw = law;
    delta::contact::forces::setParams(p);

    std::vector<DeltaObject> bodies;
    DeltaObject a("sphere", radius, 1, {{0.0, 0.0, 0.0}},
                  delta::geometry::material::MaterialType::WOOD,
                  false, true, true, eps, {{0.0, 1.0, 0.0}}, {{0.0, 0.0, 0.0}});
    DeltaObject b("sphere", radius, 2, {{2.0 * radius - 0.01, 0.0, 0.0}},
                  delta::geometry::material::MaterialType::WOOD,
                  false, true, true, eps, {{0.0, 0.5, 0.0}}, {{0.0, 0.0, 0.0}});
    a.setMass(mass);
    b.setMass(mass);
    bodies.push_back(a);
    bodies.push_back(b);
    const iREAL dt = 1e-4;
    delta::core::Engine engine(
        bodies, {{-1, -1, -1, 2, 2, 2}},
        metaFor(CollisionModel::Sphere, dt, {{0.0, 0.0, 0.0}}));
    engine.contactDetection();
    engine.deriveForces();
    auto& recs = engine.getParticleRecords();
    vA = recs[0]._linearVelocity;
    vB = recs[1]._linearVelocity;
  };

  std::array<iREAL, 3> vLegacyA, vLegacyB;
  runPair(delta::core::ContactLaw::LegacyVelocityDamping, vLegacyA, vLegacyB);

  /* Old law: fn = 1000*0.01 = 10, tangential slip = 0.5, mu = 0.5,
   * raw friction on A = mu*slip*fn = 2.5 (below cap 5). */
  const iREAL dt = 1e-4;
  const iREAL fn = 10.0;
  CHECK_NEAR(vLegacyA[0], -fn * dt / mass, 1e-9);       /* normal push */
  CHECK_NEAR(vLegacyA[1], 1.0 - 0.5 * 0.5 * fn * dt / mass, 1e-9);
  CHECK_NEAR(vLegacyB[0], fn * dt / mass, 1e-9);
  CHECK_NEAR(vLegacyB[1], 0.5 + 0.5 * 0.5 * fn * dt / mass, 1e-9);

  std::array<iREAL, 3> vPersistA, vPersistB;
  runPair(delta::core::ContactLaw::PersistentTangentialSpring,
          vPersistA, vPersistB);

  /* Persistent spring: first step xi = slip*dt, k_t = spring/2 = 500,
   * force = k_t*xi = 0.025, well below the Coulomb cap 5. */
  const iREAL kt = 0.5 * 1000.0;
  CHECK_NEAR(vPersistA[1], 1.0 - kt * 0.5 * dt * dt / mass, 1e-8);
  CHECK_NEAR(vPersistB[1], 0.5 + kt * 0.5 * dt * dt / mass, 1e-8);
  CHECK(std::fabs(vPersistA[1] - vLegacyA[1]) > 1e-4);

  delta::contact::forces::setParams(saved);
  std::printf("legacy_law OK: velocity damping selectable and persistent spring differs\n");
}

}  // namespace

int main(int argc, char** argv)
{
  const std::string which = argc > 1 ? argv[1] : "";
  if (which == "slope_stick_slip") testSlope();
  else if (which == "no_history_leak") testNoHistoryLeak();
  else if (which == "parallel_determinism") testParallelDeterminism();
  else if (which == "shared_global_ids") testSharedGlobalIds();
  else if (which == "legacy_law") testLegacyLaw();
  else
  {
    std::fprintf(stderr,
                 "usage: %s slope_stick_slip|no_history_leak|parallel_determinism|shared_global_ids|legacy_law\n",
                 argv[0]);
    return 2;
  }
  return 0;
}
