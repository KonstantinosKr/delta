/*
 * Speed of the contact path at 1..N threads, for every contact model.
 *
 * Three sections, because the two parallelism layers show up in different
 * places:
 *
 *   1. the real hopper (15 651 bodies, CollisionModel::Sphere) — the driver's
 *      pair loop and force pass dominate;
 *   2. a box pile with each triangle-vs-triangle model — again driver-bound,
 *      the individual meshes are smaller than the kernels' fork/join grain;
 *   3. a direct kernel call on two 4096-triangle walls — big enough to clear
 *      the grain, so this is where the kernels' own parallel region and their
 *      `omp simd` inner loop earn their keep.
 *
 * Not a test: run it by hand.  ./build/parallel_bench
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#include "core/ContactParams.h"
#include "core/Parallel.h"
#include "core/data/Meta.h"
#include "core/io/read.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/hybrid.h"
#include "dim3/contact/detection/penalty.h"
#include "dim3/contact/detection/penalty_boundary_aware.h"
#include "dim3/contact/detection/sphere.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

using delta::world::structure::Object;
typedef delta::geometry::mesh::Mesh Mesh;

namespace {

double now()
{
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

int setThreads(int n)
{
#if DELTA_OMP
  omp_set_num_threads(n);
  return omp_get_max_threads();
#else
  (void)n;
  return 1;
#endif
}

Mesh* makeBox(const std::array<iREAL, 3>& c, iREAL h)
{
  const iREAL x0 = c[0] - h, x1 = c[0] + h;
  const iREAL y0 = c[1] - h, y1 = c[1] + h;
  const iREAL z0 = c[2] - h, z1 = c[2] + h;
  const iREAL v[8][3] = {{x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0},
                         {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};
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
  return new Mesh(xs, ys, zs);
}

delta::core::data::Meta::Simulation makeMeta(delta::core::data::Meta::CollisionModel m)
{
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme      = delta::core::data::Meta::Plot::Never;
  meta.modelScheme     = m;
  meta.overlapPreCheck = false;
  meta.dt              = 1e-5;
  meta.gravity         = true;
  meta.gravityVector   = {{0.0, 0.0, -10.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  return meta;
}

/* ---- section 1: the hopper ------------------------------------------------ */
double hopperStep(int threads)
{
  std::vector<Object> bodies;
  const delta::core::io::Scenario scene =
      delta::core::io::readmbfcp(delta::core::io::inputPath("hopper.mbfcp"), bodies, 0.002);

  delta::core::ContactParams params;
  if (scene.surface.spring > 0.0) params.spring = scene.surface.spring;
  delta::contact::forces::setParams(params);

  setThreads(threads);
  delta::core::Engine engine(bodies, {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}},
                             makeMeta(delta::core::data::Meta::CollisionModel::Sphere));
  const int steps = 20;
  const double t0 = now();
  for (int i = 0; i < steps; ++i) engine.iterate();
  return 1000.0 * (now() - t0) / steps;
}

/* ---- section 2: a box pile, per model ------------------------------------- */
double pileStep(delta::core::data::Meta::CollisionModel model, int threads)
{
  std::vector<Object> bodies;
  const iREAL half = 0.03, top = 0.0;
  Mesh* floorMesh = makeBox({{0.5, 0.5, top - 0.5}}, 0.5);
  bodies.push_back(Object("floor", 0, floorMesh, {{0.5, 0.5, top - 0.5}},
                          delta::geometry::material::MaterialType::WOOD,
                          true, false, true, 0.002, {{0,0,0}}, {{0,0,0}}));

  int id = 1;
  for (int i = 0; i < 6; ++i)
    for (int j = 0; j < 6; ++j)
    {
      const iREAL x = 0.2 + 0.059 * i, y = 0.2 + 0.059 * j;
      Mesh* box = makeBox({{x, y, top + half - 0.001}}, half);
      bodies.push_back(Object("box", id++, box, {{x, y, top + half - 0.001}},
                              delta::geometry::material::MaterialType::WOOD,
                              false, true, true, 0.002, {{0,0,0}}, {{0,0,0}}));
    }

  setThreads(threads);
  delta::core::Engine engine(bodies, {{-1.0, -1.0, -1.0, 2.0, 2.0, 2.0}},
                             makeMeta(model));
  const int steps = 10;
  const double t0 = now();
  for (int i = 0; i < steps; ++i) engine.iterate();
  return 1000.0 * (now() - t0) / steps;
}

/* ---- section 3: one kernel call on two random soups ----------------------- */
struct Wall
{
  std::vector<iREAL> x, y, z;
  int triangles = 0;
};

/* A flat n x n grid of triangles in the plane z = `zc`, with a gap in x.
 * (Kept for reference; the thread-scaling section uses random soups, which
 * do not hand the degenerate coplanar regime to bruteforce for free.) */
Wall makeGrid(int n, iREAL x0, iREAL zc, iREAL h = 0.002)
{
  Wall w;
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j)
    {
      const iREAL xa = x0 + i * h, xb = xa + h;
      const iREAL ya = j * h, yb = ya + h;
      const iREAL tri[2][3][3] = {{{xa, ya, zc}, {xb, ya, zc}, {xb, yb, zc}},
                                  {{xa, ya, zc}, {xb, yb, zc}, {xa, yb, zc}}};
      for (int t = 0; t < 2; ++t)
        for (int k = 0; k < 3; ++k)
        {
          w.x.push_back(tri[t][k][0]);
          w.y.push_back(tri[t][k][1]);
          w.z.push_back(tri[t][k][2]);
        }
      w.triangles += 2;
    }
  return w;
}

/* Random oriented soup: n triangles in random positions/orientations inside
 * a ~2 mm box, fixed seed for reproducibility (same construction as the
 * all_solvers_bench random-pairs workload). On this geometry Newton fails
 * on ~100 % of pairs after burning its iterations, so the kernel comparison
 * no longer hands bruteforce a free win on coplanar degeneracy. */
Wall makeSoup(int n, uint64_t seed)
{
  Wall w;
  auto rnd = [&]() -> iREAL {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<iREAL>((seed >> 11) & 0xffffffffULL) / 4294967296.0;
  };
  w.triangles = n;
  for (int t = 0; t < n; ++t)
  {
    const iREAL ox = (rnd() - 0.5) * 0.008;
    const iREAL oy = (rnd() - 0.5) * 0.008;
    const iREAL oz = (rnd() - 0.5) * 0.008;
    for (int v = 0; v < 3; ++v)
    {
      w.x.push_back(rnd() * 0.002 + ox);
      w.y.push_back(rnd() * 0.002 + oy);
      w.z.push_back(rnd() * 0.002 + oz);
    }
  }
  return w;
}

double kernelCall(const char* which, int threads, const Wall& a, const Wall& b)
{
  setThreads(threads);
  const int reps = 5;
  const double t0 = now();
  std::size_t contacts = 0;
  for (int r = 0; r < reps; ++r)
  {
    std::vector<delta::contact::contactpoint> cps;
    if (std::string(which) == "bruteforce")
      cps = delta::contact::detection::bf(a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
                                          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (std::string(which) == "penalty")
      cps = delta::contact::detection::penalty(a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
                                               b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (std::string(which) == "penalty-boundary-aware")
      cps = delta::contact::detection::penaltyBoundaryAware(
              a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
              b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (std::string(which) == "hybrid")
      cps = delta::contact::detection::hybridWithPerTriangleFallBack(
              a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
              b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (std::string(which) == "hybrid-batch")
      cps = delta::contact::detection::hybridWithPerBatchFallBack(
              a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
              b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (std::string(which) == "hybrid2d")
      cps = delta::contact::detection::hybrid2dWithPerTriangleFallBack(
              a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
              b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    contacts = cps.size();
  }
  const double ms = 1000.0 * (now() - t0) / reps;
  std::printf("    %-10s %4d triangles  %8.2f ms  (%zu contacts)\n",
              which, a.triangles, ms, contacts);
  return ms;
}

const char* nameOf(delta::core::data::Meta::CollisionModel m)
{
  switch (m)
  {
    case delta::core::data::Meta::CollisionModel::Sphere:               return "sphere";
    case delta::core::data::Meta::CollisionModel::BruteForce:           return "bruteforce";
    case delta::core::data::Meta::CollisionModel::Penalty:              return "penalty";
    case delta::core::data::Meta::CollisionModel::PenaltyBoundaryAware: return "penalty-boundary-aware";
    case delta::core::data::Meta::CollisionModel::HybridOnBatches:      return "hybrid-batch (duplicate)";
    case delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs:return "hybrid";
    case delta::core::data::Meta::CollisionModel::Hybrid2d:             return "hybrid2d";
    case delta::core::data::Meta::CollisionModel::Convex:               return "convex";
    default:                                                            return "?";
  }
}

std::vector<int> threadCounts()
{
  std::vector<int> out;
  const char* env = std::getenv("BENCH_THREADS");
  if (env && *env)
  {
    std::stringstream ss(env);
    std::string item;
    while (std::getline(ss, item, ','))
    {
      const int n = std::atoi(item.c_str());
      if (n > 0) out.push_back(n);
    }
  }
  if (out.empty()) out = {1, 2, 4, 8};
  return out;
}

}  // namespace

int main()
{
  std::printf("OpenMP: %s\n", DELTA_OMP ? "on" : "off");

  const std::vector<int> counts = threadCounts();

  std::printf("\n1. hopper.mbfcp, 15 651 bodies, CollisionModel::Sphere (20 steps)\n");
  double base = 0.0;
  for (int t : counts)
  {
    const double ms = hopperStep(t);
    if (t == 1) base = ms;
    std::printf("    threads=%d  %8.1f ms/step  speedup %.2fx\n", t, ms, base / ms);
  }

  std::printf("\n2. 36-box pile + floor, per model (10 steps)\n");
  const delta::core::data::Meta::CollisionModel models[] = {
      delta::core::data::Meta::CollisionModel::Sphere,
      delta::core::data::Meta::CollisionModel::BruteForce,
      delta::core::data::Meta::CollisionModel::Penalty,
      delta::core::data::Meta::CollisionModel::PenaltyBoundaryAware,
      delta::core::data::Meta::CollisionModel::HybridOnBatches,
      delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs,
      delta::core::data::Meta::CollisionModel::Hybrid2d,
      delta::core::data::Meta::CollisionModel::Convex,
  };
  for (auto m : models)
  {
    double b = 0.0;
    std::printf("  %s\n", nameOf(m));
    for (int t : counts)
    {
      const double ms = pileStep(m, t);
      if (t == 1) b = ms;
      std::printf("    threads=%d  %8.2f ms/step  speedup %.2fx\n", t, ms, b / ms);
    }
  }

  const int maxT = counts.empty() ? 1 : counts.back();
  /* Random soup translated beyond the 4 mm contact margin: the general,
   * near-zero-contact regime a broadphase would hand the narrowphase —
   * pure solver arithmetic, no contactpoint-construction confound. */
  const int nSoup = 1500;                 /* 1500 x 1500 = 2.25M pairs */
  Wall soupA = makeSoup(nSoup, 0x9e3779b97f4a7c15ULL);
  Wall soupB = makeSoup(nSoup, 0x243f6a8885a308d3ULL);
  std::for_each(soupB.z.begin(), soupB.z.end(), [](iREAL& z) { z += 0.016; });
  const Wall copA = makeGrid(45, 0.0, 0.0);
  const Wall copB = makeGrid(45, 0.0015, 0.0);
  /* Dense parallel stack: random triangle soups confined to parallel planes
   * 2 mm apart inside a 2 mm box (800 triangles each >= grain). All pairs are
   * within the 4 mm margin and near-parallel separated,
   * so Newton converges on every pair (no fallback). */
  auto makePlanarSoup = [](int n, iREAL z) -> Wall {
    Wall w;
    w.triangles = n;
    uint64_t s = 0x9e3779b97f4a7c15ULL ^ (uint64_t)(z * 1e9);
    auto rnd = [&]() -> iREAL {
      s = s * 6364136223846793005ULL + 1442695040888963407ULL;
      return static_cast<iREAL>((s >> 11) & 0xffffffffULL) / 4294967296.0;
    };
    const iREAL cx0 = 0.0003333333, cy0 = 0.0003333333;
    const iREAL vx[3] = {0.0, 0.002, 0.0}, vy[3] = {0.0, 0.0, 0.002};
    for (int t = 0; t < n; ++t) {
      const iREAL th = rnd() * 6.283185307179586;
      const iREAL ca = std::cos(th), sa = std::sin(th);
      const iREAL offx = rnd() * 0.0005, offy = rnd() * 0.0005;
      for (int v = 0; v < 3; ++v) {
        const iREAL dx = vx[v] - cx0, dy = vy[v] - cy0;
        w.x.push_back(offx + cx0 + ca * dx - sa * dy);
        w.y.push_back(offy + cy0 + sa * dx + ca * dy);
        w.z.push_back(z);
      }
    }
    return w;
  };
  const Wall denseA = makePlanarSoup(800, 0.0);
  const Wall denseB = makePlanarSoup(800, 0.002);
  /* Converging geometry = the pair-bench parallelPairs construction at
   * scale: every B triangle sits 0.5-3.5 mm above the A plane with a tiny
   * rotation and offset, so Newton converges on every pair (no fallback). */
  Wall parA = makeGrid(45, 0.0, 0.0);
  Wall parB = makeGrid(45, 0.0, 0.0);
  {
    uint64_t seed = 0x243f6a8885a308d3ULL;
    auto rnd = [&]() -> iREAL {
      seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
      return static_cast<iREAL>((seed >> 11) & 0xffffffffULL) / 4294967296.0;
    };
    for (int t = 0; t < parB.triangles; ++t)
    {
      const int base = t * 3;
      iREAL cx = 0, cy = 0;
      for (int v = 0; v < 3; ++v) { cx += parB.x[base + v]; cy += parB.y[base + v]; }
      cx /= 3.0; cy /= 3.0;
      const iREAL gap = 0.0005 + rnd() * 0.003;
      const iREAL ang = (rnd() - 0.5) * 0.02;
      const iREAL ca = std::cos(ang), sa = std::sin(ang);
      const iREAL off = (rnd() - 0.5) * 0.0002;
      for (int v = 0; v < 3; ++v)
      {
        const iREAL dx = parB.x[base + v] - cx;
        const iREAL dy = parB.y[base + v] - cy;
        parB.x[base + v] = cx + ca * dx - sa * dy + off;
        parB.y[base + v] = cy + sa * dx + ca * dy + off;
        parB.z[base + v] = gap;
      }
    }
  }

  const struct Geom { const char* name; const Wall* a; const Wall* b; } geoms[] = {
      {"coplanar walls (degenerate)", &copA, &copB},
      {"random soup (general, beyond margin)", &soupA, &soupB},
      {"parallel overlap (converging stacks)", &parA, &parB},
      {"dense parallel stack (all near converging)", &denseA, &denseB},
  };

  std::printf("\n3. single kernel call per geometry, 1 vs %d threads\n", maxT);
  for (const auto& g : geoms)
  {
    const Wall& a = *g.a;
    const Wall& b = *g.b;
    std::printf("  geometry: %s\n", g.name);
    for (const char* which :
         {"bruteforce", "penalty", "penalty-boundary-aware", "hybrid", "hybrid-batch",
          "hybrid2d"})
    {
      const double one = kernelCall(which, 1, a, b);
      const double many = kernelCall(which, maxT, a, b);
      std::printf("    %-24s speedup %.2fx\n", which, one / many);
    }
  }
  return 0;
}
