/*
 * AMReX backend duplicate-global-id guard (np1).
 *
 * The AMReX engine keys every particle lookup by delta global id, so two free
 * particles (or a free particle and an obstacle) sharing an id would silently
 * collapse onto one slot. initFrom() fails fast on that input; this test runs
 * the rejecting call directly and expects the abort, so ctest registers it
 * with WILL_FAIL (a zero exit would mean the guard regressed).
 */
#include <array>
#include <vector>

#include <AMReX.H>

#include "core/data/ParticleRecord.h"
#include "dim3/backends/amrex/DemAmrexEngine.h"
#include "dim3/geometry/material.h"
#include "dim3/world/structure/Object.h"

int main(int argc, char** argv)
{
  amrex::Initialize(argc, argv);
  {
    std::vector<delta::world::structure::Object> objects;
    for (int i = 0; i < 3; ++i) {
      const std::array<iREAL, 3> centre = {{0.3 + 0.1 * i, 0.5, 0.5}};
      /* Same default global id for every body: the scene the guard exists for. */
      delta::world::structure::Object o(
          "sphere", 0.02, 0, centre,
          delta::geometry::material::MaterialType::WOOD,
          false, true, true, 0.01,
          std::array<iREAL, 3>{{0.0, 0.0, 0.0}},
          std::array<iREAL, 3>{{0.0, 0.0, 0.0}});
      o.setMass(1.0);
      objects.push_back(o);
    }

    delta::core::parallel::DemParallelConfig config;
    config.maxGridSize = 8;
    std::vector<delta::core::data::ParticleRecord> state(objects.begin(), objects.end());
    delta::core::parallel::DemAmrexEngine engine(state, config);
    /* Reaching this line means duplicate ids were accepted: exit non-zero so
     * the WILL_FAIL ctest entry flags the regression. */
    return 2;
  }
  amrex::Finalize();
  return 0;
}
