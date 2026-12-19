/*
 * GridMode comparison (thesis 6.3): the broadphase grid must change which pairs
 * are *tested*, never which pairs are *in contact*.
 *
 *   - NoGrid resolves dx from the largest body, Regular from the smallest.
 *     With mixed body sizes Regular must therefore build a finer grid and a
 *     wider halo, or it is not doing anything.
 *   - Both grids must be sound (nneighbor*dx >= reach, bin_size >= 2*reach),
 *     which Regular only achieves if the halo is widened automatically.
 *   - The contact pair set must be identical: same narrowphase, same state, so
 *     any difference is the grid having missed or invented a candidate.
 *
 * A uniform scene cannot distinguish the two modes (minReach == maxReach), so
 * the scene below mixes three body sizes on purpose.
 *
 * Run: ctest --test-dir build  (or ./build/delta_grid_modes_test)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <AMReX.H>

#include "dim3/backends/serial/Engine.h"
#include "core/data/Meta.h"
#include "core/data/ParticleRecord.h"
#include "dim3/backends/amrex/DemAmrexEngine.h"
#include "dim3/geometry/material.h"
#include "dim3/world/structure/Object.h"

using delta::core::data::ParticleRecord;
using delta::core::parallel::DemAmrexEngine;
using delta::core::parallel::DemParallelConfig;
using delta::core::parallel::GridBody;
using delta::core::parallel::GridHierarchy;
using delta::core::parallel::GridMode;
using delta::core::parallel::GridParams;
using delta::core::parallel::GridStats;
using delta::core::parallel::HierarchyMode;
using delta::world::structure::Object;

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);          \
      std::exit(1);                                                        \
    }                                                                      \
  } while (0)

namespace {

delta::core::data::Meta::Simulation baseMeta(iREAL dt)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = delta::core::data::Meta::CollisionModel::Sphere;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = false;
  meta.gravityVector = std::array<iREAL, 3>{{0.0, 0.0, 0.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

/* Mixed sizes on a lattice: 4:1 between the smallest and largest body, and a
 * spacing small enough that plenty of pairs are within reach. */
std::vector<Object> mixedScene(iREAL epsilon)
{
  const iREAL radii[3] = {0.01, 0.02, 0.04};
  const iREAL spacing  = 0.05;
  const iREAL density  = 20000.0;
  std::vector<Object> objects;
  int id = 0;
  for (int x = 0; x < 4; ++x)
    for (int y = 0; y < 4; ++y)
      for (int z = 0; z < 4; ++z) {
        const iREAL radius = radii[(x + y + z) % 3];
        const std::array<iREAL, 3> centre = {
            0.1 + x * spacing, 0.1 + y * spacing, 0.1 + z * spacing};
        Object o("sphere", radius, id++, centre,
                 delta::geometry::material::MaterialType::WOOD, false, true, true,
                 epsilon, std::array<iREAL, 3>{{0, 0, 0}},
                 std::array<iREAL, 3>{{0, 0, 0}});
        o.setMass(density * (4.0 / 3.0) * 3.14159265358979323846 * radius * radius * radius);
        objects.push_back(o);
      }
  return objects;
}

std::vector<std::pair<long long, long long> > pairsOf(DemAmrexEngine& engine)
{
  std::vector<std::pair<long long, long long> > pairs;
  engine.contactPairs(pairs);
  return pairs;
}

GridBody makeBody(double x, double y, double z, double diameter,
                  double vx, double vy, double vz)
{
  GridBody b;
  b.pos = {{x, y, z}};
  b.vel = {{vx, vy, vz}};
  b.diameter = diameter;
  b.reach = 0.5 * diameter;
  return b;
}

std::vector<std::pair<int, int> > bruteReachPairs(const std::vector<GridBody>& bodies)
{
  std::vector<std::pair<int, int> > out;
  for (int i = 0; i < static_cast<int>(bodies.size()); ++i)
    for (int j = i + 1; j < static_cast<int>(bodies.size()); ++j) {
      const double dx = bodies[j].pos[0] - bodies[i].pos[0];
      const double dy = bodies[j].pos[1] - bodies[i].pos[1];
      const double dz = bodies[j].pos[2] - bodies[i].pos[2];
      const double reach = bodies[i].reach + bodies[j].reach;
      if (dx*dx + dy*dy + dz*dz <= reach*reach) out.push_back(std::make_pair(i, j));
    }
  return out;
}

void checkCanonical(const std::vector<std::pair<int, int> >& pairs)
{
  for (std::size_t k = 0; k < pairs.size(); ++k) {
    CHECK(pairs[k].first >= 0 && pairs[k].first < pairs[k].second);
    if (k > 0) {CHECK(pairs[k - 1] < pairs[k]);}
  }
}

bool containsPair(const std::vector<std::pair<int, int> >& pairs, int a, int b)
{
  if (a > b) {const int t = a; a = b; b = t;}
  return std::binary_search(pairs.begin(), pairs.end(), std::make_pair(a, b));
}

}  // namespace

int main(int argc, char** argv)
{
  amrex::Initialize(argc, argv);

  // ---- direct GridHierarchy tests: superset, canonical order, stats ----
  {
    const std::array<iREAL, 3> lo = {{0.0, 0.0, 0.0}};
    const std::array<iREAL, 3> hi = {{1.0, 1.0, 1.0}};
    std::vector<GridBody> hb;
    hb.push_back(makeBody(0.50, 0.50, 0.50, 0.10, 0.0, 0.0, 0.0)); // natural L2
    hb.push_back(makeBody(0.545, 0.50, 0.50, 0.01, 0.0, 0.0, 0.0)); // natural L4
    hb.push_back(makeBody(0.20, 0.20, 0.20, 0.10, 0.0, 0.0, 0.0)); // far coarse
    const iREAL pairReach = 0.2;
    const std::vector<std::pair<int, int> > brute = bruteReachPairs(hb);

    const HierarchyMode modes[4] = {HierarchyMode::NoGrid, HierarchyMode::Regular,
                                    HierarchyMode::Adaptive, HierarchyMode::Reluctant};
    for (int m = 0; m < 4; ++m) {
      GridParams gp;
      gp.mode = modes[m];
      GridHierarchy gh(gp);
      gh.build(hb, lo, hi, pairReach);
      const std::vector<std::pair<int, int> >& got = gh.candidatePairs();
      checkCanonical(got);
      const GridStats& st = gh.stats();
      CHECK(st.uniquePairs == static_cast<long>(got.size()));
      CHECK(st.rawPairs >= st.uniquePairs);
      CHECK(st.levels > 0);
      CHECK(st.finestLevel >= 0);
      CHECK(st.minCellEdge > 0.0);
      CHECK(st.cellsTotal >= st.cellsOccupied);
      CHECK(st.cellsOccupied > 0);
      CHECK(st.cells == st.cellsOccupied);
      for (std::size_t k = 0; k < brute.size(); ++k) {
        CHECK(containsPair(got, brute[k].first, brute[k].second));
      }
      if (modes[m] == HierarchyMode::NoGrid) {
        CHECK(got.size() == 3);
        CHECK(st.cellsTotal == 1 && st.cellsOccupied == 1);
      }
      if (modes[m] == HierarchyMode::Regular) {
        CHECK(st.levels == 5);
        CHECK(st.finestLevel == 4);
        CHECK(st.cellsTotal > st.cellsOccupied);
      }
      if (modes[m] == HierarchyMode::Adaptive) {
        CHECK(st.finestLevel == 4);
        CHECK(st.virtualLinks > 0);
        CHECK(st.minCellEdge < gh.cellEdge(3));
        CHECK(std::fabs(st.minCellEdge - gh.cellEdge(4)) < 1e-15);
      }
    }

    // Empty build must report no levels/cells.
    GridParams ep; ep.mode = HierarchyMode::Adaptive;
    GridHierarchy empty(ep);
    empty.build(std::vector<GridBody>(), lo, hi, pairReach);
    const GridStats& es = empty.stats();
    CHECK(es.levels == 0);
    CHECK(es.cellsTotal == 0);
    CHECK(es.cellsOccupied == 0);
    CHECK(es.cells == 0);
    CHECK(es.virtualLinks == 0);
    CHECK(es.cellPairs == 0);
    CHECK(es.rawPairs == 0);
    CHECK(es.uniquePairs == 0);
    CHECK(es.refinements == 0);
    CHECK(es.coarsenings == 0);
    CHECK(es.cellsRefused == 0);
    CHECK(empty.finestLevel() == -1);
    CHECK(empty.minCellEdge() == 0.0);
    CHECK(empty.candidatePairs().empty());
  }

  // ---- Reluctant: approaching refines, separating refuses ----
  {
    const std::array<iREAL, 3> lo = {{0.0, 0.0, 0.0}};
    const std::array<iREAL, 3> hi = {{1.0, 1.0, 1.0}};
    GridBody a = makeBody(0.40, 0.50, 0.50, 0.2, 0.0, 0.0, 0.0);
    GridBody b = makeBody(0.55, 0.50, 0.50, 0.2, 0.0, 0.0, 0.0);
    GridParams gp; gp.mode = HierarchyMode::Reluctant; gp.maxLevel = 4;

    GridBody ap = a; ap.vel = {{1.0, 0.0, 0.0}};
    GridBody bp = b; bp.vel = {{-1.0, 0.0, 0.0}};
    std::vector<GridBody> approaching; approaching.push_back(ap); approaching.push_back(bp);
    GridHierarchy ghAp(gp);
    ghAp.build(approaching, lo, hi, 0.4);
    CHECK(ghAp.stats().cellsRefused == 0);
    CHECK(ghAp.stats().uniquePairs == 1);

    GridBody as = a; as.vel = {{-1.0, 0.0, 0.0}};
    GridBody bs = b; bs.vel = {{1.0, 0.0, 0.0}};
    std::vector<GridBody> separating; separating.push_back(as); separating.push_back(bs);
    GridHierarchy ghSep(gp);
    ghSep.build(separating, lo, hi, 0.4);
    CHECK(ghSep.stats().cellsRefused == 1);
    CHECK(ghSep.stats().uniquePairs == 1);
    /* Reluctant refused the only refinable cell: the grid stayed coarse. */
    CHECK(ghSep.stats().finestLevel == 0);
    CHECK(ghSep.stats().levels == 1);
    const iREAL h0Sep = std::max(std::max(hi[0] - lo[0], hi[1] - lo[1]),
                                 hi[2] - lo[2]);
    CHECK(std::fabs(ghSep.stats().minCellEdge - h0Sep) < 1e-15);
    /* Approaching bodies do refine past the mono-cell. */
    CHECK(ghAp.stats().finestLevel > 0);
  }

  // ---- sequential builds on one member count build-to-build level moves ----
  {
    const std::array<iREAL, 3> lo = {{0.0, 0.0, 0.0}};
    const std::array<iREAL, 3> hi = {{1.0, 1.0, 1.0}};
    GridParams gp; gp.mode = HierarchyMode::Adaptive; gp.maxLevel = 4;
    GridHierarchy gh(gp);

    std::vector<GridBody> spread;
    spread.push_back(makeBody(0.10, 0.10, 0.10, 0.1, 0.0, 0.0, 0.0));
    spread.push_back(makeBody(0.90, 0.90, 0.90, 0.1, 0.0, 0.0, 0.0));
    gh.build(spread, lo, hi, 0.2);
    /* First build counts depth relative to the mono-cell: both at level 2. */
    CHECK(gh.stats().refinements == 2);
    CHECK(gh.stats().coarsenings == 0);

    /* Rebuild on the same member: one body grows, dropping it to level 0,
     * and both move so the rebuild uses fresh positions. */
    std::vector<GridBody> moved;
    moved.push_back(makeBody(0.30, 0.10, 0.10, 0.5, 0.0, 0.0, 0.0)); // level 0
    moved.push_back(makeBody(0.90, 0.90, 0.90, 0.1, 0.0, 0.0, 0.0)); // level 2
    gh.build(moved, lo, hi, 0.2);
    CHECK(gh.stats().coarsenings == 1);
    CHECK(gh.stats().refinements == 0);
    CHECK(gh.stats().uniquePairs == 0); /* far apart, no reach pairs */
  }

  const iREAL epsilon = 0.005;
  const iREAL dt = 1e-5;
  const std::array<iREAL, 6> boundary = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
  delta::core::data::Meta::Simulation meta = baseMeta(dt);

  // Initial state through the serial engine: _centre and _centreOfMass must
  // agree, because the container carries one position per particle.
  std::vector<Object> objects = mixedScene(epsilon);
  std::vector<Object> forSerial = objects;
  delta::core::Engine serial(forSerial, boundary, meta);
  std::vector<ParticleRecord> initial = serial.getParticleRecords();
  CHECK(initial.size() == objects.size());

  DemParallelConfig cfgNoGrid;
  cfgNoGrid.mode = GridMode::NoGrid;
  DemParallelConfig cfgRegular;
  cfgRegular.mode = GridMode::Regular;
  DemParallelConfig cfgAdaptive;
  cfgAdaptive.mode = GridMode::Adaptive;
  DemParallelConfig cfgReluctant;
  cfgReluctant.mode = GridMode::Reluctant;

  std::vector<ParticleRecord> stateA = initial;
  std::vector<ParticleRecord> stateB = initial;
  std::vector<ParticleRecord> stateC = initial;
  std::vector<ParticleRecord> stateD = initial;

  DemAmrexEngine noGrid(stateA, cfgNoGrid);
  DemAmrexEngine regular(stateB, cfgRegular);
  DemAmrexEngine adaptive(stateC, cfgAdaptive);
  DemAmrexEngine reluctant(stateD, cfgReluctant);

  CHECK(noGrid.sizingIsSound());
  CHECK(regular.sizingIsSound());

  // The mode must actually change the grid, otherwise the comparison is empty.
  CHECK(regular.minReach() < regular.reach());
  CHECK(regular.dx() < noGrid.dx());
  CHECK(regular.nneighbor() >= noGrid.nneighbor());

  noGrid.detectAndDeriveForces(dt);
  regular.detectAndDeriveForces(dt);
  adaptive.detectAndDeriveForces(dt);
  reluctant.detectAndDeriveForces(dt);

  std::vector<std::pair<long long, long long> > pairsNoGrid = pairsOf(noGrid);
  std::vector<std::pair<long long, long long> > pairsRegular = pairsOf(regular);
  std::vector<std::pair<long long, long long> > pairsAdaptive = pairsOf(adaptive);
  std::vector<std::pair<long long, long long> > pairsReluctant = pairsOf(reluctant);

  CHECK(!pairsNoGrid.empty());
  /* The grid may change which pairs are tested, never which are in contact. */
  CHECK(pairsNoGrid == pairsRegular);
  CHECK(pairsNoGrid == pairsAdaptive);
  CHECK(pairsNoGrid == pairsReluctant);

  // ---- multi-step dynamicDt on Adaptive: dt compounds from the first step ----
  {
    const iREAL zeroG[3] = {0.0, 0.0, 0.0};
    const std::array<iREAL, 3> zero = {{zeroG[0], zeroG[1], zeroG[2]}};
    std::vector<Object> far;
    for (int k = 0; k < 2; ++k) {
      const std::array<iREAL, 3> c = {{0.10 + 0.70 * k, 0.50, 0.50}};
      Object o("sphere", 0.01, k, c,
               delta::geometry::material::MaterialType::WOOD, false, true, true,
               epsilon, zero, zero);
      o.setMass(20000.0 * (4.0 / 3.0) * 3.14159265358979323846 * 0.01 * 0.01 * 0.01);
      far.push_back(o);
    }
    std::vector<Object> farSerial = far;
    delta::core::Engine seedSerial(farSerial, boundary, meta);
    std::vector<ParticleRecord> dynState = seedSerial.getParticleRecords();
    DemParallelConfig dynCfg;
    dynCfg.mode = GridMode::Adaptive;
    dynCfg.dynamicDt = true;
    dynCfg.dtState.dt = 1.0e-5;
    dynCfg.dtState.dtMin = 1.0e-7;
    dynCfg.dtState.dtMax = 1.0e-3;
    dynCfg.dtState.inc = 1.1;
    DemAmrexEngine dyn(dynState, dynCfg);
    dyn.step(1.0e-5, zero);
    CHECK(std::fabs(dyn.stepSize() - 1.0e-5) < 1e-12);
    dyn.step(1.0e-5, zero);
    CHECK(std::fabs(dyn.stepSize() - 1.1e-5) < 1e-12);
    dyn.step(1.0e-5, zero);
    CHECK(std::fabs(dyn.stepSize() - 1.21e-5) < 1e-12);
    CHECK(dyn.lastDtDecision().dtNext > dyn.lastDtDecision().dtLocal);
  }

  std::printf("delta_grid_modes_test OK: %zu bodies, %zu contacts; "
              "nogrid dx=%g nneighbor=%d, regular dx=%g nneighbor=%d, "
              "adaptive %d levels, reluctant %d levels\n",
              objects.size(), pairsNoGrid.size(), (double)noGrid.dx(),
              noGrid.nneighbor(), (double)regular.dx(), regular.nneighbor(),
              adaptive.levels(), reluctant.levels());

  amrex::Finalize();
  return 0;
}
