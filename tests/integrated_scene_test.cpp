/*
 * Phase 5 integrated scene smoke test.
 *
 * One mixed scene exercises the final contact methodology end to end in the
 * serial Engine: calibrated ContactParams (E/L normal stiffness, restitution ->
 * damping ratio, static/dynamic friction) on the persistent tangential-spring
 * law, the Convex model with GJK/EPA support manifolds for mesh bodies, a
 * stacked cube pair on an obstacle floor, and a sphere dropped beside it.
 *
 * Checks:
 *   - every body stays finite and settles into its expected region
 *   - the cube stack stays stacked (no sinking/tipping) on the floor
 *   - the sphere rests on the floor rather than tunnelling
 *   - a 4-point persisted manifold and persistent contact cache entries exist
 *   - 1 vs N OpenMP threads give bit-identical state, contacts and cache size
 *
 * CHECK() rather than assert() because Release builds define -DNDEBUG.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

using delta::core::data::Meta::CollisionModel;
using DeltaObject = delta::world::structure::Object;
using DeltaMesh = delta::geometry::mesh::Mesh;
using delta::contact::contactpoint;

namespace {

void setThreads(int n)
{
#if DELTA_OMP
  omp_set_num_threads(n);
#else
  (void)n;
#endif
}

/* Closed outward-wound box soup centred on the local origin. */
DeltaMesh* makeBoxMesh(iREAL hx, iREAL hy, iREAL hz)
{
  const iREAL raw[8][3] = {{-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, hy, -hz},
                           {-hx, hy, -hz}, {-hx, -hy, hz},  {hx, -hy, hz},
                           {hx, hy, hz},    {-hx, hy, hz}};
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
        xs.push_back(raw[tri[t][k]][0]);
        ys.push_back(raw[tri[t][k]][1]);
        zs.push_back(raw[tri[t][k]][2]);
      }
  }
  return new DeltaMesh(xs, ys, zs);
}

/* Large obstacle floor slab whose top face lies at z = 0. */
DeltaObject makeFloor(iREAL half, iREAL eps)
{
  return delta::core::BodySpec::withMesh(makeBoxMesh(half, half, 0.1),
                                         {{0.0, 0.0, -0.1}})
      .id(100)
      .obstacle()
      .epsilon(eps)
      .density(10.0)
      .build();
}

DeltaObject makeCube(const std::array<iREAL, 3>& centre, int id, iREAL half,
                     iREAL eps)
{
  return delta::core::BodySpec::withMesh(makeBoxMesh(half, half, half), centre)
      .id(id)
      .epsilon(eps)
      .density(100.0)
      .build();
}

delta::core::data::Meta::Simulation metaFor(iREAL dt)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = CollisionModel::Convex;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = true;
  meta.gravityVector = {{0.0, 0.0, -10.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

struct Outcome
{
  std::vector<std::array<iREAL, 3> > centre;
  std::vector<std::array<iREAL, 3> > velocity;
  std::vector<std::pair<int, int> > pairs;
  std::size_t cacheSize = 0;
  int maxManifoldCount = 0;
  std::size_t persistentPoints = 0;
};

Outcome runScene(int threads, int steps)
{
  setThreads(threads);

  const iREAL eps = 0.006;
  const iREAL cubeHalf = 0.25;
  const iREAL sphereRadius = 0.05;
  std::vector<DeltaObject> bodies;
  bodies.push_back(makeFloor(3.0, eps));
  /* Small settle gap: inside the contact margin without initial penetration. */
  bodies.push_back(makeCube({{0.0, 0.0, cubeHalf + 0.0003}}, 101, cubeHalf, eps));
  bodies.push_back(makeCube({{0.0, 0.0, 3.0 * cubeHalf + 0.0006}}, 102,
                            cubeHalf, eps));
  bodies.push_back(delta::core::BodySpec::sphere(
                       {{1.2, -0.3, 0.2}}, sphereRadius)
                       .id(103)
                       .epsilon(eps)
                       .density(1000.0)
                       .build());

  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.youngModulus = 2.0e5;
  p.characteristicSize = 1.0;        /* kn = 2e5 */
  p.restitution = 0.2;               /* -> damping ratio mapping */
  p.friction = 0.5;
  p.staticFriction = 0.6;
  p.dynamicFriction = 0.4;
  p.rollingFriction = 0.02;
  p.frictionLaw = delta::core::ContactLaw::PersistentTangentialSpring;
  p.stabilityFraction = 0.2;
  delta::contact::forces::setParams(p);

  const iREAL dt = 5e-4;
  delta::core::Engine engine(bodies, {{-5, -5, -5, 5, 5, 5}}, metaFor(dt));

  Outcome out;
  for (int step = 0; step < steps; ++step)
  {
    engine.iterate();
    const std::vector<std::vector<delta::core::data::Meta::Collisions> >& act =
        engine.getActiveCollisions();
    for (std::size_t i = 0; i < act.size(); ++i)
      for (std::size_t c = 0; c < act[i].size(); ++c)
        for (std::size_t k = 0; k < act[i][c]._contactPoints.size(); ++k)
        {
          const contactpoint& cp = act[i][c]._contactPoints[k];
          out.maxManifoldCount = std::max(out.maxManifoldCount, cp.manifoldCount);
          if (cp.persistent.active) ++out.persistentPoints;
        }
  }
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

  delta::contact::forces::setParams(saved);
  return out;
}

void sameOutcome(const Outcome& a, const Outcome& b)
{
  CHECK(a.centre.size() == b.centre.size());
  CHECK(a.velocity.size() == b.velocity.size());
  CHECK(a.pairs == b.pairs);
  CHECK(a.cacheSize == b.cacheSize);
  CHECK(a.maxManifoldCount == b.maxManifoldCount);
  CHECK(a.persistentPoints == b.persistentPoints);
  for (std::size_t i = 0; i < a.centre.size(); ++i)
    for (int d = 0; d < 3; ++d)
    {
      CHECK(a.centre[i][d] == b.centre[i][d]);
      CHECK(a.velocity[i][d] == b.velocity[i][d]);
    }
}

}  // namespace

int main()
{
  const int threads = std::max(1, delta::core::parallel::threads());
  const int steps = 1200;

  const Outcome one = runScene(1, steps);
  const Outcome many = runScene(threads, steps);
  sameOutcome(one, many);

  CHECK(one.centre.size() == 3u);
  for (std::size_t i = 0; i < one.centre.size(); ++i)
    for (int d = 0; d < 3; ++d)
    {
      CHECK(std::isfinite(one.centre[i][d]));
      CHECK(std::isfinite(one.velocity[i][d]));
    }

  /* Particle order: floor (obstacle, skipped), cube 1, cube 2, sphere. */
  const std::array<iREAL, 3>& c1 = one.centre[0];
  const std::array<iREAL, 3>& c2 = one.centre[1];
  const std::array<iREAL, 3>& sphere = one.centre[2];
  CHECK(c1[2] > 0.20 && c1[2] < 0.32);
  CHECK(c2[2] > 0.68 && c2[2] < 0.82);
  CHECK_NEAR(c2[2] - c1[2], 0.5, 0.04);
  CHECK(std::fabs(c1[0]) < 0.05 && std::fabs(c1[1]) < 0.05);
  CHECK(std::fabs(c2[0]) < 0.05 && std::fabs(c2[1]) < 0.05);
  const std::array<iREAL, 3>& v2 = one.velocity[1];
  CHECK(std::sqrt(v2[0]*v2[0] + v2[1]*v2[1] + v2[2]*v2[2]) < 0.05);

  /* Sphere fell onto the floor and stayed near its drop column. */
  CHECK(sphere[2] > 0.02 && sphere[2] < 0.12);
  CHECK(std::fabs(sphere[0] - 1.2) < 0.15);
  CHECK(std::fabs(sphere[1] + 0.3) < 0.15);

  CHECK(!one.pairs.empty());
  CHECK(one.cacheSize > 0u);
  CHECK(one.maxManifoldCount >= 4);
  CHECK(one.persistentPoints > 0u);

  std::printf("integrated_scene OK: %zu bodies, %zu contacts, cache=%zu, "
              "maxManifold=%d, bit-identical at 1/%d threads\n",
              one.centre.size(), one.pairs.size(), one.cacheSize,
              one.maxManifoldCount, threads);
  return 0;
}
