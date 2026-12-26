/*
 * Phase 0 contact-law regression baseline.
 *
 * Pins the core contact law and body mass-property wiring before/after the
 * manifold work:
 *   - default runtime law parameters and the spring/dashpot formula,
 *   - Coulomb friction clamp and contact torque accumulation,
 *   - contactpoint construction (midpoint, normal, zero-depth policy, anchors),
 *   - sphere-sphere detection baseline,
 *   - full physics::computeInertia tensor reachable through every mesh body
 *     creation path (Object mesh ctor, Object::setMesh, BodySpec::withMesh,
 *     ParticleRecord) and the exact solid-sphere tensor on the sphere path,
 *   - BodySpec::angularImpulse uses I^-1 * tau, not a scalar approximation.
 *
 * CHECK() rather than assert() because Release builds define -DNDEBUG.
 */

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "core/BodySpec.h"
#include "core/ContactParams.h"
#include "core/io/read.h"
#include "core/data/ParticleRecord.h"
#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/sphere.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/geometry/material.h"
#include "dim3/geometry/operators/physics.h"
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
using delta::world::structure::Object;
using delta::geometry::mesh::Mesh;
using delta::geometry::material::MaterialType;
using delta::geometry::operators::physics::computeInertia;
using delta::geometry::operators::physics::computeInverseInertia;

namespace {

const iREAL kPi = 3.14159265358979323846;

/* Closed outward-wound asymmetric tetrahedron (legs 1, 2, 3). */
void makeAsymmetricTetra(std::vector<iREAL>& x, std::vector<iREAL>& y,
                         std::vector<iREAL>& z)
{
  const iREAL v[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 2, 0}, {0, 0, 3}};
  const int faces[4][3] = {{1, 2, 3}, {0, 1, 3}, {0, 2, 1}, {0, 3, 2}};
  for (int f = 0; f < 4; ++f)
    for (int k = 0; k < 3; ++k)
    {
      const int i = faces[f][k];
      x.push_back(v[i][0]);
      y.push_back(v[i][1]);
      z.push_back(v[i][2]);
    }
}

/* Binary STL writer used to exercise the BodySpec::mesh(path) load path with
 * known exact triangle-soup coordinates. */
void writeBinaryStlFromSoup(const std::string& path,
                            const std::vector<iREAL>& x,
                            const std::vector<iREAL>& y,
                            const std::vector<iREAL>& z)
{
  std::ofstream out(path.c_str(), std::ios::binary);
  char header[80] = {0};
  out.write(header, sizeof(header));
  const std::uint32_t nt = static_cast<std::uint32_t>(x.size() / 3);
  out.write(reinterpret_cast<const char*>(&nt), sizeof(nt));
  for (std::uint32_t t = 0; t < nt; ++t)
  {
    float data[12] = {0.0f};
    for (int k = 0; k < 3; ++k)
    {
      const int i = 3 * static_cast<int>(t) + k;
      data[3 + 3 * k + 0] = static_cast<float>(x[i]);
      data[3 + 3 * k + 1] = static_cast<float>(y[i]);
      data[3 + 3 * k + 2] = static_cast<float>(z[i]);
    }
    out.write(reinterpret_cast<const char*>(data), sizeof(data));
    const std::uint16_t attr = 0;
    out.write(reinterpret_cast<const char*>(&attr), sizeof(attr));
  }
}

/* Minimal mBFCp with one convex obstacle (asymmetric tetra) and one sphere. */
void writeTetraMbfcp(const std::string& path)
{
  std::ofstream out(path.c_str());
  out << "SURFACE_MATERIALS:\t1\n"
      << "SURF1:\tANY\nSURF2:\tANY\nMODEL:\tSPRING_DASHPOT\n"
      << "FRICTION:\t0.25\nCOHESION:\t0\nSPRING:\t2e+05\nDASHPOT:\t-1\n\n"
      << "BULK_MATERIALS:\t1\nLABEL:\tBULK_MATERIAL_0\nMODEL:\tKIRCHHOFF\n"
      << "YOUNG:\t1e+09\nPOISSON:\t0.25\nDENSITY:\t1000\n\n"
      << "GRAVITY:\nCONSTANT:\t0\nCONSTANT:\t0\nCONSTANT:\t-10\n\n"
      << "BODIES:\t2\n\n"
      << "ID:\t70\nLABEL:\t(null)\nKINEMATICS:\tOBSTACLE\n"
      << "BULK_MATERIAL:\tBULK_MATERIAL_0\nSHAPES:\t1\nCONVEXES:\t1\n"
      << "VERTEXES:\t4\n"
      << "0 0 0\n1 0 0\n0 2 0\n0 0 3\n"
      << "FACES:\t4\n"
      << "3  3  6  9  2\n"
      << "3  0  3  9  2\n"
      << "3  0  6  3  2\n"
      << "3  0  9  6  2\n"
      << "VELOCITY: 0 0 0 0 0 0\nFORCES:\t0\n\n"
      << "ID:\t71\nLABEL:\t(null)\nKINEMATICS:\tRIGID\n"
      << "BULK_MATERIAL:\tBULK_MATERIAL_0\nSHAPES:\t1\nSPHERES:\t1\n"
      << "CENTER:\t0.5 0.5 0.5\nRADIUS:\t0.02\nSURFID:\t1\n"
      << "VELOCITY: 0 0 0 0 0 0\nFORCES:\t0\n\n"
      << "CONSTRAINTS:\t0\n";
}

}  // namespace

int main()
{
  /* ---- 1. default runtime contact law -------------------------------- */
  {
    const delta::core::ContactParams& p = delta::contact::forces::params();
    CHECK_NEAR(p.spring, 2.0e5, 0.0);
    CHECK_NEAR(p.dashpot, 0.5, 0.0);
    CHECK_NEAR(p.friction, 0.5, 0.0);
  }

  /* ---- 2. single-point spring/dashpot formula ------------------------ */
  {
    const delta::core::ContactParams saved = delta::contact::forces::params();
    delta::core::ContactParams p;
    p.spring = 1000.0;
    p.dashpot = 0.5;
    p.friction = 0.5;
    delta::contact::forces::setParams(p);

    iREAL normal[3] = {0.0, 1.0, 0.0};
    iREAL depth = 0.02;
    iREAL vij[3] = {0.0, 0.25, 0.0};
    iREAL f[3] = {0.0, 0.0, 0.0};
    iREAL forc = 0.0;
    delta::contact::forces::springSphere(normal, depth, vij, 2.0, 3.0, f, forc);
    const iREAL reducedMass = 1.0 / (1.0 / 2.0 + 1.0 / 3.0);
    const iREAL expected =
        p.spring * depth +
        2.0 * p.dashpot * std::sqrt(p.spring * reducedMass) * 0.25;
    CHECK_NEAR(forc, expected, 1e-12);
    CHECK_NEAR(f[0], 0.0, 1e-12);
    CHECK_NEAR(f[1], expected, 1e-12);
    CHECK_NEAR(f[2], 0.0, 1e-12);

    /* Separating inside the skin: dashpot pull is clamped away. */
    iREAL vSep[3] = {0.0, -2.0, 0.0};
    delta::contact::forces::springSphere(normal, 0.001, vSep, 2.0, 3.0, f, forc);
    CHECK(forc == 0.0);

    /* Mesh spring path with the same inputs is the same law. */
    iREAL posA[3] = {0.0, 0.0, 0.0}, posB[3] = {0.0, 0.0, 0.0};
    iREAL rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    iREAL inv[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    iREAL fMesh[3] = {0, 0, 0};
    iREAL forcMesh = 0.0;
    delta::contact::forces::spring(normal, posA, depth, vij, posA, posB,
                                   posA, posB, 2.0, 3.0, rot, rot, inv, inv,
                                   fMesh, forcMesh);
    CHECK_NEAR(forcMesh, expected, 1e-9);
    CHECK_NEAR(fMesh[1], expected, 1e-9);

    delta::contact::forces::setParams(saved);
  }

  /* ---- 3. friction clamp, torque accumulation, point metadata -------- */
  {
    const delta::core::ContactParams saved = delta::contact::forces::params();
    delta::core::ContactParams p;
    p.spring = 1000.0;
    p.dashpot = 0.0;
    p.friction = 0.5;
    delta::contact::forces::setParams(p);

    iREAL posA[3] = {0, 0, 0}, posB[3] = {0, -0.04, 0};
    iREAL ang[3] = {0, 0, 0};
    iREAL linA[3] = {10.0, 0.0, 0.0}, linB[3] = {9.5, 0.0, 0.0};
    iREAL inv[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    iREAL rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    contactpoint cp;
    cp.x[0] = 0.0; cp.x[1] = -0.02; cp.x[2] = 0.0;
    cp.normal[0] = 0.0; cp.normal[1] = 1.0; cp.normal[2] = 0.0;
    cp.depth = 0.01;
    cp.friction = true;
    cp.manifoldCount = 1;
    std::vector<contactpoint> pts(1, cp);
    iREAL force[3] = {0, 0, 0}, torque[3] = {0, 0, 0};
    delta::contact::forces::getContactsForces(
        pts, posA, posA, ang, ang, linA, 1.0, inv, rot, 3,
        posB, posB, ang, ang, linB, 1.0, inv, rot, 3,
        force, torque, true);
    const iREAL fn = p.spring * cp.depth;
    const iREAL rawFt = p.friction * 0.5 * fn;
    CHECK_NEAR(force[0], -rawFt, 1e-12);
    CHECK_NEAR(force[1], fn, 1e-12);
    CHECK_NEAR(force[2], 0.0, 1e-12);
    CHECK_NEAR(torque[2], -0.02 * rawFt, 1e-12);

    /* Fast slip saturates at mu*|fn|, never mu*|v|*fn. */
    linA[0] = 100.0; linB[0] = 0.0;
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, ang, ang, linA, 1.0, inv, rot, 3,
        posB, posB, ang, ang, linB, 1.0, inv, rot, 3,
        force, torque, true);
    CHECK_NEAR(force[0], -p.friction * fn, 1e-12);

    /* Single mesh contact: off-centre arm produces torque = r x f. */
    iREAL lin0[3] = {0, 0, 0}, lin0b[3] = {0, 0, 0};
    cp.x[0] = 0.02; cp.x[1] = 0.0; cp.x[2] = 0.0;
    cp.normal[0] = 0.0; cp.normal[1] = 0.0; cp.normal[2] = 1.0;
    cp.friction = false;
    cp.depth = 0.01;
    pts[0] = cp;
    force[0] = force[1] = force[2] = 0.0;
    torque[0] = torque[1] = torque[2] = 0.0;
    delta::contact::forces::getContactsForces(
        pts, posA, posA, ang, ang, lin0, 1.0, inv, rot, 3,
        posB, posB, ang, ang, lin0b, 1.0, inv, rot, 3,
        force, torque, false);
    CHECK_NEAR(force[2], p.spring * cp.depth, 1e-12);
    CHECK_NEAR(torque[1], -0.02 * p.spring * cp.depth, 1e-12);

    delta::contact::forces::setParams(saved);
  }

  /* ---- 4. contactpoint construction baseline ------------------------- */
  {
    const iREAL xPA = 0.0, yPA = 0.0, zPA = 0.0;
    const iREAL xQB = 0.03, yQB = 0.04, zQB = 0.0;  /* distance 0.05 */
    contactpoint cp(xPA, yPA, zPA, 0.002, 7,
                    xQB, yQB, zQB, 0.003, 9, true);
    CHECK_NEAR(cp.x[0], 0.015, 1e-15);
    CHECK_NEAR(cp.x[1], 0.02, 1e-15);
    CHECK_NEAR(cp.normal[0], -0.6, 1e-15);
    CHECK_NEAR(cp.normal[1], -0.8, 1e-15);
    CHECK(cp.depth == 0.0);            /* no epsilon preload */
    CHECK(cp.master == 7 && cp.slave == 9);
    CHECK(cp.penetration == 1);
    CHECK(cp.friction == true);
    CHECK(cp.manifoldCount == 1);
    CHECK(cp.triangleA == -1 && cp.triangleB == -1);
    CHECK(cp.featureTypeA == delta::contact::ContactFeatureNone);
    for (int d = 0; d < 3; ++d)
    {
      CHECK_NEAR(cp.localAnchorA[d], cp.P[d], 0.0);
      CHECK_NEAR(cp.localAnchorB[d], cp.Q[d], 0.0);
    }
  }

  /* ---- 5. sphere-sphere narrowphase baseline ------------------------- */
  {
    const iREAL radius = 0.02;
    const std::vector<contactpoint> cs =
        delta::contact::detection::sphere(
            0.0, 0.0, 0.0, 2 * radius, 0.005, true, 1,
            0.035, 0.0, 0.0, 2 * radius, 0.005, true, 2);
    CHECK(cs.size() == 1u);
    CHECK_NEAR(cs[0].normal[0], -1.0, 1e-15);
    CHECK_NEAR(cs[0].depth, 0.005, 1e-15);
    CHECK_NEAR(cs[0].x[0], 0.0175, 1e-15);
    CHECK(cs[0].featureTypeA == delta::contact::ContactFeatureSphere);
    CHECK(cs[0].featureTypeB == delta::contact::ContactFeatureSphere);
  }

  /* ---- 6. full triangulated inertia tensor on every mesh path -------- */
  {
    std::vector<iREAL> x, y, z;
    makeAsymmetricTetra(x, y, z);

    iREAL physMass = 0.0, physCenter[3] = {0, 0, 0}, physI[9] = {0};
    computeInertia(x, y, z, MaterialType::WOOD, physMass, physCenter, physI);
    CHECK(physMass > 0.0);
    const iREAL offDiag =
        std::fabs(physI[1]) + std::fabs(physI[2]) + std::fabs(physI[5]);
    CHECK(offDiag > 1e-6);  /* otherwise this would not prove tensor wiring */

    iREAL physInv[9] = {0};
    computeInverseInertia(physI, physInv, false);

    /* 6a. Object mesh constructor. */
    {
      Mesh mesh(x, y, z);
      std::array<iREAL, 3> centre = {{0.0, 0.0, 0.0}};
      Object obj("mesh", 1, &mesh, centre, MaterialType::WOOD,
                 false, true, true, 0.002,
                 {{0, 0, 0}}, {{0, 0, 0}});
      CHECK_NEAR(obj.getMass(), physMass, 1e-12 * physMass);
      const std::array<iREAL, 9> I = obj.getInertia();
      const std::array<iREAL, 9> inv = obj.getInverse();
      for (int k = 0; k < 9; ++k)
      {
        CHECK_NEAR(I[k], physI[k], 1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k])));
        CHECK_NEAR(inv[k], physInv[k], 1e-9 * std::max<iREAL>(1.0, std::fabs(physInv[k])));
      }
      /* Runtime record reads the same full tensor. */
      delta::core::data::ParticleRecord rec(obj);
      const std::array<iREAL, 9> rI = rec.getInertia();
      for (int k = 0; k < 9; ++k) CHECK_NEAR(rI[k], physI[k], 1e-12);
      CHECK_NEAR(rec.getMass(), physMass, 1e-12 * physMass);
    }

    /* 6b. Object::setMesh(Mesh&) path. */
    {
      Mesh mesh(x, y, z);
      Object obj;
      obj.setMesh(mesh);
      const std::array<iREAL, 9> I = obj.getInertia();
      CHECK_NEAR(obj.getMass(), physMass, 1e-12 * physMass);
      for (int k = 0; k < 9; ++k)
        CHECK_NEAR(I[k], physI[k], 1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k])));
    }

    /* 6b2. Object::setMesh(x, y, z) triangle-soup overload. */
    {
      Object obj;
      obj.setMesh(x, y, z);
      const std::array<iREAL, 9> I = obj.getInertia();
      const std::array<iREAL, 9> inv = obj.getInverse();
      CHECK_NEAR(obj.getMass(), physMass, 1e-12 * physMass);
      for (int k = 0; k < 9; ++k)
      {
        CHECK_NEAR(I[k], physI[k], 1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k])));
        CHECK_NEAR(inv[k], physInv[k], 1e-9 * std::max<iREAL>(1.0, std::fabs(physInv[k])));
      }
    }

    /* 6c. BodySpec::withMesh + density rescale + full-tensor impulse. */
    {
      Mesh mesh(x, y, z);
      const iREAL density = 1000.0;
      const iREAL ratio = density / 20000.0;  /* WOOD density */
      delta::core::BodySpec spec =
          delta::core::BodySpec::withMesh(&mesh, {{0, 0, 0}}).density(density);
      const std::array<iREAL, 3> tau = {{0.5, 3.0, -1.0}};
      const iREAL duration = 0.25;
      const iREAL duration0 = duration;
      delta::core::BodySpec& kickedRef = spec.angularImpulse(tau, duration0);
      const delta::core::BodySpec kicked = kickedRef;
      const std::array<iREAL, 9> tensor = kicked.inertiaTensor();
      for (int k = 0; k < 9; ++k)
        CHECK_NEAR(tensor[k], physI[k] * ratio,
                   1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k] * ratio)));

      iREAL scaledI[9], scaledInv[9];
      for (int k = 0; k < 9; ++k) scaledI[k] = physI[k] * ratio;
      computeInverseInertia(scaledI, scaledInv, false);
      const iREAL scaled[3] = {tau[0] * duration, tau[1] * duration,
                               tau[2] * duration};
      const iREAL expW[3] = {
          scaledInv[0] * scaled[0] + scaledInv[3] * scaled[1] +
              scaledInv[6] * scaled[2],
          scaledInv[1] * scaled[0] + scaledInv[4] * scaled[1] +
              scaledInv[7] * scaled[2],
          scaledInv[2] * scaled[0] + scaledInv[5] * scaled[1] +
              scaledInv[8] * scaled[2]};
      const std::array<iREAL, 3>& w = kicked.velocity();
      /* velocity() is linear; angular velocity is not exposed by BodySpec, so
       * recover it through the built Object. */
      Object built = kicked.build();
      CHECK_NEAR(built.getMass(), physMass * ratio, 1e-12 * physMass);
      const std::array<iREAL, 9> builtI = built.getInertia();
      for (int k = 0; k < 9; ++k)
        CHECK_NEAR(builtI[k], physI[k] * ratio,
                   1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k] * ratio)));
      const std::array<iREAL, 3> wa = built.getAngularVelocity();
      (void)w;
      for (int d = 0; d < 3; ++d)
        CHECK_NEAR(wa[d], expW[d], 1e-9 * std::max<iREAL>(1.0, std::fabs(expW[d])));

      /* Full-tensor direction differs from the scalar mean-approximation. */
      const iREAL scalarMean = (physI[0] + physI[4] + physI[8]) * ratio / 3.0;
      const iREAL scalarW[3] = {tau[0] * duration / scalarMean,
                                tau[1] * duration / scalarMean,
                                tau[2] * duration / scalarMean};
      iREAL diff = 0.0;
      for (int d = 0; d < 3; ++d) diff += std::fabs(wa[d] - scalarW[d]);
      CHECK(diff > 1e-6);
    }

  /* ---- 6c2. BodySpec::mesh(path) STL load path ----------------------- */
  {
    const std::string path = "/tmp/delta_phase4_tetra.stl";
    writeBinaryStlFromSoup(path, x, y, z);
    const iREAL diagonal = std::sqrt(1.0 + 4.0 + 9.0);
    const iREAL density = 1000.0;
    const iREAL ratio = density / 20000.0;  /* WOOD material density */
    const delta::core::BodySpec spec =
        delta::core::BodySpec::mesh(path, {{0.0, 0.0, 0.0}}, diagonal)
            .density(density);
    const std::array<iREAL, 9> tensor = spec.inertiaTensor();
    for (int k = 0; k < 9; ++k)
      CHECK_NEAR(tensor[k], physI[k] * ratio,
                 1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k] * ratio)));
    Object built = spec.build();
    CHECK_NEAR(built.getMass(), physMass * ratio, 1e-9 * physMass * ratio);
    const std::array<iREAL, 9> oi = built.getInertia();
    for (int k = 0; k < 9; ++k)
      CHECK_NEAR(oi[k], physI[k] * ratio,
                 1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k] * ratio)));
  }

  /* ---- 6d. mBFCp load-time convex obstacle + sphere paths ------------ */
  {
    const std::string path = "/tmp/delta_phase4_bodies.mbfcp";
    writeTetraMbfcp(path);
    std::vector<Object> bodies;
    const delta::core::io::Scenario scene =
        delta::core::io::readmbfcp(path, bodies, 0.002);
    CHECK(scene.bodyCount == 2);
    CHECK(bodies.size() == 2u);

    /* Convex obstacle: full tensor from Mesh, inverse zeroed. */
    CHECK(bodies[0].getIsObstacle());
    CHECK_NEAR(bodies[0].getMass(), physMass, 1e-9 * physMass);
    const std::array<iREAL, 9> oi = bodies[0].getInertia();
    const std::array<iREAL, 9> oinv = bodies[0].getInverse();
    for (int k = 0; k < 9; ++k)
    {
      CHECK_NEAR(oi[k], physI[k], 1e-9 * std::max<iREAL>(1.0, std::fabs(physI[k])));
      CHECK_NEAR(oinv[k], 0.0, 0.0);
    }

    /* Sphere: density-scaled analytic solid-sphere tensor and inverse. */
    const iREAL radius = 0.02;
    const iREAL sphereMass = 1000.0 * (4.0 / 3.0) * kPi *
                             radius * radius * radius;
    const iREAL I = 0.4 * sphereMass * radius * radius;
    CHECK_NEAR(bodies[1].getMass(), sphereMass, 1e-12 * sphereMass);
    const std::array<iREAL, 9> si = bodies[1].getInertia();
    const std::array<iREAL, 9> sinv = bodies[1].getInverse();
    for (int k = 0; k < 9; ++k)
    {
      const bool diag = (k == 0 || k == 4 || k == 8);
      CHECK_NEAR(si[k], diag ? I : 0.0, 1e-9 * I);
      CHECK_NEAR(sinv[k], diag ? 1.0 / I : 0.0, 1e-9 / I);
    }
  }

  }

  /* ---- 7. sphere path analytic solid-sphere tensor ------------------- */
  {
    const iREAL radius = 0.1;
    const iREAL density = 1000.0;
    const delta::core::BodySpec spec =
        delta::core::BodySpec::sphere({{0.3, 0.2, 0.1}}, radius).density(density);
    const iREAL mass = density * (4.0 / 3.0) * kPi * radius * radius * radius;
    const iREAL I = 0.4 * mass * radius * radius;
    const std::array<iREAL, 9> t = spec.inertiaTensor();
    for (int k = 0; k < 9; ++k)
      CHECK_NEAR(t[k], (k == 0 || k == 4 || k == 8) ? I : 0.0, 1e-12);

    Object built = spec.build();
    CHECK_NEAR(built.getMass(), mass, 1e-12 * mass);
    const std::array<iREAL, 9> oi = built.getInertia();
    const std::array<iREAL, 9> oinv = built.getInverse();
    for (int k = 0; k < 9; ++k)
    {
      CHECK_NEAR(oi[k], (k == 0 || k == 4 || k == 8) ? I : 0.0, 1e-9 * I);
      CHECK_NEAR(oinv[k], (k == 0 || k == 4 || k == 8) ? (1.0 / I) : 0.0,
                 1e-9 / I);
    }
    delta::core::data::ParticleRecord rec(built);
    const std::array<iREAL, 9> ri = rec.getInertia();
    for (int k = 0; k < 9; ++k)
      CHECK_NEAR(ri[k], (k == 0 || k == 4 || k == 8) ? I : 0.0, 1e-12 * I);
  }

  std::printf("contact_law_baseline_test OK: contact law and full inertia wiring pinned\n");
  return 0;
}
