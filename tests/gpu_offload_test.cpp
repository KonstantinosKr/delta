/*
 * GPU offload backend coverage and compile-time switch checks.
 *
 * With DELTA_ENABLE_GPU=OFF this target only verifies that the GPU backend is
 * compiled out and the existing serial build is unaffected. With
 * DELTA_ENABLE_GPU=ON it runs the sphere-only GpuDemEngine against the serial
 * Engine reference on small scenes, checks repeated-run determinism, exercises
 * multi-step stability, and confirms the OpenMP backend selection.
 *
 * This container has no physical GPU: the ctest environment sets
 * OMP_TARGET_OFFLOAD=disabled so runtime validation executes the OpenMP host
 * fallback path. The ON build itself compiles the target regions for nvptx-none
 * (the compile check for the offload target).
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/geometry/material.h"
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

using delta::world::structure::Object;
using delta::geometry::material::MaterialType;

namespace {

iREAL sphereMass(iREAL radius, iREAL density = 20000.0)
{
  return density * (4.0 / 3.0) * 3.14159265358979323846 * radius * radius * radius;
}

Object makeSphere(int id, iREAL radius, iREAL x, iREAL y, iREAL z,
                  iREAL vx, iREAL vy, iREAL vz,
                  iREAL wx, iREAL wy, iREAL wz,
                  iREAL epsilon = 0.004, bool friction = true)
{
  Object o("sphere", radius, id, {{x, y, z}}, MaterialType::WOOD,
           false, friction, true, epsilon, {{vx, vy, vz}}, {{wx, wy, wz}});
  o.setMass(sphereMass(radius));
  return o;
}

/* Small overlapping, shearing sphere cluster: contacts exist immediately and
 * relative tangential velocities spin the bodies, exercising the normal
 * spring-dashpot, persistent Coulomb friction and torque/orientation update. */
std::vector<Object> makeCluster()
{
  std::vector<Object> objects;
  objects.push_back(makeSphere(0, 0.020, 0.460, 0.500, 0.500,
                               0.03, 0.02, -0.01, 0.0, 2.0, 0.0));
  objects.push_back(makeSphere(1, 0.020, 0.495, 0.500, 0.500,
                               -0.01, -0.01, 0.02, 1.0, 0.0, 3.0));
  objects.push_back(makeSphere(2, 0.020, 0.480, 0.525, 0.500,
                               0.00, -0.02, 0.00, 0.0, 0.0, -2.0));
  objects.push_back(makeSphere(3, 0.015, 0.470, 0.478, 0.506,
                               0.01, 0.01, 0.01, 2.0, 1.0, 0.0));
  objects.push_back(makeSphere(4, 0.025, 0.515, 0.512, 0.488,
                               -0.02, 0.00, 0.00, 0.0, 1.0, 0.0));
  return objects;
}

delta::core::data::Meta::Simulation baseMeta(iREAL dt, bool gravity)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = delta::core::data::Meta::CollisionModel::Sphere;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = gravity;
  meta.gravityVector = {{0.0, 0.0, -9.8}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

void checkFinite(const delta::core::data::ParticleRecord& r)
{
  for (int d = 0; d < 3; ++d)
  {
    CHECK(std::isfinite(r._centre[d]));
    CHECK(std::isfinite(r._centreOfMass[d]));
    CHECK(std::isfinite(r._linearVelocity[d]));
    CHECK(std::isfinite(r._angularVelocity[d]));
    CHECK(std::isfinite(r._refAngularVelocity[d]));
  }
  for (int k = 0; k < 9; ++k) { CHECK(std::isfinite(r._orientation[k])); }
}

void compareRecords(const std::vector<delta::core::data::ParticleRecord>& ref,
                    const std::vector<delta::core::data::ParticleRecord>& got,
                    iREAL tol)
{
  CHECK(ref.size() == got.size());
  for (std::size_t i = 0; i < ref.size(); ++i)
  {
    checkFinite(ref[i]);
    checkFinite(got[i]);
    for (int d = 0; d < 3; ++d)
    {
      CHECK_NEAR(got[i]._centre[d], ref[i]._centre[d], tol);
      CHECK_NEAR(got[i]._centreOfMass[d], ref[i]._centreOfMass[d], tol);
      CHECK_NEAR(got[i]._linearVelocity[d], ref[i]._linearVelocity[d], tol);
      CHECK_NEAR(got[i]._angularVelocity[d], ref[i]._angularVelocity[d], tol);
      CHECK_NEAR(got[i]._refAngularVelocity[d], ref[i]._refAngularVelocity[d], tol);
    }
    for (int k = 0; k < 9; ++k)
      CHECK_NEAR(got[i]._orientation[k], ref[i]._orientation[k], tol);
  }
}

void makeCubeSoup(iREAL half, std::vector<iREAL>& xs,
                  std::vector<iREAL>& ys, std::vector<iREAL>& zs)
{
  const iREAL v[8][3] = {
    {-half,-half,-half}, { half,-half,-half},
    { half, half,-half}, {-half, half,-half},
    {-half,-half, half}, { half,-half, half},
    { half, half, half}, {-half, half, half}};
  const int quads[6][4] = {
    {0,3,2,1}, {4,5,6,7}, {0,1,5,4},
    {3,7,6,2}, {0,4,7,3}, {1,2,6,5}};
  xs.clear(); ys.clear(); zs.clear();
  for (int q = 0; q < 6; ++q)
  {
    const int a = quads[q][0], b = quads[q][1];
    const int c = quads[q][2], d = quads[q][3];
    const int tris[6] = {a,b,c, a,c,d};
    for (int k = 0; k < 6; ++k)
    {
      xs.push_back(v[tris[k]][0]);
      ys.push_back(v[tris[k]][1]);
      zs.push_back(v[tris[k]][2]);
    }
  }
}

void makePrismSoup(int nsides, iREAL radius, iREAL halfHeight,
                   std::vector<iREAL>& xs,
                   std::vector<iREAL>& ys, std::vector<iREAL>& zs)
{
  const iREAL pi = 3.14159265358979323846;
  xs.clear(); ys.clear(); zs.clear();
  // Ring vertices: bottom B_i then top T_i.
  std::vector<iREAL> vx, vy, vz;
  for (int i = 0; i < nsides; ++i)
  {
    const iREAL a = (i + 0.5) * 2.0 * pi / nsides;
    const iREAL cx = radius * std::cos(a), sz = radius * std::sin(a);
    vx.push_back(cx); vy.push_back(sz); vz.push_back(-halfHeight);
  }
  for (int i = 0; i < nsides; ++i)
  {
    const iREAL a = (i + 0.5) * 2.0 * pi / nsides;
    const iREAL cx = radius * std::cos(a), sz = radius * std::sin(a);
    vx.push_back(cx); vy.push_back(sz); vz.push_back(halfHeight);
  }
  auto B = [&](int i) { return i; };
  auto T = [&](int i) { return nsides + i; };
  auto add = [&](int a, int b, int c) {
    xs.push_back(vx[a]); ys.push_back(vy[a]); zs.push_back(vz[a]);
    xs.push_back(vx[b]); ys.push_back(vy[b]); zs.push_back(vz[b]);
    xs.push_back(vx[c]); ys.push_back(vy[c]); zs.push_back(vz[c]);
  };
  // Side quads (outward winding).
  for (int i = 0; i < nsides; ++i)
  {
    const int j = (i + 1) % nsides;
    add(B(i), B(j), T(j));
    add(B(i), T(j), T(i));
  }
  // Top (+z) fan and bottom (-z) fan.
  for (int i = 1; i + 1 < nsides; ++i)
  {
    add(T(0), T(i), T(i + 1));
    add(B(0), B(i + 1), B(i));
  }
}

}  // namespace

#if defined(DELTA_ENABLE_GPU)
#if !defined(DELTA_GPU_BACKEND_OPENMP)
#error "DELTA_ENABLE_GPU=ON must define DELTA_GPU_BACKEND_OPENMP"
#endif
#include <omp.h>
#include "dim3/backends/gpu/GpuDemEngine.h"
#include "dim3/backends/gpu/GpuContactKernels.h"
#include "dim3/contact/detection/convex_narrowphase.h"
#include "dim3/geometry/structure/Mesh.h"

int main()
{
  const delta::core::ContactParams savedParams = delta::contact::forces::params();
  delta::core::ContactParams params;
  params.spring = 2.0e5;
  params.dashpot = 0.5;
  params.friction = 0.5;
  params.staticFriction = 0.6;
  params.dynamicFriction = 0.4;
  params.rollingFriction = 0.02;
  delta::contact::forces::setParams(params);

  const char* offloadEnv = std::getenv("OMP_TARGET_OFFLOAD");
  const int devices = omp_get_num_devices();
  std::printf("gpu_offload: DELTA_ENABLE_GPU=1 backend=%s OMP_TARGET_OFFLOAD=%s omp_devices=%d\n",
              delta::gpu::GpuDemEngine::backendName(),
              offloadEnv ? offloadEnv : "(unset)", devices);
  if (devices == 0)
  {
    std::printf("gpu_offload: no physical offload device; runtime uses OpenMP host fallback\n");
  }
  CHECK(std::strcmp(delta::gpu::GpuDemEngine::backendName(), "OPENMP") == 0);

  const std::array<iREAL, 6> boundary = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
  const int steps = 12;
  const iREAL dt = 1.0e-5;

  /* ---- 1. GPU vs serial Engine reference on the same small scene -------- */
  {
    const auto objects = makeCluster();
    const auto meta = baseMeta(dt, true);
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);

    bool sawContacts = false;
    bool sawAngularMotion = false;
    iREAL maxPosDiff = 0.0, maxVelDiff = 0.0, maxOriDiff = 0.0;
    for (int step = 0; step < steps; ++step)
    {
      serial.iterate();
      gpu.step();

      const std::size_t serialContacts = serial.getContactPairs().size();
      const std::size_t gpuContacts = gpu.contactPairCount();
      CHECK(serialContacts == gpuContacts);
      if (serialContacts > 0) { sawContacts = true; }

      auto& ref = serial.getParticleRecords();
      auto& got = gpu.getParticleRecords();
      CHECK(ref.size() == got.size());
      for (std::size_t i = 0; i < ref.size(); ++i)
      {
        checkFinite(ref[i]);
        checkFinite(got[i]);
        for (int d = 0; d < 3; ++d)
        {
          maxPosDiff = std::fmax(maxPosDiff, std::fabs(got[i]._centre[d] - ref[i]._centre[d]));
          maxPosDiff = std::fmax(maxPosDiff, std::fabs(got[i]._centreOfMass[d] - ref[i]._centreOfMass[d]));
          maxVelDiff = std::fmax(maxVelDiff, std::fabs(got[i]._linearVelocity[d] - ref[i]._linearVelocity[d]));
          maxVelDiff = std::fmax(maxVelDiff, std::fabs(got[i]._angularVelocity[d] - ref[i]._angularVelocity[d]));
          maxVelDiff = std::fmax(maxVelDiff, std::fabs(got[i]._refAngularVelocity[d] - ref[i]._refAngularVelocity[d]));
          CHECK_NEAR(got[i]._centre[d], ref[i]._centre[d], 1e-9);
          CHECK_NEAR(got[i]._centreOfMass[d], ref[i]._centreOfMass[d], 1e-9);
          CHECK_NEAR(got[i]._linearVelocity[d], ref[i]._linearVelocity[d], 1e-9);
          CHECK_NEAR(got[i]._angularVelocity[d], ref[i]._angularVelocity[d], 1e-9);
          CHECK_NEAR(got[i]._refAngularVelocity[d], ref[i]._refAngularVelocity[d], 1e-9);
          if (std::fabs(got[i]._refAngularVelocity[d]) > 1e-12 ||
              std::fabs(got[i]._angularVelocity[d]) > 1e-12)
          {
            sawAngularMotion = true;
          }
        }
        for (int k = 0; k < 9; ++k)
        {
          maxOriDiff = std::fmax(maxOriDiff, std::fabs(got[i]._orientation[k] - ref[i]._orientation[k]));
          CHECK_NEAR(got[i]._orientation[k], ref[i]._orientation[k], 1e-9);
        }
      }
      CHECK_NEAR(gpu.stepSize(), serial.getState().getStepSize(), 1e-15);
      CHECK_NEAR(gpu.maxForceMagnitude(), serial.getMaxForceMagnitude(), 1e-6);
    }
    CHECK(sawContacts);
    CHECK(sawAngularMotion);
    std::printf("gpu_offload: equivalence OK over %d steps (%zu particles), "
                "max diffs pos=%.3e vel=%.3e ori=%.3e\n",
                steps, objects.size(), maxPosDiff, maxVelDiff, maxOriDiff);
  }

  /* ---- 2. Boundary-wall response vs serial ----------------------------- */
  {
    const std::array<iREAL, 6> box = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
    std::vector<Object> objects;
    objects.push_back(makeSphere(0, 0.020, 0.025, 0.500, 0.500,
                                 -10.0, 0.30, 0.00, 0.0, 0.0, 2.0));
    objects.push_back(makeSphere(1, 0.020, 0.975, 0.500, 0.500,
                                 10.0, -0.20, 0.00, 0.0, 0.0, -1.0));
    const auto meta = baseMeta(1.0e-3, false);
    delta::core::Engine serial(objects, box, meta);
    delta::gpu::GpuDemEngine gpu(objects, box, meta);

    bool hitLowWall = false;
    bool hitHighWall = false;
    for (int step = 0; step < 5; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(serial.getContactPairs().size() == 0);
      CHECK(gpu.contactPairCount() == 0);
      auto& ref = serial.getParticleRecords();
      auto& got = gpu.getParticleRecords();
      compareRecords(ref, got, 1e-9);
      CHECK_NEAR(gpu.stepSize(), serial.getState().getStepSize(), 1e-15);
      CHECK_NEAR(gpu.maxForceMagnitude(), serial.getMaxForceMagnitude(), 1e-6);
      if (step == 0)
      {
        // A hit the low-x wall (negative approach -> reflected positive), B
        // hit the high-x wall (positive approach -> reflected negative).
        CHECK(got[0]._linearVelocity[0] > 0.0);
        CHECK(got[1]._linearVelocity[0] < 0.0);
        CHECK_NEAR(got[0]._centre[0], 0.020, 1e-12);
        CHECK_NEAR(got[1]._centre[0], 0.980, 1e-12);
        CHECK(gpu.maxForceMagnitude() > 1.0);
        hitLowWall = got[0]._linearVelocity[0] > 0.0;
        hitHighWall = got[1]._linearVelocity[0] < 0.0;
      }
    }
    CHECK(hitLowWall);
    CHECK(hitHighWall);
    std::printf("gpu_offload: boundary-wall equivalence OK (low+high walls hit)\n");
  }

  /* ---- 3. Shared global particle IDs ----------------------------------- */
  {
    std::vector<Object> objects;
    objects.push_back(makeSphere(0, 0.020, 0.480, 0.500, 0.500,
                                 0.01, 0.00, 0.00, 0.0, 0.0, 1.0));
    objects.push_back(makeSphere(0, 0.020, 0.495, 0.500, 0.500,
                                 -0.01, 0.01, 0.00, 0.0, 1.0, 0.0));
    objects.push_back(makeSphere(0, 0.020, 0.487, 0.510, 0.500,
                                 0.00, 0.00, 0.01, 0.0, 0.0, 0.0));
    const auto meta = baseMeta(1.0e-5, false);
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    bool sawSharedContacts = false;
    for (int step = 0; step < 5; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(serial.getContactPairs().size() == gpu.contactPairCount());
      CHECK(gpu.contactPairCount() == 1);  // all three share global id 0
      CHECK(gpu.contactCount() > gpu.contactPairCount());
      sawSharedContacts = true;
      compareRecords(serial.getParticleRecords(), gpu.getParticleRecords(), 1e-9);
      CHECK_NEAR(gpu.stepSize(), serial.getState().getStepSize(), 1e-15);
      CHECK_NEAR(gpu.maxForceMagnitude(), serial.getMaxForceMagnitude(), 1e-6);
    }
    CHECK(sawSharedContacts);
    std::printf("gpu_offload: shared-global-id contactPairCount OK (serial parity)\n");
  }

  /* ---- 4. Legacy velocity-damping friction law ------------------------- */
  {
    delta::core::ContactParams legacy = params;
    legacy.frictionLaw = delta::core::ContactLaw::LegacyVelocityDamping;
    delta::contact::forces::setParams(legacy);
    const auto objects = makeCluster();
    const auto meta = baseMeta(dt, true);
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    for (int step = 0; step < 5; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(serial.getContactPairs().size() == gpu.contactPairCount());
      compareRecords(serial.getParticleRecords(), gpu.getParticleRecords(), 1e-9);
      CHECK_NEAR(gpu.stepSize(), serial.getState().getStepSize(), 1e-15);
      CHECK_NEAR(gpu.maxForceMagnitude(), serial.getMaxForceMagnitude(), 1e-6);
    }
    delta::contact::forces::setParams(params);
    std::printf("gpu_offload: legacy friction law equivalence OK\n");
  }

  /* ---- 5. Explicit dt stability cap ------------------------------------ */
  {
    std::vector<Object> objects;
    objects.push_back(makeSphere(0, 0.020, 0.480, 0.500, 0.500,
                                 0.02, 0.00, 0.00, 0.0, 0.0, 0.0, 0.002));
    objects.push_back(makeSphere(1, 0.020, 0.495, 0.500, 0.500,
                                 -0.01, 0.01, 0.00, 0.0, 0.0, 0.0, 0.002));
    const auto meta = baseMeta(1.0e-2, false);  // larger than stability bound
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    for (int step = 0; step < 3; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(gpu.stepSize() < meta.dt);
      CHECK_NEAR(gpu.stepSize(), serial.getState().getStepSize(), 1e-15);
      compareRecords(serial.getParticleRecords(), gpu.getParticleRecords(), 1e-9);
      CHECK(serial.getContactPairs().size() == gpu.contactPairCount());
      CHECK_NEAR(gpu.maxForceMagnitude(), serial.getMaxForceMagnitude(), 1e-6);
    }
    std::printf("gpu_offload: stability dt-cap equivalence OK\n");
  }

  /* ---- 6. Rejected inputs (unsupported model / sphere-model mesh) ------- */
  {
    const auto objects = makeCluster();
    auto badMeta = baseMeta(dt, false);
    badMeta.modelScheme = delta::core::data::Meta::CollisionModel::Penalty;
    bool threwModel = false;
    try
    {
      delta::gpu::GpuDemEngine bad(objects, boundary, badMeta);
    }
    catch (const std::invalid_argument&)
    {
      threwModel = true;
    }
    CHECK(threwModel);

    std::vector<iREAL> xs, ys, zs;
    makeCubeSoup(0.05, xs, ys, zs);
    delta::geometry::mesh::Mesh mesh(xs, ys, zs);
    std::vector<Object> meshed;
    meshed.push_back(Object("mesh", 0, &mesh, {{0.5, 0.5, 0.5}},
                            MaterialType::WOOD, false, true, true, 0.01,
                            {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    bool threwMesh = false;
    try
    {
      delta::gpu::GpuDemEngine bad(meshed, boundary, baseMeta(dt, false));
    }
    catch (const std::invalid_argument&)
    {
      threwMesh = true;
    }
    CHECK(threwMesh);

    std::vector<Object> mixed = meshed;
    mixed.push_back(makeSphere(1, 0.020, 0.2, 0.5, 0.5,
                               0.0, 0.0, 0.0, 0.0, 0.0, 0.0));
    auto mixedMeta = baseMeta(dt, false);
    mixedMeta.modelScheme = delta::core::data::Meta::CollisionModel::Convex;
    bool threwMixed = false;
    try
    {
      delta::gpu::GpuDemEngine bad(mixed, boundary, mixedMeta);
    }
    catch (const std::invalid_argument&)
    {
      threwMixed = true;
    }
    CHECK(threwMixed);
    std::printf("gpu_offload: unsupported model / sphere-model mesh / mixed rejection OK\n");
  }

  /* ---- 6b. Device convex GJK/EPA and triangle-triangle narrowphase ------ */
  {
    delta::gpu::GpuParticle pa{};
    delta::gpu::GpuParticle pb{};
    for (int k = 0; k < 9; ++k) {pa.orientation[k] = pb.orientation[k] = (k % 4 == 0) ? 1.0 : 0.0;}
    pa.epsilon = 0.002; pb.epsilon = 0.002;
    pa.friction = pb.friction = 1;
    const double t[4][3] = {{0.0,0.0,0.0},{0.1,0.0,0.0},{0.0,0.1,0.0},{0.0,0.0,0.1}};
    delta::gpu::GpuPoint geom[8];
    for (int i = 0; i < 4; ++i)
    {
      geom[i].p[0] = t[i][0]; geom[i].p[1] = t[i][1]; geom[i].p[2] = t[i][2];
      geom[4 + i].p[0] = t[i][0] + 0.03;
      geom[4 + i].p[1] = t[i][1] + 0.02;
      geom[4 + i].p[2] = t[i][2] + 0.01;
    }
    delta::gpu::device::SupportBody sa;
    sa.p = &pa; sa.geom = geom; sa.offset = 0; sa.count = 4;
    delta::gpu::device::SupportBody sb;
    sb.p = &pb; sb.geom = geom; sb.offset = 4; sb.count = 4;
    const delta::gpu::device::DeviceConvexContact dev =
      delta::gpu::device::convexContactDevice(sa, sb);

    std::vector<iREAL> axyz, bxyz;
    for (int i = 0; i < 4; ++i)
    {
      axyz.push_back(t[i][0]); axyz.push_back(t[i][1]); axyz.push_back(t[i][2]);
      bxyz.push_back(t[i][0] + 0.03);
      bxyz.push_back(t[i][1] + 0.02);
      bxyz.push_back(t[i][2] + 0.01);
    }
    const delta::contact::detection::ConvexContact ref =
      delta::contact::detection::convexContact(
        delta::contact::detection::makeConvexBody(axyz),
        delta::contact::detection::makeConvexBody(bxyz));
    CHECK(dev.intersecting == ref.intersecting);
    CHECK_NEAR(dev.depth, ref.depth, 1e-10);
    CHECK_NEAR(dev.normal.v[0], ref.normal[0], 1e-9);
    CHECK_NEAR(dev.normal.v[1], ref.normal[1], 1e-9);
    CHECK_NEAR(dev.normal.v[2], ref.normal[2], 1e-9);

    /* Triangle-triangle path: two single triangles only interact when within
     * the combined epsilon margin. */
    pa.isMesh = 1; pb.isMesh = 1;
    pa.isConvex = pb.isConvex = 0;
    pa.triOffset = 0; pa.triCount = 3;
    pb.triOffset = 3; pb.triCount = 3;
    pa.epsilon = pb.epsilon = 0.001;
    pa.com[2] = 0.0; pb.com[2] = 1.0;
    pa.globalId = 0; pb.globalId = 1;
    delta::gpu::GpuPoint triGeom[6];
    const double triA[3][3] = {{0.0,0.0,0.0},{0.2,0.0,0.0},{0.0,0.2,0.0}};
    const double triB[3][3] = {{0.0,0.0,0.0005},{0.2,0.0,0.0005},{0.0,0.2,0.0005}};
    for (int i = 0; i < 3; ++i)
    {
      for (int d = 0; d < 3; ++d)
      {
        triGeom[i].p[d] = triA[i][d];
        triGeom[3 + i].p[d] = triB[i][d] - (d == 2 ? pb.com[2] : 0.0);
      }
    }
    delta::gpu::GpuNarrowContact out[8];
    const int hit = delta::gpu::device::narrowPhasePair(
      pa, pb, triGeom, 2, pa.epsilon + pb.epsilon, out, 8);
    CHECK(hit >= 1);
    for (int k = 0; k < hit; ++k)
    {
      CHECK_NEAR(out[k].normal[2], -1.0, 1e-6); /* B(+z) -> A(0) */
      CHECK_NEAR(out[k].depth, 0.0, 1e-12);
    }
    triGeom[3].p[2] = triGeom[4].p[2] = triGeom[5].p[2] = 0.1 - pb.com[2];
    const int miss = delta::gpu::device::narrowPhasePair(
      pa, pb, triGeom, 2, pa.epsilon + pb.epsilon, out, 8);
    CHECK(miss == 0);
    std::printf("gpu_offload: device GJK/EPA + triangle-triangle narrowphase OK\n");
  }

  /* ---- 6c. Convex cube-face manifold vs serial -------------------------- */
  {
    const iREAL h = 0.05;
    std::vector<iREAL> xsA, ysA, zsA, xsB, ysB, zsB;
    makeCubeSoup(h, xsA, ysA, zsA);
    makeCubeSoup(h, xsB, ysB, zsB);
    delta::geometry::mesh::Mesh meshA(xsA, ysA, zsA);
    delta::geometry::mesh::Mesh meshB(xsB, ysB, zsB);
    std::vector<Object> objects;
    objects.push_back(Object("mesh", 0, &meshA, {{0.5, 0.5, 0.5}},
                             MaterialType::WOOD, false, true, true, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    objects.push_back(Object("mesh", 1, &meshB, {{0.5, 0.5, 0.5 + 2.0*h - 0.001}},
                             MaterialType::WOOD, false, true, true, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 5.0}}));
    auto meta = baseMeta(1.0e-5, false);
    meta.modelScheme = delta::core::data::Meta::CollisionModel::Convex;
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    bool sawManifold = false;
    for (int step = 0; step < 3; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(serial.getContactPairs().size() == gpu.contactPairCount());
      CHECK(serial.getContactPairs().size() == 1);
      CHECK(gpu.contactCount() == serial.getContactCache().size());
      if (gpu.contactCount() > 1) {sawManifold = true;}
      compareRecords(serial.getParticleRecords(), gpu.getParticleRecords(), 1e-8);
    }
    CHECK(sawManifold);
    std::printf("gpu_offload: convex cube manifold parity OK (contacts=%zu)\n",
                gpu.contactCount());
  }

  /* ---- 6d. Triangle-soup BruteForce engine path ------------------------- */
  {
    const iREAL h = 0.05;
    std::vector<iREAL> xsA, ysA, zsA, xsB, ysB, zsB;
    makeCubeSoup(h, xsA, ysA, zsA);
    makeCubeSoup(h, xsB, ysB, zsB);
    delta::geometry::mesh::Mesh meshA(xsA, ysA, zsA);
    delta::geometry::mesh::Mesh meshB(xsB, ysB, zsB);
    std::vector<Object> objects;
    objects.push_back(Object("mesh", 0, &meshA, {{0.5, 0.5, 0.5}},
                             MaterialType::WOOD, false, true, false, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    objects.push_back(Object("mesh", 1, &meshB, {{0.5, 0.5, 0.5 + 2.0*h - 0.001}},
                             MaterialType::WOOD, false, true, false, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 2.0}}));
    auto meta = baseMeta(1.0e-5, false);
    meta.modelScheme = delta::core::data::Meta::CollisionModel::BruteForce;
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    for (int step = 0; step < 3; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(serial.getContactPairs().size() == gpu.contactPairCount());
      CHECK(serial.getContactPairs().size() == 1);
      CHECK(gpu.contactCount() ==
            static_cast<std::size_t>(delta::gpu::kGpuMaxContactsPerPair));
      CHECK(serial.getContactCache().size() > gpu.contactCount());
      auto& ref = serial.getParticleRecords();
      auto& got = gpu.getParticleRecords();
      for (std::size_t i = 0; i < ref.size(); ++i)
      {
        checkFinite(ref[i]);
        checkFinite(got[i]);
      }
    }
    std::printf("gpu_offload: crowded triangle-soup cap boundary OK "
                "(gpu=%zu serial=%zu; explicit fixed cap)\n",
                gpu.contactCount(), serial.getContactCache().size());
  }

  /* ---- 6e. Model/shape dispatch + shared-ID seam guard ------------------ */
  {
    std::vector<Object> spheres;
    spheres.push_back(makeSphere(0, 0.020, 0.480, 0.500, 0.500,
                                 0.0, 0.0, 0.0, 0.0, 0.0, 0.0));
    spheres.push_back(makeSphere(1, 0.020, 0.495, 0.500, 0.500,
                                 0.0, 0.0, 0.0, 0.0, 0.0, 0.0));
    auto convexMeta = baseMeta(1e-5, false);
    convexMeta.modelScheme = delta::core::data::Meta::CollisionModel::Convex;
    delta::gpu::GpuDemEngine gpuConvex(spheres, boundary, convexMeta);
    gpuConvex.step();
    CHECK(gpuConvex.contactCount() == 0);
    auto bfMeta = baseMeta(1e-5, false);
    bfMeta.modelScheme = delta::core::data::Meta::CollisionModel::BruteForce;
    delta::gpu::GpuDemEngine gpuBf(spheres, boundary, bfMeta);
    gpuBf.step();
    CHECK(gpuBf.contactCount() == 0);

    std::vector<iREAL> xs, ys, zs;
    makeCubeSoup(0.05, xs, ys, zs);
    delta::geometry::mesh::Mesh meshA(xs, ys, zs);
    delta::geometry::mesh::Mesh meshB(xs, ys, zs);
    std::vector<Object> sharedMeshes;
    sharedMeshes.push_back(Object("mesh", 7, &meshA, {{0.5, 0.5, 0.5}},
                                  MaterialType::WOOD, false, true, true, 0.002,
                                  {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    sharedMeshes.push_back(Object("mesh", 7, &meshB, {{0.5, 0.5, 0.599}},
                                  MaterialType::WOOD, false, true, true, 0.002,
                                  {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    auto seamMeta = baseMeta(1e-5, false);
    seamMeta.modelScheme = delta::core::data::Meta::CollisionModel::Convex;
    delta::core::Engine serialSeam(sharedMeshes, boundary, seamMeta);
    delta::gpu::GpuDemEngine gpuSeam(sharedMeshes, boundary, seamMeta);
    serialSeam.iterate();
    gpuSeam.step();
    CHECK(serialSeam.getContactPairs().size() == 0);
    CHECK(gpuSeam.contactPairCount() == 0);
    CHECK(gpuSeam.contactCount() == 0);
    std::printf("gpu_offload: model/shape dispatch and shared-ID mesh seam guard OK\n");
  }

  /* ---- 6f. Tilted convex cube face manifold parity ---------------------- */
  {
    const iREAL h = 0.05;
    const iREAL pi = 3.14159265358979323846;
    std::vector<iREAL> xsA, ysA, zsA, xsB, ysB, zsB;
    makeCubeSoup(h, xsA, ysA, zsA);
    makeCubeSoup(h, xsB, ysB, zsB);
    delta::geometry::mesh::Mesh meshA(xsA, ysA, zsA);
    delta::geometry::mesh::Mesh meshB(xsB, ysB, zsB);
    meshA.rotateX(2.0 * pi / 180.0);
    meshB.rotateX(2.0 * pi / 180.0);
    std::vector<Object> objects;
    objects.push_back(Object("mesh", 0, &meshA, {{0.5, 0.5, 0.5}},
                             MaterialType::WOOD, false, true, true, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    objects.push_back(Object("mesh", 1, &meshB, {{0.5, 0.5, 0.599}},
                             MaterialType::WOOD, false, true, true, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    auto meta = baseMeta(1.0e-5, false);
    meta.modelScheme = delta::core::data::Meta::CollisionModel::Convex;
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    serial.iterate();
    gpu.step();
    CHECK(serial.getContactPairs().size() == 1);
    CHECK(gpu.contactPairCount() == 1);
    CHECK(gpu.contactCount() == 4);
    CHECK(gpu.contactCount() == serial.getContactCache().size());
    compareRecords(serial.getParticleRecords(), gpu.getParticleRecords(), 1e-8);
    std::printf("gpu_offload: tilted convex face manifold parity OK (contacts=%zu)\n",
                gpu.contactCount());
  }

  /* ---- 6g. High-vertex convex prism support face (>256 hull vertices) --- */
  {
    const iREAL r = 0.05, hh = 0.05;
    std::vector<iREAL> xsA, ysA, zsA, xsB, ysB, zsB;
    makePrismSoup(130, r, hh, xsA, ysA, zsA);
    makePrismSoup(130, r, hh, xsB, ysB, zsB);
    delta::geometry::mesh::Mesh meshA(xsA, ysA, zsA);
    delta::geometry::mesh::Mesh meshB(xsB, ysB, zsB);
    const iREAL faceX = r * std::cos(3.14159265358979323846 / 130.0);
    std::vector<Object> objects;
    objects.push_back(Object("mesh", 0, &meshA, {{0.30, 0.50, 0.50}},
                             MaterialType::WOOD, false, true, true, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    objects.push_back(Object("mesh", 1, &meshB,
                             {{0.30 + 2.0 * faceX - 0.001, 0.50, 0.50}},
                             MaterialType::WOOD, false, true, true, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    auto meta = baseMeta(1.0e-5, false);
    meta.modelScheme = delta::core::data::Meta::CollisionModel::Convex;
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    serial.iterate();
    gpu.step();
    CHECK(serial.getContactPairs().size() == 1);
    CHECK(gpu.contactPairCount() == 1);
    CHECK(gpu.contactCount() == 4);
    CHECK(gpu.contactCount() == serial.getContactCache().size());
    std::printf("gpu_offload: >256 hull-vertex prism manifold parity OK (contacts=%zu)\n",
                gpu.contactCount());
  }

  /* ---- 6h. Contact-buffer growth beyond initial capacity ---------------- */
  {
    std::vector<iREAL> xs, ys, zs;
    makeCubeSoup(0.02, xs, ys, zs);
    delta::geometry::mesh::Mesh sharedMesh(xs, ys, zs);
    std::vector<Object> objects;
    for (int i = 0; i < 18; ++i)
    {
      objects.push_back(Object("mesh", i, &sharedMesh, {{0.5, 0.5, 0.5}},
                               MaterialType::WOOD, false, true, false, 0.001,
                               {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    }
    auto meta = baseMeta(1.0e-7, false);
    meta.modelScheme = delta::core::data::Meta::CollisionModel::BruteForce;
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    gpu.step();
    CHECK(gpu.contactPairCount() > 0);
    CHECK(gpu.contactCount() > 1152);
    std::printf("gpu_offload: contact-buffer capacity growth OK (contacts=%zu)\n",
                gpu.contactCount());
  }

  /* ---- 6i. Triangle-soup face manifold parity (two single triangles) ----- */
  {
    std::vector<iREAL> xsA = {-0.05, 0.05, 0.0};
    std::vector<iREAL> ysA = {-0.05, -0.05, 0.05};
    std::vector<iREAL> zsA = {0.0, 0.0, 0.0};
    std::vector<iREAL> xsB = xsA, ysB = ysA, zsB = zsA;
    delta::geometry::mesh::Mesh meshA(xsA, ysA, zsA);
    delta::geometry::mesh::Mesh meshB(xsB, ysB, zsB);
    std::vector<Object> objects;
    objects.push_back(Object("mesh", 0, &meshA, {{0.5, 0.5, 0.5}},
                             MaterialType::WOOD, false, true, false, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    objects.push_back(Object("mesh", 1, &meshB, {{0.5, 0.5, 0.499}},
                             MaterialType::WOOD, false, true, false, 0.002,
                             {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}}));
    for (std::size_t i = 0; i < objects.size(); ++i)
    {
      objects[i].setMass(1.0);
      iREAL ii[9] = {1,0,0,0,1,0,0,0,1};
      iREAL cc[3] = {0.5, 0.5, objects[i].getCentre()[2]};
      objects[i].setInertia(ii);
      objects[i].setInverse(ii);
      objects[i].setCentreOfMass(cc);
    }
    auto meta = baseMeta(1.0e-5, false);
    meta.modelScheme = delta::core::data::Meta::CollisionModel::BruteForce;
    delta::core::Engine serial(objects, boundary, meta);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    bool sawManifold = false;
    for (int step = 0; step < 2; ++step)
    {
      serial.iterate();
      gpu.step();
      CHECK(serial.getContactPairs().size() == 1);
      CHECK(serial.getContactPairs().size() == gpu.contactPairCount());
      CHECK(gpu.contactCount() == serial.getContactCache().size());
      if (gpu.contactCount() > 1) {sawManifold = true;}
      compareRecords(serial.getParticleRecords(), gpu.getParticleRecords(), 1e-8);
    }
    CHECK(sawManifold);
    std::printf("gpu_offload: triangle-soup face manifold parity OK (contacts=%zu)\n",
                gpu.contactCount());
  }

  /* ---- 7. Deterministic repeated runs ---------------------------------- */
  {
    const auto objects = makeCluster();
    const auto meta = baseMeta(dt, true);
    delta::gpu::GpuDemEngine a(objects, boundary, meta);
    delta::gpu::GpuDemEngine b(objects, boundary, meta);
    for (int step = 0; step < steps; ++step)
    {
      a.step();
      b.step();
      CHECK(a.contactPairCount() == b.contactPairCount());
      CHECK(a.maxForceMagnitude() == b.maxForceMagnitude());
      CHECK(a.stepSize() == b.stepSize());
      auto& ra = a.getParticleRecords();
      auto& rb = b.getParticleRecords();
      for (std::size_t i = 0; i < ra.size(); ++i)
      {
        for (int d = 0; d < 3; ++d)
        {
          CHECK(ra[i]._centre[d] == rb[i]._centre[d]);
          CHECK(ra[i]._centreOfMass[d] == rb[i]._centreOfMass[d]);
          CHECK(ra[i]._linearVelocity[d] == rb[i]._linearVelocity[d]);
          CHECK(ra[i]._angularVelocity[d] == rb[i]._angularVelocity[d]);
          CHECK(ra[i]._refAngularVelocity[d] == rb[i]._refAngularVelocity[d]);
        }
        for (int k = 0; k < 9; ++k)
          CHECK(ra[i]._orientation[k] == rb[i]._orientation[k]);
      }
    }
    std::printf("gpu_offload: repeated-run determinism OK (bit-identical)\n");
  }

  /* ---- 8. Multi-step stability with gravity and boundary walls --------- */
  {
    const auto objects = makeCluster();
    const auto meta = baseMeta(dt, true);
    delta::gpu::GpuDemEngine gpu(objects, boundary, meta);
    const int longSteps = 80;
    bool sawContacts = false;
    for (int step = 0; step < longSteps; ++step)
    {
      gpu.step();
      if (gpu.contactPairCount() > 0) { sawContacts = true; }
      auto& records = gpu.getParticleRecords();
      for (std::size_t i = 0; i < records.size(); ++i)
      {
        checkFinite(records[i]);
        CHECK(std::fabs(records[i]._centre[0]) < 1.0);
        CHECK(std::fabs(records[i]._centre[1]) < 1.0);
        CHECK(std::fabs(records[i]._centre[2]) < 1.0);
        for (int d = 0; d < 3; ++d)
        {
          CHECK(std::fabs(records[i]._linearVelocity[d]) < 100.0);
          CHECK(std::fabs(records[i]._angularVelocity[d]) < 100.0);
        }
      }
    }
    CHECK(sawContacts);
    std::printf("gpu_offload: multi-step stability OK over %d steps\n", longSteps);
  }

  delta::contact::forces::setParams(savedParams);
  std::printf("gpu_offload: ON build checks passed\n");
  return 0;
}
#else
int main()
{
#if defined(DELTA_GPU_BACKEND_OPENMP)
#error "DELTA_GPU_BACKEND_OPENMP must not be defined when DELTA_ENABLE_GPU=OFF"
#endif
  const char* offloadEnv = std::getenv("OMP_TARGET_OFFLOAD");
  std::printf("gpu_offload: DELTA_ENABLE_GPU=OFF (GPU backend compiled out; "
              "OMP_TARGET_OFFLOAD=%s)\n",
              offloadEnv ? offloadEnv : "(unset)");
  return 0;
}
#endif
