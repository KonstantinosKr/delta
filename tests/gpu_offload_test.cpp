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

}  // namespace

#if defined(DELTA_ENABLE_GPU)
#if !defined(DELTA_GPU_BACKEND_OPENMP)
#error "DELTA_ENABLE_GPU=ON must define DELTA_GPU_BACKEND_OPENMP"
#endif
#include <omp.h>
#include "dim3/backends/gpu/GpuDemEngine.h"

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

  /* ---- 2. Deterministic repeated runs ---------------------------------- */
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

  /* ---- 3. Multi-step stability with gravity and boundary walls --------- */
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
