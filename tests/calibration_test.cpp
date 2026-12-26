/*
 * Phase 3 contact-law calibration tests (one executable, cases by argv[1]):
 *   restitution_drop  physical E/L -> kn and restitution -> damping ratio;
 *                     a ball dropped on a floor rebounds with target e
 *   inclined_plane    mu_s/mu_d calibration: slope below static threshold
 *                     sticks, disturbed contact above dynamic threshold slides
 *   angle_of_repose   deterministic rolling-friction surrogate: spinning sphere
 *                     on a floor spins down with mu_r and keeps spinning at 0
 *   dt_stability      shared helper and Engine enforce
 *                     dt <= fraction * sqrt(m_eff / k_n)
 *
 * CHECK() rather than assert() because Release builds define -DNDEBUG.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "core/BodySpec.h"
#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "core/io/read.h"
#include "dim3/backends/serial/Engine.h"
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

namespace {

const iREAL kPi = 3.14159265358979323846;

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

/* ---- 1. restitution drop ball + Young's-modulus stiffness --------------- */
iREAL dropBallRebound(iREAL restitution)
{
  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.youngModulus = 1.0e5;          /* E*L = 1e5 * 1.0 = 1e5 N/m */
  p.characteristicSize = 1.0;
  p.restitution = restitution;
  p.friction = 0.0;
  p.stabilityFraction = 0.2;
  delta::contact::forces::setParams(p);

  const iREAL radius = 0.05;
  const iREAL eps = 0.0;
  const iREAL ballMass = 1.0;
  const iREAL floorTop = 0.1;
  const iREAL vIn = 1.0;
  std::vector<DeltaObject> bodies;
  bodies.push_back(meshBody(makeBoxMesh(2.0, 2.0, 0.1, 0.0),
                            {{0.0, 0.0, 0.0}}, 1, true, eps, 10.0));
  DeltaObject ball("sphere", radius, 2,
                   {{0.5, -0.4, floorTop + radius - 1e-7}},
                   delta::geometry::material::MaterialType::WOOD,
                   false, false, true, eps, {{0.0, 0.0, -vIn}}, {{0.0, 0.0, 0.0}});
  ball.setMass(ballMass);
  bodies.push_back(ball);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  const iREAL dt = 2.0e-5;
  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Sphere, dt, {{0.0, 0.0, 0.0}}));

  iREAL vMaxUp = 0.0;
  for (int step = 0; step < 2000; ++step)
  {
    engine.iterate();
    const iREAL vz = engine.getParticleRecords()[1]._linearVelocity[2];
    if (vz > vMaxUp) vMaxUp = vz;
  }
  delta::contact::forces::setParams(saved);
  return vMaxUp;
}


void testScenarioCalibrationConfig()
{
  const char* path = "calibration_scenario.mbfcp";
  {
    std::ofstream out(path);
    out << "SURFACE_MATERIALS:\t1\nSURF1:\tANY\nSURF2:\tANY\n"
        << "MODEL:\tSPRING_DASHPOT\nFRICTION:\t0.25\nCOHESION:\t0\n"
        << "SPRING:\t2e+05\nDASHPOT:\t-1\nSTATIC_FRICTION:\t0.6\n"
        << "DYNAMIC_FRICTION:\t0.3\nROLLING_FRICTION:\t0.05\n"
        << "RESTITUTION:\t0.4\n\n"
        << "BULK_MATERIALS:\t1\nLABEL:\tBULK_MATERIAL_0\nMODEL:\tKIRCHHOFF\n"
        << "YOUNG:\t1e+09\nPOISSON:\t0.25\nDENSITY:\t1000\n\n"
        << "GRAVITY:\nCONSTANT:\t0\nCONSTANT:\t0\nCONSTANT:\t-10\n\n"
        << "BODIES:\t1\n\nID:\t1\nLABEL:\t(null)\nKINEMATICS:\tRIGID\n"
        << "BULK_MATERIAL:\tBULK_MATERIAL_0\nSHAPES:\t1\nSPHERES:\t1\n"
        << "CENTER:\t0  0  0\nRADIUS:\t0.02\nSURFID:\t1\n"
        << "VELOCITY: 0 0 0 0 0 0\nFORCES:\t0\n\nCONSTRAINTS:\t0\n";
  }
  std::vector<DeltaObject> bodies;
  const delta::core::io::Scenario sc =
      delta::core::io::readmbfcp(path, bodies, 0.001);
  CHECK(sc.bodyCount == 1);
  CHECK(sc.surface.friction == 0.25);
  CHECK(sc.surface.spring == 2.0e5);
  CHECK(sc.surface.staticFriction == 0.6);
  CHECK(sc.surface.dynamicFriction == 0.3);
  CHECK(sc.surface.rollingFriction == 0.05);
  CHECK(sc.surface.restitution == 0.4);
  CHECK(sc.bulk.young == 1.0e9);
  CHECK(sc.gravity[2] == -10.0);
  std::remove(path);
}

void testRestitutionDrop()
{
  /* Mapping functions and resolved fields. */
  CHECK_NEAR(delta::core::normalStiffnessFromYoung(1.0e9, 0.04), 4.0e7, 1.0);
  const iREAL eTarget = 0.5;
  const iREAL zeta = delta::core::dampingRatioFromRestitution(eTarget);
  CHECK(zeta > 0.0 && zeta < 1.0);
  CHECK_NEAR(delta::core::restitutionFromDampingRatio(zeta), eTarget, 1e-12);
  /* Linear spring-dashpot damping ratio convention: zeta = 0.5 -> e~0.163. */
  CHECK_NEAR(delta::core::restitutionFromDampingRatio(0.5),
             std::exp(-0.5 * kPi / std::sqrt(1.0 - 0.25)), 1e-12);

  delta::core::ContactParams p;
  p.youngModulus = 2.0e7;
  p.characteristicSize = 0.01;
  p.restitution = 0.4;
  p.staticFriction = 0.7;
  p.dynamicFriction = 0.3;
  CHECK_NEAR(p.resolvedNormalStiffness(), 2.0e5, 1e-9);
  CHECK_NEAR(p.resolvedDampingRatio(),
             delta::core::dampingRatioFromRestitution(0.4), 1e-12);
  CHECK_NEAR(p.resolvedStaticFriction(), 0.7, 0.0);
  CHECK_NEAR(p.resolvedDynamicFriction(), 0.3, 0.0);

  /* Defaults stay on the legacy coefficients. */
  const delta::core::ContactParams d;
  CHECK_NEAR(d.resolvedNormalStiffness(), 2.0e5, 0.0);
  CHECK_NEAR(d.resolvedDampingRatio(), 0.5, 0.0);
  CHECK_NEAR(d.resolvedStaticFriction(), 0.5, 0.0);
  CHECK_NEAR(d.resolvedDynamicFriction(), 0.5, 0.0);

  const iREAL vIn = 1.0;
  const iREAL e50 = dropBallRebound(0.5);
  const iREAL e80 = dropBallRebound(0.8);
  std::printf("restitution_drop: e=0.5 -> rebound %.4f; e=0.8 -> rebound %.4f\n",
              e50 / vIn, e80 / vIn);
  CHECK(std::fabs(e50 / vIn - 0.5) < 0.06);
  CHECK(std::fabs(e80 / vIn - 0.8) < 0.06);
  CHECK(e80 > e50);

  testScenarioCalibrationConfig();
}

/* ---- 2. inclined plane with calibrated mu_s / mu_d ---------------------- */
struct SlopeResult
{
  iREAL downhillDisplacement = 0.0;
  iREAL finalDownhillSpeed = 0.0;
};

SlopeResult runCalibratedSlope(iREAL theta, iREAL muS, iREAL muD,
                               iREAL initialSpeed, int steps)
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
  p.friction = 0.5;
  p.staticFriction = muS;
  p.dynamicFriction = muD;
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
  block.setLinearVelocity({{downhill[0] * initialSpeed, 0.0,
                            downhill[2] * initialSpeed}});
  iREAL zeroInverse[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
  block.setInverse(zeroInverse);
  bodies.push_back(block);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  const iREAL dt = 2e-4;
  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Convex, dt, {{0.0, 0.0, -10.0}}));

  for (int i = 0; i < steps; ++i) engine.iterate();
  std::vector<delta::core::data::ParticleRecord>& recs =
      engine.getParticleRecords();
  const std::array<iREAL, 3>& pos = recs[1]._centre;
  SlopeResult out;
  out.downhillDisplacement = (pos[0] - blockCentre[0]) * downhill[0] +
                             (pos[1] - blockCentre[1]) * downhill[1] +
                             (pos[2] - blockCentre[2]) * downhill[2];
  out.finalDownhillSpeed = recs[1]._linearVelocity[0] * downhill[0] +
                           recs[1]._linearVelocity[1] * downhill[1] +
                           recs[1]._linearVelocity[2] * downhill[2];
  delta::contact::forces::setParams(saved);
  return out;
}

void testInclinedPlane()
{
  /* tan(20 deg) = 0.364: below mu_s=0.8 so a resting block sticks (including
   * the undamped tangential-spring overshoot from zero displacement), above
   * mu_d=0.25 so a disturbed, sliding contact keeps moving downhill. */
  const iREAL theta = 20.0 * kPi / 180.0;
  const SlopeResult rest = runCalibratedSlope(theta, 0.8, 0.25, 0.0, 1000);
  const SlopeResult moved = runCalibratedSlope(theta, 0.8, 0.25, 0.5, 500);
  std::printf("inclined_plane: rest d=%.5g v=%.4g; disturbed d=%.5g v=%.4g\n",
              rest.downhillDisplacement, rest.finalDownhillSpeed,
              moved.downhillDisplacement, moved.finalDownhillSpeed);
  CHECK(std::fabs(rest.downhillDisplacement) < 0.008);
  CHECK(std::fabs(rest.finalDownhillSpeed) < 0.03);

  CHECK(moved.downhillDisplacement > 0.05);
  CHECK(moved.finalDownhillSpeed > 0.5);  /* tan(theta) > mu_d: accelerates */
  CHECK(std::fabs(rest.downhillDisplacement) < moved.downhillDisplacement * 0.2);

  /* Dynamic friction sets the sliding deceleration once mu_d > tan(theta). */
  const SlopeResult grabbed = runCalibratedSlope(theta, 0.8, 0.45, 0.5, 500);
  /* mu_d=0.45 > 0.364: the block decelerates after entering the sliding state.
   * With only a short window it must travel less than the mu_d=0.25 case. */
  CHECK(grabbed.downhillDisplacement < moved.downhillDisplacement);
  std::printf("inclined_plane: mu_d=0.45 disturbed d=%.5g v=%.4g\n",
              grabbed.downhillDisplacement, grabbed.finalDownhillSpeed);
}

/* ---- 3. rolling-friction angle-of-repose surrogate ---------------------- */
iREAL runSpinningSphere(iREAL rollingFriction, int steps)
{
  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 2.0e5;
  p.dashpot = 0.5;
  p.friction = 0.5;
  p.frictionLaw = delta::core::ContactLaw::PersistentTangentialSpring;
  p.rollingFriction = rollingFriction;
  delta::contact::forces::setParams(p);

  const iREAL radius = 0.05;
  const iREAL eps = 0.002;
  const iREAL floorTop = 0.1;
  std::vector<DeltaObject> bodies;
  bodies.push_back(meshBody(makeBoxMesh(2.0, 2.0, 0.1, 0.0),
                            {{0.0, 0.0, 0.0}}, 1, true, eps, 10.0));
  DeltaObject sphere = delta::core::BodySpec::sphere(
                           {{0.5, -0.4, floorTop + radius - 0.001}}, radius)
                           .id(2)
                           .epsilon(eps)
                           .density(1000.0)
                           .frictionless()
                           .angularVelocity({{6.0, 0.0, 0.0}})
                           .build();
  bodies.push_back(sphere);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  const iREAL dt = 1.0e-4;
  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Sphere, dt, {{0.0, 0.0, -10.0}}));
  /* Keep the sphere in contact over the run; the normal spring settles under
   * gravity while the spin axis stays parallel to the floor (no translation). */
  for (int step = 0; step < steps; ++step) engine.iterate();
  const iREAL omegaX = engine.getParticleRecords()[1]._angularVelocity[0];
  delta::contact::forces::setParams(saved);
  return omegaX;
}

void testAngleOfReposeSurrogate()
{
  const iREAL omegaNoRoll = runSpinningSphere(0.0, 400);
  const iREAL omegaRoll = runSpinningSphere(0.5, 400);
  std::printf("angle_of_repose surrogate: omega_x no-roll=%.4f with-roll=%.4f\n",
              omegaNoRoll, omegaRoll);
  CHECK_NEAR(omegaNoRoll, 6.0, 1e-6);
  CHECK(omegaRoll < 0.6 * omegaNoRoll);
  CHECK(std::fabs(omegaRoll) < omegaNoRoll);

  /* Direct contact torque: rolling resistance is mu_r * R * fn opposing
   * relative angular velocity, and zero when mu_r is zero. */
  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = 1000.0;
  p.dashpot = 0.0;
  p.friction = 0.0;
  p.rollingFriction = 0.5;
  delta::contact::forces::setParams(p);

  iREAL posA[3] = {0, 0, 0}, posB[3] = {0, 0, -0.1};
  iREAL angA[3] = {4.0, 0, 0}, angB[3] = {0, 0, 0};
  iREAL lin[3] = {0, 0, 0}, inv[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
  iREAL rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  delta::contact::contactpoint cp;
  cp.x[0] = 0.0; cp.x[1] = 0.0; cp.x[2] = -0.05;
  cp.normal[0] = 0.0; cp.normal[1] = 0.0; cp.normal[2] = 1.0;
  cp.depth = 0.01;
  cp.friction = false;
  std::vector<delta::contact::contactpoint> pts(1, cp);
  iREAL force[3] = {0, 0, 0}, torque[3] = {0, 0, 0};
  delta::contact::forces::getContactsForces(
      pts, posA, posA, angA, angA, lin, 1.0, inv, rot, 1,
      posB, posB, angB, angB, lin, 1.0, inv, rot, 2,
      force, torque, true);
  const iREAL fn = p.spring * cp.depth;
  const iREAL expectedRoll = -p.rollingFriction * 0.05 * fn;
  CHECK_NEAR(torque[0], expectedRoll, 1e-12);
  CHECK_NEAR(torque[1], 0.0, 1e-12);
  CHECK_NEAR(torque[2], 0.0, 1e-12);
  delta::contact::forces::setParams(saved);
}

/* ---- 4. explicit stability bound dt <= fraction*sqrt(m_eff/k_n) --------- */
void testDtStability()
{
  const iREAL kn = 1.0e5;
  const iREAL mEff = 2.0;
  const iREAL fraction = 0.1;
  const iREAL bound = delta::core::contactStabilityStep(kn, mEff, fraction);
  CHECK_NEAR(bound, fraction * std::sqrt(mEff / kn), 1e-15);
  CHECK(!std::isfinite(delta::core::contactStabilityStep(kn, 0.0, fraction)));
  CHECK(!std::isfinite(delta::core::contactStabilityStep(0.0, mEff, fraction)));

  const delta::core::ContactParams saved = delta::contact::forces::params();
  delta::core::ContactParams p;
  p.spring = kn;
  p.dashpot = 0.0;
  p.friction = 0.0;
  p.stabilityFraction = fraction;
  delta::contact::forces::setParams(p);

  const iREAL radius = 0.05;
  const iREAL eps = 0.0;
  const iREAL depth = 0.01;
  const iREAL mass = 1.0;
  std::vector<DeltaObject> bodies;
  bodies.push_back(meshBody(makeBoxMesh(1.0, 1.0, 0.1, 0.0),
                            {{0.0, 0.0, 0.0}}, 1, true, eps, 10.0));
  DeltaObject ball("sphere", radius, 2,
                   {{0.5, -0.4, 0.1 + radius - depth}},
                   delta::geometry::material::MaterialType::WOOD,
                   false, false, true, eps, {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  ball.setMass(mass);
  bodies.push_back(ball);

  const std::array<iREAL, 6> boundary = {{-10, -10, -10, 10, 10, 10}};
  const iREAL configuredDt = 1.0e-2;  /* deliberately unstable */
  delta::core::Engine engine(
      bodies, boundary, metaFor(CollisionModel::Sphere, configuredDt,
                                {{0.0, 0.0, 0.0}}));
  engine.iterate();

  const iREAL usedDt = engine.getState().getStepSize();
  const iREAL expectedBound =
      delta::core::contactStabilityStep(kn, mass, fraction);
  CHECK(usedDt <= expectedBound + 1e-15);
  CHECK_NEAR(usedDt, expectedBound, 1e-12);
  CHECK(usedDt < configuredDt * 0.05);

  /* The velocity increment uses the capped step: fn = kn*depth, dv = fn*dt/m. */
  const iREAL vz = engine.getParticleRecords()[1]._linearVelocity[2];
  CHECK_NEAR(vz, kn * depth * expectedBound / mass, 1e-9);

  /* Calibrated Young's modulus lowers the bound consistently. */
  p.spring = kn;
  p.youngModulus = 1.0e6;
  p.characteristicSize = 0.01;        /* E*L = 1e4, stiffer than kn=1e5? no */
  p.characteristicSize = 1.0;         /* E*L = 1e6, stiffer than kn */
  delta::contact::forces::setParams(p);
  const iREAL calibratedKn = p.resolvedNormalStiffness();
  CHECK_NEAR(calibratedKn, 1.0e6, 1e-6);
  delta::core::Engine stiff(
      bodies, boundary, metaFor(CollisionModel::Sphere, configuredDt,
                                {{0.0, 0.0, 0.0}}));
  stiff.iterate();
  const iREAL stiffDt = stiff.getState().getStepSize();
  CHECK_NEAR(stiffDt, delta::core::contactStabilityStep(calibratedKn, mass, fraction),
             1e-12);
  CHECK(stiffDt < usedDt);

  delta::contact::forces::setParams(saved);
}

}  // namespace

int main(int argc, char** argv)
{
  const std::string which = argc > 1 ? argv[1] : "";
  if (which == "restitution_drop") {testRestitutionDrop();}
  else if (which == "inclined_plane") {testInclinedPlane();}
  else if (which == "angle_of_repose") {testAngleOfReposeSurrogate();}
  else if (which == "dt_stability") {testDtStability();}
  else
  {
    std::fprintf(stderr,
                 "usage: %s restitution_drop|inclined_plane|angle_of_repose|dt_stability\n",
                 argv[0]);
    return 2;
  }
  std::printf("calibration_test OK: %s\n", which.c_str());
  return 0;
}
