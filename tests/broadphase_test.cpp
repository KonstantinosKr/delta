/*
 * Serial broad phase: Verlet candidate cache and obstacle pairing.
 *
 * The cache must never lose a contact: every step its filtered candidate list
 * is compared against contactDetectionBruteForce() on the same state. The cache
 * must also rebuild when a body moves past the skin threshold, so a pair that
 * was far outside the cached pair list is found after a large jump.
 *
 * CHECK() rather than assert() because a Release build defines -DNDEBUG.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <utility>
#include <vector>

#include "core/Parallel.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

using delta::world::structure::Object;
typedef delta::geometry::mesh::Mesh Mesh;

namespace {

void setThreads(int n)
{
#if DELTA_OMP
  omp_set_num_threads(n);
#else
  (void)n;
#endif
}

Mesh* makeFloorQuad(iREAL h)
{
  std::vector<iREAL> xs, ys, zs;
  const iREAL a[3] = {-h, -h, 0.0}, b[3] = {h, -h, 0.0};
  const iREAL c[3] = {h, h, 0.0},   d[3] = {-h, h, 0.0};
  const iREAL* tris[2][3] = {{a, b, c}, {a, c, d}};
  for (int t = 0; t < 2; ++t)
    for (int k = 0; k < 3; ++k)
    {
      xs.push_back(tris[t][k][0]);
      ys.push_back(tris[t][k][1]);
      zs.push_back(tris[t][k][2]);
    }
  return new Mesh(xs, ys, zs);
}

Object sphere(int id, const std::array<iREAL, 3>& c, iREAL radius, iREAL eps)
{
  Object o("sphere", radius, id, c,
           delta::geometry::material::MaterialType::WOOD,
           false, true, true, eps,
           {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  const iREAL mass = 1000.0 * (4.0 / 3.0) * 3.14159265358979323846 *
                     radius * radius * radius;
  o.setMass(mass);
  return o;
}

delta::core::data::Meta::Simulation metaFor(bool gravity)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme      = delta::core::data::Meta::Plot::Never;
  meta.modelScheme     = delta::core::data::Meta::CollisionModel::Sphere;
  meta.overlapPreCheck = false;
  meta.dt              = 1e-5;
  meta.gravity         = gravity;
  meta.gravityVector   = {{0.0, 0.0, -10.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

typedef std::set<std::pair<int, int> > PairSet;

PairSet pairSet(const std::vector<std::pair<int, int> >& pairs)
{
  return PairSet(pairs.begin(), pairs.end());
}

/* contactDetection() (cached broad phase) must resolve the same contact set as
 * contactDetectionBruteForce() on the same current state. */
void checkAgreesWithBruteForce(delta::core::Engine& engine,
                               const char* what)
{
  engine.contactDetection();
  const PairSet cached = pairSet(engine.getContactPairs());
  const int cachedCount = engine.getState().getCollisions();
  engine.contactDetectionBruteForce();
  const PairSet brute = pairSet(engine.getContactPairs());
  const int bruteCount = engine.getState().getCollisions();
  if (cached != brute || cachedCount != bruteCount)
  {
    std::fprintf(stderr, "FAIL %s: cached %zu/%d vs brute %zu/%d pairs\n",
                 what, cached.size(), cachedCount, brute.size(), bruteCount);
    std::abort();
  }
}

/* ---- 1. cache reuse across steps and candidate superset ---------------- */
void testReuseAndSuperset()
{
  const iREAL radius = 0.02, eps = 0.01;
  std::vector<Object> bodies;
  bodies.push_back(Object("floor", 0, makeFloorQuad(2.0), {{0.0, 0.0, 0.0}},
                          delta::geometry::material::MaterialType::WOOD,
                          true, false, true, eps,
                          {{0, 0, 0}}, {{0, 0, 0}}));
  int id = 1;
  for (int i = 0; i < 6; ++i)
    for (int j = 0; j < 6; ++j)
      for (int k = 0; k < 3; ++k)
        bodies.push_back(sphere(id++, {{0.25 + 0.039 * i,
                                        0.25 + 0.039 * j,
                                        radius - 0.001 + 0.039 * k}},
                                radius, eps));

  delta::core::Engine engine(bodies, {{-3, -3, -3, 3, 3, 3}}, metaFor(true));
  bool sawContacts = false;
  for (int step = 0; step < 6; ++step)
  {
    engine.iterate();
    const std::vector<std::pair<int, int> > iterPairs = engine.getContactPairs();
    if (!iterPairs.empty()) sawContacts = true;
    /* The state is now one step later; compare cached vs brute on it. */
    checkAgreesWithBruteForce(engine, "lattice step");
  }
  CHECK(sawContacts);
  std::printf("broadphase: cached == brute force over 6 falling-sphere steps\n");
}

/* ---- 2. rebuild after a jump beyond the skin threshold ----------------- */
void testRebuildOnMovement()
{
  const iREAL radius = 0.02, eps = 0.01;
  std::vector<Object> bodies;
  bodies.push_back(sphere(0, {{0.10, 0.1, 0.1}}, radius, eps));
  bodies.push_back(sphere(1, {{0.14, 0.1, 0.1}}, radius, eps));
  bodies.push_back(sphere(2, {{0.40, 0.1, 0.1}}, radius, eps));

  delta::core::Engine engine(bodies, {{-1, -1, -1, 1, 1, 1}}, metaFor(false));
  engine.contactDetection();
  PairSet initial = pairSet(engine.getContactPairs());
  CHECK(initial.count(std::pair<int, int>(0, 1)) == 1);
  CHECK(initial.count(std::pair<int, int>(0, 2)) == 0);

  /* Small move (below the skin/2 threshold) leaves the cache valid and keeps
   * the existing contact. */
  engine.getParticleRecords()[0]._centre[0] += 0.001;
  engine.contactDetection();
  CHECK(pairSet(engine.getContactPairs()).count(std::pair<int, int>(0, 1)) == 1);

  /* Jump far beyond the skin threshold: particle 2 was not in the cached pair
   * list and becomes a contact only if the cache invalidates and rebuilds. */
  std::vector<delta::core::data::ParticleRecord>& recs = engine.getParticleRecords();
  recs[2]._centre[0] = 0.16;
  engine.contactDetection();
  PairSet after = pairSet(engine.getContactPairs());
  CHECK(after.count(std::pair<int, int>(0, 2)) == 1);
  /* And the contact is the same as the all-pairs reference. */
  checkAgreesWithBruteForce(engine, "rebuild on movement");
  std::printf("broadphase: cache rebuild after displacement threshold crossed\n");
}

/* ---- 3. obstacle halo sphere caching / rebuild on obstacle move -------- */
void testObstaclePairing()
{
  const iREAL radius = 0.02, eps = 0.01;
  std::vector<Object> bodies;
  bodies.push_back(Object("floor", 0, makeFloorQuad(2.0), {{0.0, 0.0, -10.0}},
                          delta::geometry::material::MaterialType::WOOD,
                          true, false, true, eps,
                          {{0, 0, 0}}, {{0, 0, 0}}));
  bodies.push_back(sphere(1, {{0.0, 0.0, radius}}, radius, eps));
  bodies.push_back(sphere(2, {{0.5, 0.5, radius}}, radius, eps));

  delta::core::Engine engine(bodies, {{-3, -3, -3, 3, 3, 3}}, metaFor(false));
  engine.contactDetection();
  CHECK(engine.getContactPairs().empty());
  checkAgreesWithBruteForce(engine, "far obstacle");

  /* Move the obstacle up to the spheres: displacement triggers the same cache
   * invalidation as a moving body, and the coarse obstacle query must pair it
   * with both spheres. */
  delta::core::data::ParticleRecord& floor = engine.getParticleRecords()[0];
  floor._centre[2] = 0.0;
  /* Mesh vertices are the narrow-phase geometry; shift them with the halo
   * sphere so both the cache check and the narrow phase see the moved floor. */
  for (std::size_t v = 0; v < floor._zCoordinates.size(); ++v)
    floor._zCoordinates[v] += 10.0;
  engine.contactDetection();
  PairSet pairs = pairSet(engine.getContactPairs());
  CHECK(pairs.count(std::pair<int, int>(0, 1)) == 1);
  CHECK(pairs.count(std::pair<int, int>(0, 2)) == 1);
  checkAgreesWithBruteForce(engine, "obstacle moved");
  std::printf("broadphase: obstacle pair cache rebuild and exact pairing\n");
}

/* ---- 4. rebuild counter: reuse below skin/2, rebuild after crossing it -- */
void testRebuildCounter()
{
  const iREAL radius = 0.02, eps = 0.01;
  std::vector<Object> bodies;
  bodies.push_back(sphere(0, {{0.10, 0.1, 0.1}}, radius, eps));
  bodies.push_back(sphere(1, {{0.14, 0.1, 0.1}}, radius, eps));
  bodies.push_back(sphere(2, {{0.40, 0.1, 0.1}}, radius, eps));

  delta::core::Engine engine(bodies, {{-1, -1, -1, 1, 1, 1}}, metaFor(false));
  engine.contactDetection();
  const int built = engine.getBroadphaseRebuildCount();
  CHECK(built == 1);

  /* All three free spheres share the halo; the cache skin is 0.25 * mean
   * halo, so the displacement threshold is skin/2 = 0.125 * halo. */
  const iREAL halfSkin = 0.125 * bodies[0].getHaloDiameter();
  CHECK(halfSkin > 0.0);

  std::vector<delta::core::data::ParticleRecord>& recs = engine.getParticleRecords();
  /* Two sub-skin/2 moves: reuse must not rebuild, and the contact stays. */
  for (int step = 0; step < 2; ++step)
  {
    recs[0]._centre[0] += 0.4 * halfSkin;
    engine.contactDetection();
    CHECK(engine.getBroadphaseRebuildCount() == built);
    CHECK(pairSet(engine.getContactPairs()).count(std::pair<int, int>(0, 1)) == 1);
  }

  /* Moving past skin/2 from the build snapshot must rebuild once. */
  recs[0]._centre[0] += 1.0 * halfSkin;
  engine.contactDetection();
  CHECK(engine.getBroadphaseRebuildCount() == built + 1);
  checkAgreesWithBruteForce(engine, "rebuild counter threshold");

  /* Particle count change (append) must rebuild. */
  Object extraObj = sphere(3, {{0.14, 0.12, 0.1}}, radius, eps);
  engine.getParticleRecords().push_back(
      delta::core::data::ParticleRecord(extraObj));
  engine.contactDetection();
  CHECK(engine.getBroadphaseRebuildCount() == built + 2);
  const PairSet withExtra = pairSet(engine.getContactPairs());
  CHECK(withExtra.count(std::pair<int, int>(1, 3)) == 1);
  checkAgreesWithBruteForce(engine, "particle count change");

  std::printf("broadphase: rebuild count stable under sub-skin motion, bumped on threshold/count\n");
}

/* ---- 5. obstacle count change with the same particle count must rebuild -- */
void testObstacleCountChange()
{
  const iREAL radius = 0.02, eps = 0.01;
  std::vector<Object> bodies;
  bodies.push_back(sphere(0, {{0.10, 0.1, 0.1}}, radius, eps));
  bodies.push_back(sphere(1, {{0.40, 0.1, 0.1}}, radius, eps));
  bodies.push_back(sphere(2, {{0.70, 0.1, 0.1}}, radius, eps));

  delta::core::Engine engine(bodies, {{-1, -1, -1, 1, 1, 1}}, metaFor(false));
  engine.contactDetection();
  const int built = engine.getBroadphaseRebuildCount();
  CHECK(built == 1);

  /* Replace a free sphere with an obstacle sphere: the vector length is
   * unchanged, only the obstacle count differs from the cached one. */
  Object obstacle("sphere", radius, 2, {{0.70, 0.1, 0.1}},
                  delta::geometry::material::MaterialType::WOOD,
                  true, true, true, eps,
                  {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  engine.getParticleRecords()[2] =
      delta::core::data::ParticleRecord(obstacle);
  engine.contactDetection();
  CHECK(engine.getBroadphaseRebuildCount() == built + 1);
  checkAgreesWithBruteForce(engine, "obstacle count change");
  std::printf("broadphase: obstacle count change triggers cache rebuild\n");
}

/* ---- 6. contact emerging during a reused cache is found ---------------- */
void testContactEmergesDuringReuse()
{
  const iREAL radius = 0.02, eps = 0.01;
  const iREAL contactReach = 2.0 * radius + 2.0 * eps;
  std::vector<Object> bodies;
  /* Two spheres share the halo; cache pair reach includes the skin. */
  bodies.push_back(sphere(0, {{0.40, 0.4, 0.4}}, radius, eps));
  const iREAL halfSkin = 0.125 * bodies[0].getHaloDiameter();
  const iREAL shift = 0.5 * halfSkin;
  /* Start just outside narrow-phase reach but within the cached pair reach,
   * so the pair is cached but not in contact. */
  const iREAL start = 0.40 + contactReach + 0.5 * shift;
  bodies.push_back(sphere(1, {{start, 0.4, 0.4}}, radius, eps));

  delta::core::Engine engine(bodies, {{-1, -1, -1, 1, 1, 1}}, metaFor(false));
  engine.contactDetection();
  const int built = engine.getBroadphaseRebuildCount();
  CHECK(built == 1);
  CHECK(pairSet(engine.getContactPairs()).empty());

  /* A sub-skin/2 move brings the cached pair into narrow-phase contact; the
   * cache must be reused, yet the new contact must be reported. */
  engine.getParticleRecords()[1]._centre[0] -= shift;
  engine.contactDetection();
  CHECK(engine.getBroadphaseRebuildCount() == built);
  CHECK(pairSet(engine.getContactPairs()).count(std::pair<int, int>(0, 1)) == 1);
  checkAgreesWithBruteForce(engine, "contact emerges during reuse");
  std::printf("broadphase: contact emerging during cache reuse found\n");
}

/* ---- 7. serial GridHierarchy modes agree with the all-pairs oracle --- */
void testSerialGridModesAgree()
{
  const iREAL eps = 0.01;
  const iREAL radii[3] = {0.01, 0.02, 0.04};
  const iREAL spacing = 0.05;
  std::vector<Object> bodies;
  bodies.push_back(Object("floor", 0, makeFloorQuad(2.0), {{0.0, 0.0, -0.12}},
                          delta::geometry::material::MaterialType::WOOD,
                          true, false, true, eps,
                          {{0, 0, 0}}, {{0, 0, 0}}));
  int id = 1;
  for (int x = 0; x < 4; ++x)
    for (int y = 0; y < 4; ++y)
      for (int z = 0; z < 4; ++z)
        bodies.push_back(sphere(id++, {{0.1 + x * spacing,
                                        0.1 + y * spacing,
                                        0.1 + z * spacing}},
                                radii[(x + y + z) % 3], eps));

  const delta::core::data::Meta::GridMode modes[4] = {
      delta::core::data::Meta::GridNoGrid,
      delta::core::data::Meta::GridRegular,
      delta::core::data::Meta::GridAdaptive,
      delta::core::data::Meta::GridReluctant};
  const char* names[4] = {"nogrid", "regular", "adaptive", "reluctant"};
  for (int m = 0; m < 4; ++m)
  {
    delta::core::data::Meta::Simulation meta = metaFor(false);
    meta.gridMode = modes[m];
    delta::core::Engine engine(bodies, {{-1, -1, -1, 1, 1, 1}}, meta);
    engine.contactDetection();
    const PairSet got = pairSet(engine.getContactPairs());
    CHECK(!got.empty());
    checkAgreesWithBruteForce(engine, names[m]);
  }
  std::printf("broadphase: serial grid modes agree with all-pairs oracle\n");
}

}  // namespace

int main()
{
  setThreads(1);
  testReuseAndSuperset();
  testRebuildOnMovement();
  testObstaclePairing();
  testRebuildCounter();
  testObstacleCountChange();
  testContactEmergesDuringReuse();
  testSerialGridModesAgree();
  std::printf("broadphase_test OK\n");
  return 0;
}
