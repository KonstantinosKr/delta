/*
 * Solver-only comparison: bfSolver vs penaltySolver on identical triangle pairs,
 * measured both scalar (plain call loop) and SIMD (DELTA_OMP_SIMD inner loop
 * with the same fixed-A/linear-B layout the kernels use), plus a Newton-iteration
 * histogram. Single-threaded; no kernel wrapper or contact construction.
 *
 * Not a test. Run: ./build/solver_bench
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/Parallel.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/penalty.h"

namespace {

double now()
{
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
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
  std::vector<int> aIdx;  // outer triangles; every B is paired with each
  long pairs() const { return static_cast<long>(aIdx.size()) * B.tris; }
};

Geometry makeGrid(int n, iREAL x0, iREAL zc)
{
  Geometry g;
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
  for (int i = 0; i < w.A.tris; i += 33)  // ~500k pairs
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

Workload parallelPairs()
{
  Workload w;
  w.name = "parallel overlapping triangles (varied gap)";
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

struct Timing
{
  double ns_per_pair = 0.0;
  long contacts = 0;
  long failed = 0;
  double checksum = 0.0;
};

template <bool Simd, bool Penalty>
Timing timeSolver(const Workload& w, int reps)
{
  const iREAL margin2 = 0.004 * 0.004;
  const int nb = w.B.tris;
  std::vector<iREAL> xPA(nb), yPA(nb), zPA(nb), xPB(nb), yPB(nb), zPB(nb), d2(nb);
  std::vector<unsigned char> pfail(nb);
  iREAL* pa = xPA.data();
  iREAL* qa = yPA.data();
  iREAL* ra = zPA.data();
  iREAL* pb = xPB.data();
  iREAL* qb = yPB.data();
  iREAL* rb = zPB.data();
  iREAL* dd = d2.data();
  unsigned char* ff = pfail.data();
  const iREAL* BX = w.B.x.data();
  const iREAL* BY = w.B.y.data();
  const iREAL* BZ = w.B.z.data();
  Timing out;
  double t0 = 0.0;
  for (int r = 0; r < reps; ++r)
  {
    if (r == 0) t0 = now();
    for (int ai : w.aIdx)
    {
      const int a = ai * 3;
      const iREAL* ax = w.A.x.data() + a;
      const iREAL* ay = w.A.y.data() + a;
      const iREAL* az = w.A.z.data() + a;
      if constexpr (Simd)
      {
        DELTA_OMP_SIMD
        for (int b = 0; b < nb; ++b)
        {
          bool fail = false;
          if constexpr (Penalty)
            delta::contact::detection::penaltySolver(
                ax, ay, az, BX + b * 3, BY + b * 3, BZ + b * 3,
                pa[b], qa[b], ra[b], pb[b], qb[b], rb[b], 0.004 / 16.0, fail);
          else
            delta::contact::detection::bfSolver(
                ax, ay, az, BX + b * 3, BY + b * 3, BZ + b * 3,
                pa[b], qa[b], ra[b], pb[b], qb[b], rb[b]);
          ff[b] = fail;
          const iREAL dx = pb[b] - pa[b], dy = qb[b] - qa[b], dz = rb[b] - ra[b];
          dd[b] = dx * dx + dy * dy + dz * dz;
        }
      }
      else
      {
        for (int b = 0; b < nb; ++b)
        {
          bool fail = false;
          if constexpr (Penalty)
            delta::contact::detection::penaltySolver(
                ax, ay, az, BX + b * 3, BY + b * 3, BZ + b * 3,
                pa[b], qa[b], ra[b], pb[b], qb[b], rb[b], 0.004 / 16.0, fail);
          else
            delta::contact::detection::bfSolver(
                ax, ay, az, BX + b * 3, BY + b * 3, BZ + b * 3,
                pa[b], qa[b], ra[b], pb[b], qb[b], rb[b]);
          ff[b] = fail;
          const iREAL dx = pb[b] - pa[b], dy = qb[b] - qa[b], dz = rb[b] - ra[b];
          dd[b] = dx * dx + dy * dy + dz * dz;
        }
      }
      for (int b = 0; b < nb; ++b)
      {
        out.contacts += (dd[b] <= margin2);
        out.failed += ff[b];
        out.checksum += dd[b] + pa[b] + qb[b];
      }
    }
  }
  out.ns_per_pair = 1e9 * (now() - t0) / (reps * double(w.pairs()));
  out.contacts /= reps;
  out.failed /= reps;
  return out;
}

Timing timePenaltyBlock(const Workload& w, int reps)
{
  const iREAL margin2 = 0.004 * 0.004;
  const int nb = w.B.tris;
  std::vector<iREAL> xPA(3 * nb), yPA(3 * nb), zPA(3 * nb), xPB(3 * nb), yPB(3 * nb), zPB(3 * nb);
  std::unique_ptr<bool[]> failed(new bool[3 * nb]);
  Timing out;
  double t0 = 0.0;
  for (int r = 0; r < reps; ++r)
  {
    if (r == 0) t0 = now();
    for (int ai : w.aIdx)
    {
      const int a = ai * 3;
      delta::contact::detection::penaltySolverBlock(
          w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
          w.B.x.data(), w.B.y.data(), w.B.z.data(), nb,
          xPA.data(), yPA.data(), zPA.data(), xPB.data(), yPB.data(), zPB.data(), failed.get());
      for (int b = 0; b < nb; ++b)
      {
        const int i = b * 3;
        const iREAL dx = xPB[i] - xPA[i], dy = yPB[i] - yPA[i], dz = zPB[i] - zPA[i];
        const iREAL d2 = dx * dx + dy * dy + dz * dz;
        out.contacts += (d2 <= margin2);
        out.failed += failed[i];
        out.checksum += d2 + xPA[i] + yPB[i];
      }
    }
  }
  out.ns_per_pair = 1e9 * (now() - t0) / (reps * double(w.pairs()));
  out.contacts /= reps;
  out.failed /= reps;
  return out;
}

struct Accuracy
{
  long contacts_bf = 0, contacts_penalty = 0;
  long hit_mismatch = 0, hit_mismatch_converged = 0;
  long failed = 0;
  double max_distance_diff = 0.0, max_distance_diff_converged = 0.0;
};

Accuracy compareAccuracy(const Workload& w)
{
  const iREAL margin = 0.004;
  Accuracy out;
  for (int ai : w.aIdx)
  {
    const int a = ai * 3;
    for (int b = 0; b < w.B.tris; ++b)
    {
      iREAL ax[6], bx[6];
      bool failed = false;
      delta::contact::detection::bfSolver(
          w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
          w.B.x.data() + b * 3, w.B.y.data() + b * 3, w.B.z.data() + b * 3,
          ax[0], ax[1], ax[2], ax[3], ax[4], ax[5]);
      delta::contact::detection::penaltySolver(
          w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
          w.B.x.data() + b * 3, w.B.y.data() + b * 3, w.B.z.data() + b * 3,
          bx[0], bx[1], bx[2], bx[3], bx[4], bx[5],
          0.004 / 16.0, failed);
      const iREAL dbf = std::sqrt((ax[3]-ax[0])*(ax[3]-ax[0]) + (ax[4]-ax[1])*(ax[4]-ax[1]) + (ax[5]-ax[2])*(ax[5]-ax[2]));
      const iREAL dpen = std::sqrt((bx[3]-bx[0])*(bx[3]-bx[0]) + (bx[4]-bx[1])*(bx[4]-bx[1]) + (bx[5]-bx[2])*(bx[5]-bx[2]));
      const bool hbf = dbf <= margin, hpen = dpen <= margin;
      out.contacts_bf += hbf;
      out.contacts_penalty += hpen;
      out.failed += failed;
      const double diff = std::fabs(dbf - dpen);
      out.max_distance_diff = std::max(out.max_distance_diff, diff);
      if (hbf != hpen) ++out.hit_mismatch;
      if (!failed)
      {
        out.max_distance_diff_converged = std::max(out.max_distance_diff_converged, diff);
        if (hbf != hpen) ++out.hit_mismatch_converged;
      }
    }
  }
  return out;
}

std::vector<unsigned long> iterationHistogram(const Workload& w)
{
  const int buckets = MaxNumberOfNewtonIterations + 1;
  std::vector<unsigned long> hist(buckets, 0);
  for (int ai : w.aIdx)
  {
    const int a = ai * 3;
    for (int b = 0; b < w.B.tris; ++b)
    {
      iREAL xPA, yPA, zPA, xPB, yPB, zPB;
      int iterations = 0;
      delta::contact::detection::penaltySolver(
          w.A.x.data() + a, w.A.y.data() + a, w.A.z.data() + a,
          w.B.x.data() + b * 3, w.B.y.data() + b * 3, w.B.z.data() + b * 3,
          xPA, yPA, zPA, xPB, yPB, zPB, 0.004 / 16.0, iterations);
      hist[std::min(iterations, MaxNumberOfNewtonIterations)]++;
    }
  }
  return hist;
}

void printHistogram(const std::vector<unsigned long>& hist, long total)
{
  unsigned long peak = 1;
  for (auto c : hist) peak = std::max(peak, c);
  for (std::size_t i = 0; i < hist.size(); ++i)
  {
    const int width = static_cast<int>(std::lround(40.0 * hist[i] / peak));
    std::printf("    %s%2zu | %-40s %10lu %6.2f%%\n",
                i + 1 == hist.size() ? ">=" : "  ", i,
                std::string(width, '#').c_str(), hist[i],
                total ? 100.0 * hist[i] / total : 0.0);
  }
}

void report(const Workload& w, int reps)
{
  const Timing bf_s = timeSolver<false, false>(w, reps);
  const Timing pen_s = timeSolver<false, true>(w, reps);
  const Timing bf_v = timeSolver<true, false>(w, reps);
  const Timing pen_v = timePenaltyBlock(w, reps);
  const Accuracy acc = compareAccuracy(w);
  const std::vector<unsigned long> hist = iterationHistogram(w);
  const long total = w.pairs();
  std::printf("\n=== %s ===\n", w.name.c_str());
  std::printf("  pairs=%ld reps=%d thread=1\n", total, reps);
  std::printf("  %-8s %10s %10s %12s %10s\n",
              "solver", "scalar ns", "simd ns", "contacts", "failed");
  std::printf("  %-8s %10.1f %10.1f %12ld %10s\n",
              "bf", bf_s.ns_per_pair, bf_v.ns_per_pair, bf_s.contacts, "-");
  std::printf("  %-8s %10.1f %10.1f %12ld %10ld\n",
              "penalty", pen_s.ns_per_pair, pen_v.ns_per_pair, pen_s.contacts, pen_s.failed);
  std::printf("  penalty/bf: scalar %.2fx, simd %.2fx; simd speedup: bf %.2fx, penalty %.2fx\n",
              pen_s.ns_per_pair / bf_s.ns_per_pair,
              pen_v.ns_per_pair / bf_v.ns_per_pair,
              bf_s.ns_per_pair / bf_v.ns_per_pair,
              pen_s.ns_per_pair / pen_v.ns_per_pair);
  std::printf("  accuracy: contacts bf=%ld penalty=%ld; hit mismatches=%ld "
              "(all) / %ld (certified); max |d_pen-d_bf|=%.3e (all) / %.3e (certified)\n",
              acc.contacts_bf, acc.contacts_penalty,
              acc.hit_mismatch, acc.hit_mismatch_converged,
              acc.max_distance_diff, acc.max_distance_diff_converged);
  std::printf("  Newton iterations (N=%ld):\n", total);
  printHistogram(hist, total);
}

}  // namespace

int main()
{
  std::printf("penalty MaxNumberOfNewtonIterations = %d\n",
              MaxNumberOfNewtonIterations);
  const Workload wallsWork = walls();
  const Workload randomWork = randomPairs();
  const Workload parallelWork = parallelPairs();
  report(wallsWork, 2);
  report(randomWork, 2);
  report(parallelWork, 2);
  return 0;
}
