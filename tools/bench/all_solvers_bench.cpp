/*
 * All-solvers benchmark driver.
 *
 * Sections:
 *   1. pair solvers on identical triangle-pair workloads:
 *      bfSolver, penaltySolver (scalar), penaltySolverBlock (SIMD block),
 *      penaltyBoundaryAwareSolver;
 *   2. wrapper calls on two 4050-triangle coplanar walls:
 *      bf, penalty, penalty-boundary-aware, hybrid triangle/batch;
 *   3. convex GJK/EPA contact on convex cube pairs with varied gaps.
 *
 * Writes optional CSV for the master script:
 *   ./build/all_solvers_bench --csv results/all_solvers.csv
 *
 * Not a correctness test; see tools/bench/README.md for workload/metric tables.
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/Parallel.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/hybrid.h"
#include "dim3/contact/detection/hybrid.h"
#include "dim3/contact/detection/penalty.h"
#include "dim3/contact/detection/penalty_boundary_aware.h"
#include "dim3/contact/detection/convex_narrowphase.h"

namespace {

double now()
{
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}

int envInt(const char* key, int fallback)
{
  const char* v = std::getenv(key);
  if (v == nullptr || *v == '\0') return fallback;
  const int x = std::atoi(v);
  return x > 0 ? x : fallback;
}

struct Geometry
{
  std::vector<iREAL> x, y, z;
  int tris = 0;
};

struct Workload
{
  std::string name;
  Geometry A, B;
  std::vector<int> aIdx;  // outer A triangles; every B is paired with each
  long pairs() const { return static_cast<long>(aIdx.size()) * B.tris; }
};

Geometry makeGrid(int n, iREAL x0, iREAL zc, iREAL h = 0.002)
{
  Geometry g;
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
          g.x.push_back(tri[t][k][0]);
          g.y.push_back(tri[t][k][1]);
          g.z.push_back(tri[t][k][2]);
        }
      g.tris += 2;
    }
  return g;
}

Workload walls()
{
  Workload w;
  w.name = "coplanar 4050-triangle walls (1.5 mm apart)";
  w.A = makeGrid(45, 0.0, 0.0);
  w.B = makeGrid(45, 0.0015, 0.0);
  for (int i = 0; i < w.A.tris; i += 33)  // ~500k triangle pairs
    w.aIdx.push_back(i);
  return w;
}

Workload randomPairs()
{
  Workload w;
  w.name = "random oriented triangle pairs";
  uint64_t s = 0x9e3779b97f4a7c15ULL;
  auto rnd = [&]() -> iREAL {
    s = s * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<iREAL>((s >> 11) & 0xffffffffULL) / 4294967296.0;
  };
  w.A.tris = 200;
  for (int p = 0; p < w.A.tris; ++p)
  {
    for (int v = 0; v < 3; ++v)
    {
      w.A.x.push_back(rnd() * 0.002);
      w.A.y.push_back(rnd() * 0.002);
      w.A.z.push_back(rnd() * 0.002);
    }
    w.aIdx.push_back(p);
  }
  w.B.tris = 1000;
  for (int p = 0; p < w.B.tris; ++p)
  {
    const iREAL ox = (rnd() - 0.5) * 0.008;
    const iREAL oy = (rnd() - 0.5) * 0.008;
    const iREAL oz = (rnd() - 0.5) * 0.008;
    for (int v = 0; v < 3; ++v)
    {
      w.B.x.push_back(rnd() * 0.002 + ox);
      w.B.y.push_back(rnd() * 0.002 + oy);
      w.B.z.push_back(rnd() * 0.002 + oz);
    }
  }
  return w;
}

/* Dense parallel stack: triangles confined to two parallel planes 2 mm
 * apart with random in-plane positions/orientations inside a 2 mm box. Every
 * A/B pair is within the 4 mm margin and near-parallel
 * separated (normals parallel, planes not coplanar), so penalty Newton
 * converges on all pairs — hybrid = penalty-block with 0 % fallback. */
Workload denseStack()
{
  Workload w;
  w.name = "dense parallel stack (all near converging)";
  uint64_t s = 0x9e3779b97f4a7c15ULL;
  auto rnd = [&]() -> iREAL {
    s = s * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<iREAL>((s >> 11) & 0xffffffffULL) / 4294967296.0;
  };
  /* Non-degenerate 2 mm right triangles, rotated in-plane around their
   * centroid and jittered inside a 0.5 mm box; A at z=0, B at z=2 mm.
   * Max vertex separation exceeds the margin bound in places, but every
   * pair's closest-point distance is inside the 4 mm margin, normals are
   * parallel (+z),
   * planes separated — Newton converges on every pair. */
  auto pushTri = [&](Geometry& g, iREAL z) {
    const iREAL cx0 = 0.0003333333, cy0 = 0.0003333333;
    const iREAL vx[3] = {0.0, 0.002, 0.0}, vy[3] = {0.0, 0.0, 0.002};
    const iREAL th = rnd() * 6.283185307179586;
    const iREAL ca = std::cos(th), sa = std::sin(th);
    const iREAL offx = rnd() * 0.0005, offy = rnd() * 0.0005;
    for (int v = 0; v < 3; ++v) {
      const iREAL dx = vx[v] - cx0, dy = vy[v] - cy0;
      g.x.push_back(offx + cx0 + ca * dx - sa * dy);
      g.y.push_back(offy + cy0 + sa * dx + ca * dy);
      g.z.push_back(z);
    }
    ++g.tris;
  };
  w.A.tris = 0; w.B.tris = 0;
  for (int p = 0; p < 200; ++p) pushTri(w.A, 0.0);
  for (int p = 0; p < 1000; ++p) pushTri(w.B, 0.002);
  for (int i = 0; i < w.A.tris; ++i) w.aIdx.push_back(i);
  return w;
}

Workload parallelPairs()
{
  Workload w;
  w.name = "parallel overlapping triangle pairs (varied gap)";
  uint64_t s = 0x243f6a8885a308d3ULL;
  auto rnd = [&]() -> iREAL {
    s = s * 6364136223846793005ULL + 1442695040888963407ULL;
    return static_cast<iREAL>((s >> 11) & 0xffffffffULL) / 4294967296.0;
  };
  w.A.tris = 1;
  w.A.x = {0.0, 0.002, 0.0};
  w.A.y = {0.0, 0.0, 0.002};
  w.A.z = {0.0, 0.0, 0.0};
  w.aIdx.push_back(0);
  w.B.tris = 200000;
  for (int p = 0; p < w.B.tris; ++p)
  {
    const iREAL gap = 0.0005 + rnd() * 0.003;
    const iREAL off = (rnd() - 0.5) * 0.0002;
    const iREAL ang = (rnd() - 0.5) * 0.02;
    const iREAL ca = std::cos(ang), sa = std::sin(ang);
    for (int v = 0; v < 3; ++v)
    {
      const iREAL ax = v == 0 ? 0.0 : (v == 1 ? 0.002 : 0.0);
      const iREAL ay = v == 0 ? 0.0 : (v == 1 ? 0.0 : 0.002);
      w.B.x.push_back(ca * ax - sa * ay + off);
      w.B.y.push_back(sa * ax + ca * ay + off);
      w.B.z.push_back(gap);
    }
  }
  return w;
}

struct PairTiming
{
  double ns_per_pair = 0.0;
  long contacts = 0;
  long fallback = 0;
  double checksum = 0.0;
};

enum class PairSolver
{
  BF,
  PenaltyScalar,
  PenaltyBlock,
  HybridPair,
  Hybrid2dPair,
  PenaltyBoundaryAware
};

const char* solverName(PairSolver s)
{
  switch (s)
  {
    case PairSolver::BF: return "bruteforce";
    case PairSolver::PenaltyScalar: return "penalty-scalar";
    case PairSolver::PenaltyBlock: return "penalty-block";
    case PairSolver::HybridPair: return "hybrid-pair";
    case PairSolver::Hybrid2dPair: return "hybrid2d-pair";
    case PairSolver::PenaltyBoundaryAware: return "penalty-boundary-aware";
  }
  return "?";
}

PairTiming timePairSolver(const Workload& w, PairSolver which, int reps)
{
  const iREAL margin = 0.004;
  const iREAL margin2 = margin * margin;
  const int nb = w.B.tris;
  PairTiming out;
  double t0 = 0.0;

  if (which == PairSolver::PenaltyBlock || which == PairSolver::HybridPair ||
      which == PairSolver::Hybrid2dPair)
  {
    std::vector<iREAL> xPA(3 * nb + 3), yPA(3 * nb + 3), zPA(3 * nb + 3);
    std::vector<iREAL> xPB(3 * nb + 3), yPB(3 * nb + 3), zPB(3 * nb + 3);
    std::unique_ptr<bool[]> failed(new bool[3 * nb + 3]);
    for (int r = 0; r < reps; ++r)
    {
      if (r == 0) t0 = now();
      for (int ai : w.aIdx)
      {
        const int a = ai * 3;
        const iREAL ax0 = w.A.x[a], ax1 = w.A.x[a + 1], ax2 = w.A.x[a + 2];
        const iREAL ay0 = w.A.y[a], ay1 = w.A.y[a + 1], ay2 = w.A.y[a + 2];
        const iREAL az0 = w.A.z[a], az1 = w.A.z[a + 1], az2 = w.A.z[a + 2];
        const iREAL aminx = std::min(ax0, std::min(ax1, ax2));
        const iREAL amaxx = std::max(ax0, std::max(ax1, ax2));
        const iREAL aminy = std::min(ay0, std::min(ay1, ay2));
        const iREAL amaxy = std::max(ay0, std::max(ay1, ay2));
        const iREAL aminz = std::min(az0, std::min(az1, az2));
        const iREAL amaxz = std::max(az0, std::max(az1, az2));
        delta::contact::detection::penaltySolverBlock(
            w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
            w.B.x.data(), w.B.y.data(), w.B.z.data(), nb,
            xPA.data(), yPA.data(), zPA.data(),
            xPB.data(), yPB.data(), zPB.data(), failed.get());
        for (int b = 0; b < nb; ++b)
        {
          const int i = b * 3;
          iREAL dx = xPB[i] - xPA[i];
          iREAL dy = yPB[i] - yPA[i];
          iREAL dz = zPB[i] - zPA[i];
          if ((which == PairSolver::HybridPair || which == PairSolver::Hybrid2dPair)
              && failed[i])
          {
            /* Same sound AABB gate as hybridWithPerTriangleFallBack: skip the
             * exact bf rerun when boxes are beyond the contact margin. */
            const iREAL bx0 = w.B.x[i], bx1 = w.B.x[i + 1], bx2 = w.B.x[i + 2];
            const iREAL by0 = w.B.y[i], by1 = w.B.y[i + 1], by2 = w.B.y[i + 2];
            const iREAL bz0 = w.B.z[i], bz1 = w.B.z[i + 1], bz2 = w.B.z[i + 2];
            const iREAL bminx = std::min(bx0, std::min(bx1, bx2));
            const iREAL bmaxx = std::max(bx0, std::max(bx1, bx2));
            const iREAL bminy = std::min(by0, std::min(by1, by2));
            const iREAL bmaxy = std::max(by0, std::max(by1, by2));
            const iREAL bminz = std::min(bz0, std::min(bz1, bz2));
            const iREAL bmaxz = std::max(bz0, std::max(bz1, bz2));
            const iREAL gx = std::max((iREAL)0, std::max(aminx - bmaxx, bminx - amaxx));
            const iREAL gy = std::max((iREAL)0, std::max(aminy - bmaxy, bminy - amaxy));
            const iREAL gz = std::max((iREAL)0, std::max(aminz - bmaxz, bminz - amaxz));
            if (gx * gx + gy * gy + gz * gz <= margin2)
            {
              bool solved2d = false;
              if (which == PairSolver::Hybrid2dPair)
              {
                solved2d = delta::contact::detection::coplanarParallelSolver(
                    w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
                    w.B.x.data() + i, w.B.y.data() + i, w.B.z.data() + i,
                    xPA[i], yPA[i], zPA[i], xPB[i], yPB[i], zPB[i]);
              }
              if (!solved2d)
              {
                delta::contact::detection::bfSolver(
                    w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
                    w.B.x.data() + i, w.B.y.data() + i, w.B.z.data() + i,
                    xPA[i], yPA[i], zPA[i], xPB[i], yPB[i], zPB[i]);
              }
              dx = xPB[i] - xPA[i];
              dy = yPB[i] - yPA[i];
              dz = zPB[i] - zPA[i];
            }
            else
            {
              dx = dy = dz = 1e9;   /* far: no contact possible */
            }
          }
          const iREAL d2 = dx * dx + dy * dy + dz * dz;
          out.contacts += (d2 <= margin2);
          out.fallback += failed[i];
          out.checksum += d2 + xPA[i] + yPB[i];
        }
      }
    }
  }
  else
  {
    std::vector<iREAL> pA(3), pB(3);
    for (int r = 0; r < reps; ++r)
    {
      if (r == 0) t0 = now();
      for (int ai : w.aIdx)
      {
        const int a = ai * 3;
        for (int b = 0; b < nb; ++b)
        {
          const int bi = b * 3;
          bool failed = false;
          if (which == PairSolver::BF)
          {
            delta::contact::detection::bfSolver(
                w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
                w.B.x.data() + bi, w.B.y.data() + bi, w.B.z.data() + bi,
                pA[0], pA[1], pA[2], pB[0], pB[1], pB[2]);
          }
          else if (which == PairSolver::PenaltyScalar)
          {
            delta::contact::detection::penaltySolver(
                w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
                w.B.x.data() + bi, w.B.y.data() + bi, w.B.z.data() + bi,
                pA[0], pA[1], pA[2], pB[0], pB[1], pB[2],
                margin / 16.0, failed);
          }
          else
          {
            const bool usedPenalty =
                delta::contact::detection::penaltyBoundaryAwareSolver(
                    w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
                    w.B.x.data() + bi, w.B.y.data() + bi, w.B.z.data() + bi,
                    pA[0], pA[1], pA[2], pB[0], pB[1], pB[2]);
            failed = !usedPenalty;
          }
          const iREAL dx = pB[0] - pA[0];
          const iREAL dy = pB[1] - pA[1];
          const iREAL dz = pB[2] - pA[2];
          const iREAL d2 = dx * dx + dy * dy + dz * dz;
          out.contacts += (d2 <= margin2);
          out.fallback += failed ? 1 : 0;
          out.checksum += d2 + pA[0] + pB[1];
        }
      }
    }
  }

  out.ns_per_pair = 1e9 * (now() - t0) /
                    (double(reps) * double(w.pairs()));
  out.contacts /= reps;
  out.fallback /= reps;
  return out;
}

struct Wall
{
  std::vector<iREAL> x, y, z;
  int triangles = 0;
};

Wall makeWall(int n, iREAL x0, iREAL zc)
{
  Wall w;
  const iREAL h = 0.002;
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

struct WrapperRow
{
  double ms_per_call = 0.0;
  long contacts = 0;
};

WrapperRow timeWrapper(const Wall& a, const Wall& b, const std::string& solver, int reps)
{
  WrapperRow out;
  double t0 = 0.0;
  for (int r = 0; r < reps; ++r)
  {
    if (r == 0) t0 = now();
    std::vector<delta::contact::contactpoint> cps;
    if (solver == "bruteforce")
      cps = delta::contact::detection::bf(
          a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (solver == "penalty")
      cps = delta::contact::detection::penalty(
          a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (solver == "penalty-boundary-aware")
      cps = delta::contact::detection::penaltyBoundaryAware(
          a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (solver == "hybrid")
      cps = delta::contact::detection::hybridWithPerTriangleFallBack(
          a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else if (solver == "hybrid2d")
      cps = delta::contact::detection::hybrid2dWithPerTriangleFallBack(
          a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    else
      cps = delta::contact::detection::hybridWithPerBatchFallBack(
          a.x.data(), a.y.data(), a.z.data(), a.triangles, 0.002, true, 1,
          b.x.data(), b.y.data(), b.z.data(), b.triangles, 0.002, true, 2);
    out.contacts = static_cast<long>(cps.size());
  }
  out.ms_per_call = 1000.0 * (now() - t0) / reps;
  return out;
}

struct ConvexTiming
{
  double ns_per_pair = 0.0;
  long contacts = 0;
  double checksum = 0.0;
};

delta::contact::detection::ConvexBody makeCubeConvex(iREAL cx, iREAL cy, iREAL cz, iREAL half)
{
  std::vector<iREAL> xyz;
  xyz.reserve(24);
  for (int sx = -1; sx <= 1; sx += 2)
    for (int sy = -1; sy <= 1; sy += 2)
      for (int sz = -1; sz <= 1; sz += 2)
      {
        xyz.push_back(cx + sx * half);
        xyz.push_back(cy + sy * half);
        xyz.push_back(cz + sz * half);
      }
  return delta::contact::detection::makeConvexBody(xyz);
}

ConvexTiming timeConvex(int reps)
{
  const int nGap = 200;
  std::vector<delta::contact::detection::ConvexBody> bodies;
  bodies.reserve(nGap);
  const iREAL half = 0.03;
  for (int i = 0; i < nGap; ++i)
  {
    const iREAL gap = -0.004 + 0.008 * iREAL(i) / iREAL(nGap - 1);
    bodies.push_back(makeCubeConvex(2.0 * half + gap, 0.0, 0.0, half));
  }
  const delta::contact::detection::ConvexBody A =
      makeCubeConvex(0.0, 0.0, 0.0, half);

  ConvexTiming out;
  double t0 = 0.0;
  for (int r = 0; r < reps; ++r)
  {
    if (r == 0) t0 = now();
    for (int i = 0; i < nGap; ++i)
    {
      const delta::contact::detection::ConvexContact c =
          delta::contact::detection::convexContact(A, bodies[i]);
      out.contacts += (c.intersecting || c.distance <= 0.004) ? 1 : 0;
      out.checksum += c.distance + c.depth;
    }
  }
  out.ns_per_pair = 1e9 * (now() - t0) / (double(reps) * double(nGap));
  out.contacts /= reps;
  return out;
}

void csvWrite(std::ofstream& csv, const std::string& section,
              const std::string& solver, const std::string& workload,
              int threads, double nsPerPair, double msPerCall,
              long contacts, long fallback, double checksum)
{
  csv << section << "," << solver << "," << workload << "," << threads << ","
      << nsPerPair << "," << msPerCall << "," << contacts << ","
      << fallback << "," << checksum << "\n";
}

}  // namespace

int main(int argc, char** argv)
{
  std::string csvPath;
  for (int i = 1; i < argc; ++i)
  {
    if (std::string(argv[i]) == "--csv" && i + 1 < argc)
      csvPath = argv[++i];
  }
  std::ofstream csv;
  if (!csvPath.empty())
  {
    csv.open(csvPath.c_str());
    csv << "section,solver,workload,threads,ns_per_pair,ms_per_call,contacts,fallback,checksum\n";
  }

  const int pairReps = envInt("BENCH_REPS", 1);
  const int wrapperReps = envInt("BENCH_WRAPPER_REPS", 1);
  const int convexReps = envInt("BENCH_CONVEX_REPS", 100);
#if DELTA_OMP
  const int threads = omp_get_max_threads();
#else
  const int threads = 1;
#endif

  std::printf("all_solvers_bench: OpenMP=%s threads=%d pair_reps=%d wrapper_reps=%d convex_reps=%d\n",
              DELTA_OMP ? "on" : "off", threads, pairReps, wrapperReps, convexReps);

  std::printf("\n=== 1. Pair solvers (single thread, identical triangle pairs) ===\n");
  std::printf("  %-36s %-24s %10s %10s %10s\n", "workload", "solver", "ns/pair", "contacts", "fallback");
  const std::vector<Workload> workloads = {walls(), randomPairs(), parallelPairs(), denseStack()};
  const PairSolver solvers[] = {PairSolver::BF, PairSolver::PenaltyScalar,
                                 PairSolver::PenaltyBlock,
                                 PairSolver::HybridPair,
                                 PairSolver::Hybrid2dPair,
                                 PairSolver::PenaltyBoundaryAware};
  for (const Workload& w : workloads)
  {
    if (csv.is_open())
      csv << "# workload " << w.name << " pairs=" << w.pairs() << "\n";
    for (PairSolver s : solvers)
    {
      const PairTiming t = timePairSolver(w, s, pairReps);
      std::printf("  %-36s %-24s %10.1f %10ld %10ld\n",
                  w.name.c_str(), solverName(s), t.ns_per_pair, t.contacts, t.fallback);
      if (csv.is_open())
        csvWrite(csv, "pair-solver", solverName(s), w.name, 1,
                 t.ns_per_pair, 0.0, t.contacts, t.fallback, t.checksum);
    }
  }

  std::printf("\n=== 2. Wrapper calls on two 4050-triangle coplanar walls (1.5 mm apart) ===\n");
  const int wallN = envInt("BENCH_WALL_N", 45);
  const Wall wallA = makeWall(wallN, 0.0, 0.0);
  const Wall wallB = makeWall(wallN, 0.0015, 0.0);
  std::printf("  wall triangles=%d  triangle pairs=%ld  reps=%d\n",
              wallA.triangles,
              static_cast<long>(wallA.triangles) * wallB.triangles, wrapperReps);
  const char* wrappers[] = {"bruteforce", "penalty", "penalty-boundary-aware",
                            "hybrid", "hybrid-batch", "hybrid2d"};
  /* The detection wrappers parallelize internally when the mesh clears the
   * fork/join grain, so these are max-thread numbers — record them as such. */
  const int wrapperThreads = delta::core::parallel::threads();
  std::printf("  threads=%d\n", wrapperThreads);
  std::printf("  %-24s %10s %10s\n", "solver", "ms/call", "contacts");
  for (const char* w : wrappers)
  {
    const WrapperRow r = timeWrapper(wallA, wallB, w, wrapperReps);
    std::printf("  %-24s %10.2f %10ld\n", w, r.ms_per_call, r.contacts);
    if (csv.is_open())
      csvWrite(csv, "wrapper", w,
               "4050-triangle walls (1.5 mm apart)", wrapperThreads, 0.0,
               r.ms_per_call, r.contacts, 0, 0.0);
  }

  std::printf("\n=== 3. Convex GJK/EPA contact on cube pairs (varied gaps) ===\n");
  const ConvexTiming cv = timeConvex(convexReps);
  std::printf("  convexContact %10.1f ns/pair  contacts=%ld (gap range -4..+4 mm)\n",
              cv.ns_per_pair, cv.contacts);
  if (csv.is_open())
    csvWrite(csv, "convex", "convexContact", "convex cube pairs (varied gaps)",
             1, cv.ns_per_pair, 0.0, cv.contacts, 0, cv.checksum);
  return 0;
}
