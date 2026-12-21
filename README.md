# Delta

## Major updates

- 2026-12-21: Benchmark campaign (SSE2/AVX2, 16 CPUs) — penalty-block SIMD
  verdicts, hybrid Newton cap reduced to 4, hybrid-variant duplication
  identified. See `docs/SOLVER-FINDINGS.md` and
  `tools/bench/results/20261221-161008/`.
- 2026-12-21: Layout change — all build trees now live under `builds/`
  (`builds/build_main` for daily work); `tools/bench/make_report.py`
  generates plots/setup diagrams and `report.pdf` from a benchmark run.

## Layout

```
src/core/     shared platform: ParticleRecord, State, FrameStaging, mbcfp/STL readers
              (read.cpp; there is no separate geometry/loaders directory)
src/dim2/     the 2D solver (circles and triangles, SAT narrowphase)
src/dim3/     the 3D solver
  contact/    broad + narrow phase, contact forces
              detection/: sphere, bf, penalty, coplanar, hybrid,
              penalty_boundary_aware, convexity, convex_narrowphase,
              tri_bvh, obstacle_bvh
  geometry/   mesh/ (exact), hull/ (approximate), structure/ and operators/
  dynamics/   integration, inertia, rotation
  world/      objects, scenarios, obstacles
  io/         VTU writer
  backends/   serial (Engine) and amrex (DemAmrexEngine, particle container,
              GridHierarchy for the four grid modes, DtController)
apps/         one directory per app
  dem3d/      main.cpp, backend.h, tools/ (scenario generators), viz/ (ParaView sessions)
  dem2d/      main.cpp
tests/        one executable per suite (ctest), plus thesis/ (opt-in)
docs/         ARCHITECTURE (how the code works), SPEC, thesis mapping,
              penalty-boundary-aware.pdf (math notes), roadmap/plans,
              historical notes and the hopper bug report; figures/videos are
              generated into output/report/ and output/big/
TODO.md       current open work list (correctness, performance, thesis gaps)
tools/        build_amrex.sh (vendored AMReX bootstrap), bench/ (measurements),
              report/ (regenerates the bug-report figures and video)
tests/thesis/ thesis reference implementation of the hierarchy + contact law,
                opt-in (-DDELTA_BUILD_AMREX_CONTACT=ON); nothing links it
third_party/  vendored AMReX install (git-ignored)
input/dim3/   scenarios (*.mbfcp) and geometry (*.STL)
output/       generated artefacts, git-ignored
```

## Build

```sh
cmake -S . -B builds/build -DCMAKE_BUILD_TYPE=Release
cmake --build builds/build -j && (cd builds/build && ctest)   # all tests pass on the serial build
```

Binaries: `delta` (3D) and `delta2d` (2D), both take `--help`.

`delta` runs either 3D backend from the same binary (`--scenario diagonal` runs
the thesis 7.3 two-body setup; `--collision-model sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid|hybridbatches` selects the narrowphase, default sphere):

```sh
./builds/build_main/delta --backend serial              # default
./builds/build_main/delta --backend serial --collision-model convex
./builds/build_main/delta --backend serial --collision-model penalty-boundary-aware
./builds/build_main/delta --backend amrex               # parallel, uniform grid
./builds/build_main/delta --backend amrex --mode regular  # parallel, refined to smallest body
./builds/build_main/delta --backend amrex --mode adaptive   # levels by body size
./builds/build_main/delta --backend amrex --mode reluctant  # refine only approaching pairs
./builds/build_main/delta --backend amrex --mode reluctant --dt-source grid  # ch.7 step bound
```

`--mode` applies to the amrex backend only:

| mode | grid |
|---|---|
| `nogrid` | original uniform tiling (`dx` from the largest body) |
| `regular` | thesis 6.3, `dx` from the smallest body, halo widened to cover the largest |
| `adaptive` | thesis 6.3/6.4.2, every body on its natural level, coarse bodies inherited downwards as virtual particles |
| `reluctant` | ch. 7, everything starts on the mono-cell and a cell is refined only when it holds >= 2 approaching bodies |

All four must produce the same contact set - that is what `tests/grid_modes_test.cpp`
asserts. `adaptive`/`reluctant` are single-rank only: they replace AMReX's
neighbour list with the hierarchy, so there is no cross-rank ghost exchange.

`--dt-source grid` hands the step to the chapter-7 controller
(`tests/dt_controller_test.cpp`). It is supported for `adaptive` and `reluctant`
only; the app rejects it for `nogrid`/`regular`, whose engine paths use the
uniform AMReX neighbour list rather than `GridHierarchy`. The controller only
tightens the step you asked for, since that value carries the explicit-stability
limit of the contact spring.

For the full architecture and data flow, read `docs/ARCHITECTURE.md`.

## Narrowphase models

| `--collision-model` | Solver | Notes |
|---|---|---|
| `sphere` | analytic sphere–sphere / sphere–mesh | default; real overlap depth |
| `convex` | convexity load check + GJK/EPA; non-convex BVH + triangle path | cached hull support sets, lazy obstacle BVH |
| `bruteforce` | 15 primitive evaluations per triangle pair | exact oracle |
| `penalty` | Algorithm 5 penalty Newton (SIMD block solver); coplanar pre-check → `bfSolver` fallback | coplanar walls now correct and skip Newton; failed pairs fall back to exact brute force |
| `penalty-boundary-aware` | interior penalty only when certified; otherwise exact 6 vertex–face + 9 edge–edge + coplanar/parallel 2D solver | separate model, no brute-force rerun; CLI alias `penaltyboundaryaware` |
| `hybrid` / `hybridbatches` | penalty first, per-triangle-pair brute-force fallback | bit-identical to brute force |

Math and comparison of the two penalty variants: `docs/penalty-boundary-aware.pdf`
(generated by `tools/report/make_penalty_boundary_pdf.py`, dated 2026-12-20).

## Benchmarks

Run the complete benchmark suite (build, all ctest tests, and every solver
benchmark) on a dedicated machine with one command:

```sh
tools/bench/run_all.sh
```

It builds default SSE2 and AVX2 (when supported), runs every configured ctest
test, then runs `solver_bench`, `all_solvers_bench` (bf, penalty scalar/block,
penalty-boundary-aware, wrappers, convex GJK/EPA, CSV output) and
`parallel_bench` (engine models and thread scaling). Results are written under
`tools/bench/results/<UTC timestamp>/`. See `tools/bench/README.md` for the
descriptions of every test and benchmark table, environment overrides, and
output file columns.

### December 2026 campaign (16 CPUs, SSE2 + AVX2)

Latest full run: `tools/bench/results/20261221-161008` (all 18 ctest tests
pass on both builds). Conclusions: `docs/SOLVER-FINDINGS.md`.

**The workloads.** Two 45x45 triangle grids in the *same* plane shifted
1.5 mm laterally (the degenerate coplanar case), random oriented pairs, and
near-parallel pairs with a 0.5–3.5 mm gap; plus convex cube pairs (GJK/EPA)
and two engine scenes (36-box pile, 15 651-body hopper).

![Coplanar walls workload](docs/benchmarks/setup_coplanar_walls.png)
![Random pairs workload](docs/benchmarks/setup_random_pairs.png)
![Parallel overlap workload](docs/benchmarks/setup_parallel_overlap.png)
![Convex cubes workload](docs/benchmarks/setup_convex_cubes.png)

**Per-pair latency** (ns/pair, 1 thread, lower is better). `penalty-block`
(SIMD Newton) is the fastest solver on every workload — 21 ns on coplanar
walls, where it detects coplanarity and exits early (all pairs fall back to
exact brute force at wrapper level). AVX2 roughly halves its cost versus
SSE2. `bf` does not benefit from SIMD (branch-heavy) but is the fastest
*accurate* model on degenerate-heavy geometry.

![Pair solver latency](docs/benchmarks/pair_solvers.png)

**Full wrapper calls** on the wall workload (ms/call, log scale). All
accurate models cluster at ~340–400 ms; `penalty-boundary-aware` costs ~12×
(4.4 s) but matches bf exactly — it is the accuracy oracle, not a production
default.

![Wrapper calls](docs/benchmarks/wrapper_calls.png)

**Thread scaling**, 1 → 16 threads (AVX2). Kernels reach 8–9× on the
16.4 M-pair wall workload; engine models 5.3–7.1× on the 36-box pile; the
hopper (15 651 bodies) caps at ~1.8× because the serial driver/broadphase
dominates — the next optimization target, not the solvers.

![Kernel parallel speedup](docs/benchmarks/kernel_speedup.png)
![36-box pile scaling](docs/benchmarks/thread_scaling.png)
![Hopper scaling](docs/benchmarks/hopper.png)

(The hopper uses the Sphere model, which has no SIMD path — SSE2 and AVX2
differences there are compile noise, so its plot averages the two builds.)

Bottom line: default to `hybrid`/`penalty-block` with AVX2 for converging
meshes and plain `bruteforce` for degenerate-heavy ones; both are
bf-accurate. Raw plots and diagrams for every run are in
`tools/bench/results/<run>/plots/` (regenerate with
`tools/bench/make_report.py`).

One CMake project builds the core, `apps/dem3d` (`delta`), and the default test
suites. The AMReX backend is built whenever an AMReX install is found; a machine
without one builds serial-only instead of failing. The thesis reference suites
in `tests/thesis/` are opt-in (`-DDELTA_BUILD_AMREX_CONTACT=ON`, default OFF) and
nothing in the core links them. Options: `-DDELTA_USE_AMREX=OFF` forces the
serial build, `-DDELTA_BUILD_AMREX_CONTACT=OFF` keeps the experiment tree out.
The AMReX install is built by `tools/build_amrex.sh`.

The MPI test (`dem_phase1_amrex`, run at 1 and 2 ranks) is only configured when
AMReX itself was built with MPI; the vendored 25.11 install is built with
`AMReX_MPI=OFF`, so it is skipped there with a status message.

We present a novel DEM (discrete element method) code with explicit time stepping. DEM codes simulate billions of small particles that interact with each other primarily through collisions. Different to state-of-the-art codes, we rely on triangulated non-spherical particles. This is computationally demanding, and we thus devise an asynchronous data exchange communication technique using MPI (Message Passing Interface) on manycore supercomputers, we discuss possible solutions to handle ghost particles that overlap multiple subdomains. At the compute node level, shared memory parallelism as well as vectorised SIMD executions are studied. On the algorithmic side, we explore a hybrid parallelisation approach and memory layouts that are suited to combine robust exact geometry checks with a fast penalty-based method.

The following research would not have been possible without the funding from both the Engineering and Physical Sciences Research Council (EPSRC) and EDF Energy Generation.

I would like to thank Durham University for the supercomputing resources and technical assistance. This work was made possible with the use of Durham University's local HPC facilities Hamilton and Intel Xeon Phi coprocessor cluster. I appreciate the support from Intel through Durham's Intel Parallel Computing Centre (IPCC) which gave me access to latest Intel software. I also made use of the facilities of N8 HPC provided and funded by the N8 consortium and EPSRC (Grant No. N8HPC_DUR_TW_PEANO). The Centre is coordinated at the time by the Universities of Leeds and Manchester. I'm also grateful for the access to ATHOS HPC resources provided by EDF R\&D in France and Advanced Research Computing High End Resource (ARCHER) HPC services at the Edinburgh Parallel Computing Centre.

Experiment videos can be found here: https://www.youtube.com/channel/UCZNTVjbweeKB0eKhsqBmXZQ

Konstantinos Krestenitis (contact @ ikonstantinos [dot] com)
