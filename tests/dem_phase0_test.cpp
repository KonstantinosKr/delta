/*
 * Phase 0-live checks for the serial DEM loop:
 *   1. the halo diameter is finite and larger than the diameter (Object ctors).
 *   2. gravity actually moves a free particle.
 *   3. the uniform-cell broad phase resolves exactly the same contact pairs as
 *      the brute-force O(N^2) scan (random cloud + regular lattice).
 *   4. a ~1000-sphere pile runs 20 steps with contacts enabled and stays finite.
 *
 * Run: ctest --test-dir build  (or ./build/delta_dem_test)
 *
 * Note: a local CHECK() is used rather than assert() because the default build
 * type here is Release (-DNDEBUG), which compiles assert() out.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include "dim3/backends/serial/Engine.h"
#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/dynamics/properties.h"
#include "dim3/geometry/material.h"
#include "dim3/geometry/operators/physics.h"
#include "dim3/world/structure/Object.h"

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

namespace {

iREAL sphereMass(iREAL radius, iREAL density = 20000.0) {
  return density * (4.0 / 3.0) * 3.14159265358979323846 * radius * radius * radius;
}

std::vector<delta::world::structure::Object> spherePile(
    int side, iREAL radius, iREAL epsilon, unsigned seed) {
  std::vector<delta::world::structure::Object> particles;
  std::mt19937 rng(seed);
  std::uniform_real_distribution<iREAL> jitter(-0.2 * radius, 0.2 * radius);

  // spacing < 2r + 2*epsilon -> touching, so the contact loop has work to do.
  iREAL spacing = 1.9 * (radius + epsilon);
  iREAL mass = sphereMass(radius);

  int id = 0;
  for (int x = 0; x < side; x++)
    for (int y = 0; y < side; y++)
      for (int z = 0; z < side; z++) {
        std::array<iREAL, 3> centre = {
            0.2 + x * spacing + jitter(rng),
            0.2 + y * spacing + jitter(rng),
            0.2 + z * spacing + jitter(rng)};
        delta::world::structure::Object o(
            "sphere", radius, id++, centre,
            delta::geometry::material::MaterialType::WOOD,
            false, true, true, epsilon,
            {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
        o.setMass(mass);
        particles.push_back(o);
      }
  return particles;
}

// Uniformly random spheres in a dense box: positions straddle cell boundaries,
// so a broad phase with a too-small cell size misses pairs.
std::vector<delta::world::structure::Object> sphereCloud(
    int n, iREAL radius, iREAL epsilon, unsigned seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<iREAL> pos(0.3, 0.7);
  iREAL mass = sphereMass(radius);

  std::vector<delta::world::structure::Object> particles;
  for (int i = 0; i < n; i++) {
    std::array<iREAL, 3> centre = {pos(rng), pos(rng), pos(rng)};
    delta::world::structure::Object o(
        "sphere", radius, i, centre,
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    o.setMass(mass);
    particles.push_back(o);
  }
  return particles;
}

std::set<std::pair<int, int> > detectPairs(
    std::vector<delta::world::structure::Object>& objects,
    std::array<iREAL, 6> boundary,
    const delta::core::data::Meta::Simulation& meta,
    bool bruteForce) {
  delta::core::Engine engine(objects, boundary, meta);
  if (bruteForce) {
    engine.contactDetectionBruteForce();
  } else {
    engine.contactDetection();
  }
  auto pairs = engine.getContactPairs();
  return std::set<std::pair<int, int> >(pairs.begin(), pairs.end());
}

delta::core::data::Meta::Simulation baseMeta(iREAL dt) {
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = delta::core::data::Meta::CollisionModel::Sphere;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = false;
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

}  // namespace

int main() {
  const iREAL radius = 0.02;
  const iREAL epsilon = 0.01;
  std::array<iREAL, 6> boundary = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};

  // ---- 1. halo invariant -------------------------------------------------
  {
    auto objects = spherePile(1, radius, epsilon, 7u);
    iREAL halo = objects[0].getHaloDiameter();
    CHECK(std::isfinite(halo));
    CHECK(halo > objects[0].getDiameter());
    CHECK(std::fabs(objects[0].getRad() - radius) < 1e-12);
    CHECK(std::fabs(objects[0].getDiameter() - 2.0 * radius) < 1e-12);

    // The mesh-unspecified ctor has no radius either; its halo must still be
    // finite and larger than the (zero) diameter rather than reading garbage.
    delta::world::structure::Object meshless(
        "sphere", 0, {{0.5, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    CHECK(std::isfinite(meshless.getHaloDiameter()));
    CHECK(meshless.getHaloDiameter() > meshless.getDiameter());
  }

  // ---- 2. gravity actually applies ---------------------------------------
  {
    auto objects = spherePile(1, radius, epsilon, 11u);
    auto meta = baseMeta(1e-3);
    meta.gravity = true;
    delta::core::Engine engine(objects, boundary, meta);

    iREAL vy0 = engine.getParticleRecords()[0]._linearVelocity[1];
    engine.iterate();
    iREAL vy1 = engine.getParticleRecords()[0]._linearVelocity[1];

    // updatePosition() adds dt * (-g) to vy; the lone particle has no partner.
    CHECK(std::fabs((vy1 - vy0) + 9.8 * meta.dt) < 1e-9);

    // meta.gravity off means no body force even with the default vector.
    auto metaOff = baseMeta(1e-3);
    metaOff.gravity = false;
    delta::core::Engine off(objects, boundary, metaOff);
    iREAL offVy0 = off.getParticleRecords()[0]._linearVelocity[1];
    off.iterate();
    CHECK(std::fabs(off.getParticleRecords()[0]._linearVelocity[1] - offVy0)
          < 1e-15);

    // When gravity is on, gravityVector (not a hard-coded -9.8 y) is applied.
    auto metaZ = baseMeta(1e-3);
    metaZ.gravity = true;
    metaZ.gravityVector = {{0.0, 0.0, -3.0}};
    delta::core::Engine zEngine(objects, boundary, metaZ);
    iREAL vx0 = zEngine.getParticleRecords()[0]._linearVelocity[0];
    iREAL vyz0 = zEngine.getParticleRecords()[0]._linearVelocity[1];
    iREAL vz0 = zEngine.getParticleRecords()[0]._linearVelocity[2];
    zEngine.iterate();
    auto& zv = zEngine.getParticleRecords()[0]._linearVelocity;
    CHECK(std::fabs(zv[0] - vx0) < 1e-15);
    CHECK(std::fabs(zv[1] - vyz0) < 1e-15);
    CHECK(std::fabs((zv[2] - vz0) + 3.0 * metaZ.dt) < 1e-9);
  }

  // ---- 3. binned vs brute-force equivalence ------------------------------
  {
    const unsigned seeds[] = {3u, 17u, 91u};
    for (int overlapCheck = 0; overlapCheck < 2; overlapCheck++)
      for (unsigned seed : seeds) {
        auto lattice = spherePile(4, radius, epsilon, seed);
        auto cloud = sphereCloud(400, radius, epsilon, seed);

        auto meta = baseMeta(1e-4);
        meta.overlapPreCheck = (overlapCheck != 0);

        auto latticeBinned = detectPairs(lattice, boundary, meta, false);
        auto latticeBrute = detectPairs(lattice, boundary, meta, true);
        CHECK(!latticeBinned.empty());
        CHECK(latticeBinned == latticeBrute);

        auto cloudBinned = detectPairs(cloud, boundary, meta, false);
        auto cloudBrute = detectPairs(cloud, boundary, meta, true);
        CHECK(!cloudBinned.empty());
        CHECK(cloudBinned == cloudBrute);
      }
    std::printf("equivalence OK: binned == brute force (lattice+cloud, overlapCheck on/off)\n");
  }

  // ---- 4. ~1000-sphere pile, 20 steps, contacts on -----------------------
  {
    auto objects = spherePile(10, radius, epsilon, 5u);
    CHECK(objects.size() == 1000u);

    auto meta = baseMeta(1e-4);
    meta.gravity = true;
    delta::core::Engine engine(objects, boundary, meta);

    // 1000-particle binned-vs-brute equivalence on the same initial state.
    auto binned = detectPairs(objects, boundary, meta, false);
    auto brute = detectPairs(objects, boundary, meta, true);
    CHECK(!binned.empty());
    CHECK(binned == brute);

    unsigned maxContacts = 0;
    for (int step = 0; step < 20; step++) {
      engine.iterate();
      unsigned contacts = (unsigned)engine.getContactPairs().size();
      if (contacts > maxContacts) maxContacts = contacts;
    }

    iREAL maxForce = engine.getMaxForceMagnitude();
    CHECK(std::isfinite(maxForce));
    CHECK(maxContacts > 0);

    for (auto& r : engine.getParticleRecords())
      for (int d = 0; d < 3; d++) {
        CHECK(std::isfinite(r._centre[d]));
        CHECK(std::isfinite(r._linearVelocity[d]));
        CHECK(std::isfinite(r._angularVelocity[d]));
      }

    std::printf(
        "dem_phase0_test OK: %u particles, 20 steps, max contacts=%u, max|force|=%g\n",
        (unsigned)objects.size(), maxContacts, maxForce);
  }

  // ---- 5. Newton's third law: one contact must not create momentum ---------
  //
  // Regression guard for a bug that passed every check above: the A entry used
  // to hold the contact point twice (2x force) and the B entry +p then -p
  // (cancelling to zero). Pair sets are unchanged by that, so only a momentum
  // check sees it. Equal masses, gravity off, one iterate():
  //   m*dvA + m*dvB must be ~0, and the pair must have actually pushed.
  {
    const iREAL m = 0.5;
    const std::array<iREAL, 3> zero = {{0.0, 0.0, 0.0}};
    std::vector<delta::world::structure::Object> pair;
    delta::world::structure::Object A(
        "sphere", radius, 0, {{0.47, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon, zero, zero);
    delta::world::structure::Object B(
        "sphere", radius, 1, {{0.50, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon, zero, zero);
    A.setMass(m);
    B.setMass(m);
    pair.push_back(A);
    pair.push_back(B);

    auto meta = baseMeta(1e-4);
    meta.gravity = false;
    delta::core::Engine engine(pair, boundary, meta);
    engine.iterate();

    auto& records = engine.getParticleRecords();
    CHECK(records.size() == 2u);
    iREAL dvA = records[0]._linearVelocity[0];
    iREAL dvB = records[1]._linearVelocity[0];
    CHECK(std::isfinite(dvA) && std::isfinite(dvB));
    // Non-vacuous: the contact actually pushed (centres 0.03 apart, r = 0.02).
    CHECK(std::fabs(dvA) > 1e-9);
    // Direction sign: the normal must push A (x=0.47) toward -x and B
    // (x=0.50) toward +x. An inverted normal fails here.
    CHECK(dvA < 0.0);
    CHECK(dvB > 0.0);
    CHECK(records[0]._centre[0] < 0.47);
    CHECK(records[1]._centre[0] > 0.50);
    // Equal and opposite: total momentum change ~0.
    CHECK(std::fabs(records[0].getMass() * dvA + records[1].getMass() * dvB) < 1e-9);
    std::printf("third law OK: dvA=%g dvB=%g momentum=%.3e\n", dvA, dvB,
                records[0].getMass() * dvA + records[1].getMass() * dvB);
  }

  // ---- 6. contact law: relative friction, Coulomb cap, torque, clamps ----
  {
    const delta::core::ContactParams saved = delta::contact::forces::params();
    delta::core::ContactParams p;
    p.spring = 1000.0;
    p.dashpot = 0.0;      // Penalty (undamped linear spring) branch
    p.friction = 0.5;     // mu and tangential coefficient
    delta::contact::forces::setParams(p);

    iREAL posA[3] = {0.0, 0.0, 0.0};
    iREAL posB[3] = {0.0, -0.04, 0.0};
    iREAL angA[3] = {0.0, 0.0, 0.0}, angB[3] = {0.0, 0.0, 0.0};
    iREAL linA[3] = {10.0, 0.0, 0.0}, linB[3] = {9.5, 0.0, 0.0};
    iREAL invA[9] = {0,0,0,0,0,0,0,0,0}, invB[9] = {0,0,0,0,0,0,0,0,0};
    iREAL rotA[9] = {1,0,0,0,1,0,0,0,1}, rotB[9] = {1,0,0,0,1,0,0,0,1};
    delta::contact::contactpoint cp;
    cp.x[0] = 0.0; cp.x[1] = -0.02; cp.x[2] = 0.0;
    cp.normal[0] = 0.0; cp.normal[1] = 1.0; cp.normal[2] = 0.0;
    cp.depth = 0.01;
    cp.friction = true;
    std::vector<delta::contact::contactpoint> pts(1, cp);

    iREAL force[3] = {0,0,0}, torque[3] = {0,0,0};
    delta::contact::forces::getContactsForces(
        pts, posA, posA, angA, angA, linA, 1.0, invA, rotA, 3,
        posB, posB, angB, angB, linB, 1.0, invB, rotB, 3,
        force, torque, true);

    const iREAL fn = p.spring * cp.depth;           // 10
    const iREAL relSlip = 0.5;                      // |vA-vB| tangential
    const iREAL rawFt = p.friction * relSlip * fn;  // 2.5, below the cap 5
    CHECK(std::fabs(force[0] + rawFt) < 1e-9);      // friction on A is -x
    CHECK(std::fabs(force[1] - fn) < 1e-9);
    CHECK(std::fabs(force[2]) < 1e-9);
    // torque = arm x (normal + friction), arm=(0,-0.02,0): z = -0.02*ft.
    CHECK(std::fabs(torque[2] + 0.02 * rawFt) < 1e-9);

    // Fast relative slip clamps the tangential force to mu*fn, not mu*|v|*fn.
    linB[0] = 0.0;
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, angA, angA, linA, 1.0, invA, rotA, 3,
        posB, posB, angB, angB, linB, 1.0, invB, rotB, 3,
        force, torque, true);
    CHECK(std::fabs(force[0] + p.friction * fn) < 1e-9);

    // SpringDashpot separating inside the epsilon shell must clamp fn to 0
    // (no attractive force), while Penalty (dashpot=0) ignores the dashpot.
    p.dashpot = 1.0;
    delta::contact::forces::setParams(p);
    cp.depth = 0.001;  // spring part = 1
    pts[0] = cp;
    linA[0] = 0.0; linA[1] = 2.0; linA[2] = 0.0;  // A separating from B below
    linB[0] = 0.0; linB[1] = 0.0; linB[2] = 0.0;
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, angA, angA, linA, 1.0, invA, rotA, 3,
        posB, posB, angB, angB, linB, 1.0, invB, rotB, 3,
        force, torque, true);
    CHECK(std::fabs(force[0]) < 1e-12);
    CHECK(std::fabs(force[1]) < 1e-12);
    CHECK(std::fabs(force[2]) < 1e-12);

    p.dashpot = 0.0;  // Penalty: spring still pushes despite separation
    delta::contact::forces::setParams(p);
    cp.depth = 0.01;
    pts[0] = cp;
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, angA, angA, linA, 1.0, invA, rotA, 3,
        posB, posB, angB, angB, linB, 1.0, invB, rotB, 3,
        force, torque, true);
    CHECK(std::fabs(force[1] - p.spring * cp.depth) < 1e-9);

    // Zero-mass obstacle partner is infinite mass: reduced mass is massA, so
    // the dashpot stays active instead of collapsing to 1/(1/mA + 1/0) = 0.
    p.dashpot = 1.0;
    delta::contact::forces::setParams(p);
    cp.depth = 0.01;
    pts[0] = cp;
    linA[0] = 0.0; linA[1] = -1.0; linA[2] = 0.0;  // approaching wall below
    linB[0] = linB[1] = linB[2] = 0.0;
    const iREAL expectedWallFn = p.spring * cp.depth +
                                 2.0 * p.dashpot * std::sqrt(p.spring * 1.0) * 1.0;
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, angA, angA, linA, 1.0, invA, rotA, 3,
        posB, posB, angB, angB, linB, 0.0, invB, rotB, 3,
        force, torque, true);
    CHECK(std::fabs(force[1] - expectedWallFn) < 1e-9);

    // The mesh path must agree with the sphere path for the same obstacle.
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, angA, angA, linA, 1.0, invA, rotA, 3,
        posB, posB, angB, angB, linB, 0.0, invB, rotB, 3,
        force, torque, false);
    CHECK(std::isfinite(force[0]) && std::isfinite(force[1]) && std::isfinite(force[2]));
    CHECK(std::fabs(force[1] - expectedWallFn) < 1e-9);

    delta::contact::forces::setParams(saved);
  }

  // ---- 7. kinetic-energy formulas: precedence and full inertia tensor -----
  {
    iREAL v[3] = {2.0, 1.0, 0.0};
    const iREAL ke = delta::dynamics::properties::getKineticEnergy(v, 4.0);
    CHECK(std::fabs(ke - 10.0) < 1e-12);  // 0.5*4*(4+1), not 0.5*4*4+1

    // Column-major symmetric inertia [[2,0.5,0],[0.5,3,0],[0,0,4]].
    iREAL inertia[9] = {2.0, 0.5, 0.0, 0.5, 3.0, 0.0, 0.0, 0.0, 4.0};
    iREAL w[3] = {1.0, 1.0, 0.0};
    const iREAL re = delta::dynamics::properties::getRotationalEnergy(w, inertia);
    CHECK(std::fabs(re - 3.0) < 1e-12);   // 0.5*(2 + 0.5 + 0.5 + 3)

    iREAL vlin[3] = {1.0, 0.0, 0.0};
    const iREAL total = delta::dynamics::properties::getKineticRotationalEnergy(
        vlin, w, inertia, 2.0);
    CHECK(std::fabs(total - 4.0) < 1e-12);  // 1.0 linear + 3.0 rotational
  }

  // ---- 8. AABB boundary walls: floor pushes +y, side pushes -x -----------
  {
    std::vector<delta::world::structure::Object> objects;
    delta::world::structure::Object low(
        "sphere", radius, 0, {{0.5, 0.005, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{0.0, -1.0, 0.0}}, {{0.0, 0.0, 0.0}});
    low.setMass(1.0);
    delta::world::structure::Object right(
        "sphere", radius, 1, {{0.995, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{1.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    right.setMass(1.0);
    objects.push_back(low);
    objects.push_back(right);

    delta::core::Engine engine(objects, boundary, baseMeta(1e-3));
    engine.iterate();
    auto& rec = engine.getParticleRecords();
    CHECK(rec[0]._centre[1] >= radius - 1e-12);
    CHECK(rec[0]._linearVelocity[1] > 0.0);
    CHECK(rec[1]._centre[0] <= 1.0 - radius + 1e-12);
    CHECK(rec[1]._linearVelocity[0] < 0.0);
  }

  // ---- 9. inverse inertia at det == 0 and zero-volume/inverted meshes ---
  {
    iREAL singular[9] = {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0};
    iREAL inverse[9];
    for (int k = 0; k < 9; ++k) inverse[k] = 42.0;
    delta::geometry::operators::physics::computeInverseInertia(
        singular, inverse, false);
    for (int k = 0; k < 9; ++k) CHECK(inverse[k] == 0.0);

    // Unit tetrahedron: outward winding gives +rho/6; inward (reversed)
    // winding must produce the same positive mass, centre and inertia.
    const iREAL v0[3] = {0.0, 0.0, 0.0};
    const iREAL v1[3] = {1.0, 0.0, 0.0};
    const iREAL v2[3] = {0.0, 1.0, 0.0};
    const iREAL v3[3] = {0.0, 0.0, 1.0};
    const iREAL* faces[4][3] = {
        {v1, v2, v3}, {v0, v1, v3}, {v0, v2, v1}, {v0, v3, v2}};
    const int fwd[3] = {0, 1, 2};
    const int rev[3] = {0, 2, 1};
    std::vector<iREAL> x, y, z, rx, ry, rz;
    for (int f = 0; f < 4; ++f)
      for (int k = 0; k < 3; ++k) {
        const iREAL* p = faces[f][fwd[k]];
        x.push_back(p[0]); y.push_back(p[1]); z.push_back(p[2]);
        const iREAL* q = faces[f][rev[k]];
        rx.push_back(q[0]); ry.push_back(q[1]); rz.push_back(q[2]);
      }

    iREAL mass = 0.0, c[3] = {0.0, 0.0, 0.0}, I[9] = {0.0};
    iREAL rmass = 0.0, rc[3] = {0.0, 0.0, 0.0}, rI[9] = {0.0};
    delta::geometry::operators::physics::computeInertia(
        x, y, z, delta::geometry::material::MaterialType::WOOD, mass, c, I);
    delta::geometry::operators::physics::computeInertia(
        rx, ry, rz, delta::geometry::material::MaterialType::WOOD,
        rmass, rc, rI);
    const iREAL expectedMass = 20000.0 / 6.0;
    CHECK(std::fabs(mass - expectedMass) < 1e-9);
    CHECK(std::fabs(rmass - mass) < 1e-9);
    for (int d = 0; d < 3; ++d) {
      CHECK(std::fabs(c[d] - 0.25) < 1e-12);
      CHECK(std::fabs(rc[d] - c[d]) < 1e-12);
    }
    for (int k = 0; k < 9; ++k) {
      CHECK(std::isfinite(I[k]) && std::isfinite(rI[k]));
      CHECK(std::fabs(I[k] - rI[k]) < 1e-9);
    }
    CHECK(I[0] > 0.0 && I[4] > 0.0 && I[8] > 0.0);
    const iREAL computed = delta::geometry::operators::physics::computeMass(
        x, y, z, delta::geometry::material::MaterialType::WOOD);
    CHECK(std::fabs(computed - expectedMass) < 1e-9);

    // Flat quad through the origin: zero volume -> zero mass and zero inertia
    // (no NaN), and a safely zero inverse.
    const iREAL q[4][3] = {{-1, 0, -1}, {1, 0, -1}, {1, 0, 1}, {-1, 0, 1}};
    const iREAL* tris[2][3] = {{q[0], q[1], q[2]}, {q[0], q[2], q[3]}};
    std::vector<iREAL> fx, fy, fz;
    for (int t = 0; t < 2; ++t)
      for (int k = 0; k < 3; ++k) {
        fx.push_back(tris[t][k][0]);
        fy.push_back(tris[t][k][1]);
        fz.push_back(tris[t][k][2]);
      }
    iREAL fmass = 1.0, fc[3] = {0.0, 0.0, 0.0}, fI[9];
    for (int k = 0; k < 9; ++k) fI[k] = 1.0;
    delta::geometry::operators::physics::computeInertia(
        fx, fy, fz, delta::geometry::material::MaterialType::WOOD,
        fmass, fc, fI);
    CHECK(fmass == 0.0);
    for (int d = 0; d < 3; ++d) CHECK(std::isfinite(fc[d]));
    for (int k = 0; k < 9; ++k) CHECK(fI[k] == 0.0);
    iREAL finv[9];
    for (int k = 0; k < 9; ++k) finv[k] = 42.0;
    delta::geometry::operators::physics::computeInverseInertia(fI, finv, false);
    for (int k = 0; k < 9; ++k) CHECK(finv[k] == 0.0);
  }

  // ---- 10. long-run SO(3) drift: orientation stays orthonormal, det +1 --
  {
    iREAL angular[3] = {0.0, 0.0, 0.0};
    iREAL refAngular[3] = {0.7, 1.1, -0.4};
    iREAL R[9] = {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
    for (int step = 0; step < 100000; ++step)
      delta::dynamics::updateRotationMatrix(angular, refAngular, R, 1e-3);

    iREAL maxOrtho = 0.0;
    for (int r = 0; r < 3; ++r)
      for (int c = 0; c < 3; ++c) {
        iREAL dot = 0.0;
        for (int k = 0; k < 3; ++k) dot += R[3 * r + k] * R[3 * c + k];
        const iREAL target = (r == c) ? 1.0 : 0.0;
        maxOrtho = std::max(maxOrtho, std::fabs(dot - target));
      }
    const iREAL det = R[0] * (R[4] * R[8] - R[5] * R[7]) -
                      R[3] * (R[1] * R[8] - R[2] * R[7]) +
                      R[6] * (R[1] * R[5] - R[2] * R[4]);
    CHECK(maxOrtho < 1e-12);
    CHECK(std::fabs(det - 1.0) < 1e-12);
    for (int k = 0; k < 9; ++k) CHECK(std::isfinite(R[k]));
  }

  // ---- 11. wall response: resting keeps tangential speed, impact damps ---
  //
  // Regression for the wall response re-firing every step: a body resting on
  // the floor while gravity holds it down must keep its tangential velocity
  // instead of losing 10% of it per step, and its normal velocity must stay 0
  // rather than bouncing on the tiny |g|*dt approach. Also checks that a real
  // impact reflects, damps tangentially once, and records an impulse
  // m*|dv|/dt into getMaxForceMagnitude().
  {
    // A. resting on the floor under gravity: every step the body sinks by
    // g*dt^2 below the face and gets clamped, so the wall branch runs on every
    // step, but the approach speed |g|*dt is below the resting threshold. vx
    // must stay constant and y must stay clamped at the floor radius.
    std::vector<delta::world::structure::Object> objects;
    delta::world::structure::Object rest(
        "sphere", radius, 0, {{0.5, radius - 1e-6, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{0.3, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    rest.setMass(1.0);
    objects.push_back(rest);

    auto meta = baseMeta(1e-3);
    meta.gravity = true;
    delta::core::Engine engine(objects, boundary, meta);

    for (int step = 0; step < 50; step++) engine.iterate();
    iREAL lastVx = engine.getParticleRecords()[0]._linearVelocity[0];
    for (int step = 0; step < 10; step++) {
      engine.iterate();
      auto& rec = engine.getParticleRecords()[0];
      const iREAL vx = rec._linearVelocity[0];
      const iREAL vy = rec._linearVelocity[1];
      // Clamped at the floor on every step: the wall branch is exercised.
      CHECK(std::fabs(rec._centre[1] - radius) < 1e-12);
      // Resting response zeroes the small normal approach velocity.
      CHECK(std::fabs(vy) < 1e-12);
      // Still on the wall, so the guard is non-vacuous.
      CHECK(rec._centre[1] >= radius - 1e-12);
      CHECK(rec._centre[1] <= radius + 1e-9);
      // No tangential damping on a resting contact and no impact impulse.
      CHECK(std::fabs(vx - lastVx) < 1e-12);
      CHECK(engine.getMaxForceMagnitude() < 1e-12);
      lastVx = vx;
    }
    // No tangential force acts, so vx must not have changed at all.
    CHECK(std::fabs(lastVx - 0.3) < 1e-12);

    // B. sliding into the +x wall: damping and impulse only on the impact
    // step, never on the following steps.
    std::vector<delta::world::structure::Object> slider;
    delta::world::structure::Object s(
        "sphere", radius, 0, {{0.977, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    s.setMass(1.0);
    slider.push_back(s);

    auto metaSlide = baseMeta(1e-3);
    metaSlide.gravity = false;
    delta::core::Engine engSlide(slider, boundary, metaSlide);
    auto& sv = engSlide.getParticleRecords()[0]._linearVelocity;
    sv[0] = 2.0;  // toward +x wall: reaches the face (x = 0.98) on step 2
    sv[1] = 0.3;  // tangential component

    engSlide.iterate();
    CHECK(std::fabs(sv[0] - 2.0) < 1e-12);  // not there yet
    CHECK(std::fabs(sv[1] - 0.3) < 1e-12);

    engSlide.iterate();  // impact step
    CHECK(std::fabs(engSlide.getParticleRecords()[0]._centre[0] - (1.0 - radius)) < 1e-12);
    CHECK(std::fabs(sv[0] - (-1.0)) < 1e-12);       // -0.5 * 2.0
    CHECK(std::fabs(sv[1] - 0.27) < 1e-12);         // 0.9 * 0.3, exactly once
    // impulse = m * 1.5 * |v_in| / dt = 1 * 1.5 * 2 / 1e-3
    CHECK(std::fabs(engSlide.getMaxForceMagnitude() - 3000.0) < 1e-6);

    engSlide.iterate();  // moving away: no further damping or impulse
    CHECK(std::fabs(sv[0] - (-1.0)) < 1e-12);
    CHECK(std::fabs(sv[1] - 0.27) < 1e-12);
    CHECK(std::fabs(engSlide.getMaxForceMagnitude()) < 1e-12);

    // C. oblique gravity: the wall normal has no gravity component, so the
    // resting threshold on x must be the base 1e-3, not 2*|g|*dt. A 5 mm/s
    // approach to the +x wall is therefore a real impact, not resting.
    std::vector<delta::world::structure::Object> oblique;
    delta::world::structure::Object o(
        "sphere", radius, 0, {{1.0 - radius - 1e-6, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, epsilon,
        {{0.005, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    o.setMass(1.0);
    oblique.push_back(o);
    auto metaOblique = baseMeta(1e-3);
    metaOblique.gravity = true;              // default -9.8 in y only
    delta::core::Engine engOblique(oblique, boundary, metaOblique);
    engOblique.iterate();
    const auto& ov = engOblique.getParticleRecords()[0]._linearVelocity;
    CHECK(std::fabs(ov[0] - (-0.0025)) < 1e-12);  // reflected -0.5*0.005
    CHECK(engOblique.getMaxForceMagnitude() > 0.0);

    std::printf("wall response OK: resting vx constant under gravity, impact damps vy once\n");
  }

  return 0;
}
