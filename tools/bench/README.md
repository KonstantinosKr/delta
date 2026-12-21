# Benchmark runner (`tools/bench/`)

Master script:

```sh
tools/bench/run_all.sh
```

It configures and builds the project in Release (portable/default SSE2, and
AVX2 as a second build when `/proc/cpuinfo` advertises `avx2`), runs **every
configured ctest test**, then runs all solver benchmark executables:

- `solver_bench` — solver-only scalar/SIMD bf vs penalty + accuracy/histogram
- `all_solvers_bench` — bf, penalty scalar/block, penalty boundary-aware,
  wrapper-level kernels, convex GJK/EPA + optional CSV
- `parallel_bench` — engine per-model and thread-scaling benchmarks

Results go to `tools/bench/results/<UTC timestamp>/` by default.

## Usage and environment

```sh
# on the benchmark machine
tools/bench/run_all.sh

# custom output, thread list, disable AVX2 second build
OUT=/tmp/delta-bench RUN_AVX2=off BENCH_THREADS=1,2,4,8,16 tools/bench/run_all.sh

# force/disable AMReX (otherwise CMake auto-detects it)
WITH_AMREX=on  tools/bench/run_all.sh
WITH_AMREX=off tools/bench/run_all.sh
```

| Variable | Default | Meaning |
|---|---|---|
| `OUT` | `tools/bench/results/<UTC-time>` | result directory |
| `BUILD_ROOT` | `builds/` | where `build-bench-<label>/` trees are created |
| `JOBS` | `nproc` | build parallelism |
| `BENCH_THREADS` | 1,2,4,8 up to cores | comma-separated thread counts for `parallel_bench` |
| `RUN_AVX2` | `auto` | `auto` = on if CPU has AVX2, else `on`/`off` |
| `RUN_SSE2` | `0` | also build/benchmark the SSE2 variant (report ignores it) |
| `WITH_AMREX` | unset (CMake auto-detect) | `on`/`off` override `DELTA_USE_AMREX` |
| `DELTA_BENCH_CMAKE_FLAGS` | disable VTK/assimp | extra CMake arguments |
| `TEST_TIMEOUT` | `600` | per-ctest timeout in seconds |
| `RUN_TESTS` / `RUN_SOLVERS` | `1` / `1` | skip test or benchmark phases if `0` |
| `BENCH_REPS` | `1` | pair-solver repetitions in `all_solvers_bench` |
| `BENCH_WRAPPER_REPS` | `1` | wall-wrapper repetitions in `all_solvers_bench` |
| `BENCH_CONVEX_REPS` | `100` | convex cube-pair repetition count |

Requirements: CMake >= 3.20, C++ compiler, `ctest` (from CMake), and bash.
Ninja is optional (used if found). No Python is required by the master script.
An AMReX build is used automatically when CMake finds AMReX.

## Test suite descriptions (every configured ctest test)

The default serial build has **16 tests**. AMReX-only and opt-in thesis tests
appear only when `DELTA_USE_AMREX`/`DELTA_BUILD_AMREX_CONTACT` are enabled.
The master script records the exact configured test list in
`<label>-ctest-list.txt`, the complete log in `<label>-ctest.txt`, and a
per-test TSV (`name`, `status`, `seconds`) in `<label>-tests.tsv`.

### Default tests

| ctest name | Source | What it verifies |
|---|---|---|
| `viz_write` | `tests/viz_write_test.cpp` | `.vtu`/`.pvd` writer staging/validation and round-trip output |
| `dem_phase0` | `tests/dem_phase0_test.cpp` | Contact force direction, friction/Coulomb clamp, wall resting/impact, infinite-mass obstacles, inverse inertia edge cases, energy, SO(3), Sphere/Convex engine smoke tests |
| `dem2d` | `tests/dem2d_test.cpp` | 2D circles/triangles, SAT narrowphase, broadphase equivalence, integration/energy |
| `dem2d_viz` | `tests/dem2d_viz_test.cpp` | 2D VTU/PVD content checks (active in Release) |
| `narrowphase` | `tests/narrowphase_test.cpp` | bf/penalty/hybrid analytic cases, unequal triangle counts, coplanar fast path, bit-exact fallback, degeneracy/scale sweep, fallback stats |
| `broadphase` | `tests/broadphase_test.cpp` | Verlet candidate cache superset/reuse/rebuild/invalidation, flat cells, forward half-stencil, obstacle pairing, rebuild counts |
| `bvh` | `tests/bvh_test.cpp` | Triangle AABB BVH, BVH-vs-BVH pair traversal, static obstacle index against brute-force overlap |
| `convex_narrowphase` | `tests/convex_narrowphase_test.cpp` | Convexity classification, GJK/EPA vs `bf` oracle, touching/degenerate cases, large-coordinate tolerance, coplanar EPA witnesses |
| `convex_engine` | `tests/convex_engine_test.cpp` | Engine `CollisionModel::Convex` dispatch, cache refresh/edits, TriBvh non-convex path, ObstacleBvh filtering/order, mixed convex/non-convex/sphere pairs |
| `penalty_boundary_aware` | `tests/penalty_boundary_aware_test.cpp` | Pair helper and batch API vs `bf`: vertex-face, edge-edge, parallel/coplanar, touching, degenerate, random batches, contact conventions |
| `regression` | `tests/regression_test.cpp` | Latent-bug regressions: mesh bounds/scale, scenario IDs/mass/radii, force/inertia edge cases |
| `stl_read` | `tests/stl_read_test.cpp` | Native STL ASCII/binary reader: header counts, exact first triangle, truncation/missing-file rejection |
| `hopper` | `tests/hopper_test.cpp` | `hopper.mbfcp` loading/contact law and short finite run |
| `hopper_fall` | `tests/hopper_fall_test.cpp` | 10 spheres dropped into meshed funnel/floor, sphere-mesh and sphere-sphere contacts, gravity/integrator |
| `parallel` | `tests/parallel_test.cpp` | OpenMP determinism: 1 vs N threads bit-identical contacts/state for every model plus direct kernel parity |
| `frame_staging` | `tests/frame_staging_test.cpp` | FrameStaging validation/ASCII `.vtu` round-trip and rejection of malformed geometry |

### AMReX-only tests (when `DELTA_USE_AMREX=ON`)

| ctest name | Source | What it verifies |
|---|---|---|
| `grid_modes` | `tests/grid_modes_test.cpp` | NoGrid/Regular/Adaptive/Reluctant contact-pair equivalence, GridHierarchy stats/half-stencil/virtual links, Reluctant refinement criterion, dynamic-dt engine smoke |
| `dt_controller` | `tests/dt_controller_test.cpp` | Chapter-7 controller: gap/approach states, critical local step, no-tunnelling, growth cap, defaults (`dtMin=1e-4`) |
| `dem_phase1_amrex_np1` | `tests/dem_phase1_amrex_test.cpp` | AMReX engine at 1 rank: serial-vs-AMReX parity and particle distribution (requires MPI-enabled AMReX) |
| `dem_phase1_amrex_np2` | `tests/dem_phase1_amrex_test.cpp` | Same AMReX test at 2 ranks (ghost exchange/redistribution; MPI MPICH/OpenMPI) |

### Opt-in thesis reference tests (`DELTA_BUILD_AMREX_CONTACT=ON`, needs AMReX)

| ctest name | Source | What it verifies |
|---|---|---|
| `thesis_grid` | `tests/thesis/test_grid.cpp` | Reference-grid morphologies, level rules, virtual particles, refinement/coarsening statistics |
| `thesis_physics` | `tests/thesis/test_physics.cpp` | Reference contact law/walls/energy/diagnostics against the thesis contract |

## Benchmark test descriptions (every workload/table)

### `solver_bench` — scalar vs SIMD pair solver (single thread)

| Workload | What is generated | Measured columns |
|---|---|---|
| Coplanar 4050-triangle walls | Two 45×45-grid coplanar walls 1.5 mm apart; ~500k triangle pairs | ns/pair scalar (`penaltySolver` loop), SIMD block (`penaltySolverBlock`), bf scalar/SIMD; contacts, failed; accuracy vs `bf`; Newton-iteration histogram |
| Random oriented pairs | 200 random A triangles × 1000 random B triangles; ~200k pairs | same columns |
| Parallel overlapping triangles | One A triangle × 200k parallel B triangles with varied gaps | same columns |

This is the direct kernel microbenchmark: it isolates Newton cost, block SIMD
speedup, fallback/failed rates and `bf`/penalty distance agreement. It does not
construct `contactpoint` objects.

### `all_solvers_bench` — every narrowphase solver

Outputs a console table plus `--csv <path>` with columns:

`section,solver,workload,threads,ns_per_pair,ms_per_call,contacts,fallback,checksum`

| Section | Solvers | Workload | Meaning of columns |
|---|---|---|---|
| `pair-solver` | `bruteforce`, `penalty-scalar`, `penalty-block`, `hybrid-pair`, `penalty-boundary-aware` | Coplanar 4050-tri walls (~500k pairs), random oriented pairs (~200k), parallel overlapping faces (~200k) | `ns_per_pair` = solver-only loop time; `contacts` = pairs with distance ≤ 4 mm; `fallback` = failed/certificate/boundary-feature count; `checksum` sanity value |
| `wrapper` | `bruteforce`, `penalty`, `penalty-boundary-aware`, `hybrid`, `hybrid-batch` | Two 4050-triangle coplanar walls (1.5 mm apart), `BENCH_WALL_N` triangles per wall | `ms_per_call` = full narrowphase wrapper call; `contacts` = returned contactpoints |
| `convex` | `convexContact` | 200 cube pairs with gaps from −4 mm to +4 mm, repeated `BENCH_CONVEX_REPS` times | `ns_per_pair` = GJK/EPA call time; `contacts` = intersecting/within 4 mm; `checksum` = distance/depth sum |

`pair-solver` rows use the triangle-level solvers directly; `wrapper` adds
contactpoint construction, `hardenNormal`, acceptance filtering and stats
collection; `convex` exercises the convex GJK/EPA body path.

### `parallel_bench` — engine-level models and thread scaling

| Section | Models / kernels | Threads | Measured columns |
|---|---|---|---|
| 1. Hopper | `CollisionModel::Sphere`, `input/dim3/hopper.mbfcp`, 15 651 bodies, 20 steps | `BENCH_THREADS` (default auto list) | ms/step, speedup vs 1T |
| 2. 36-box pile + floor | `Sphere`, `BruteForce`, `Penalty`, `PenaltyBoundaryAware`, `HybridOnBatches`, `HybridOnTrianglePairs`, `Convex`; 10 steps | `BENCH_THREADS` | ms/step, speedup vs 1T |
| 3. Kernel call | `bf`, `penalty`, `penalty-boundary-aware`, `hybrid`, `hybrid-batch` on two 4050-triangle walls | 1 vs max thread count | ms/call, contact count, speedup |

Section 1 isolates driver/broadphase/force scaling for the real hopper; section
2 compares every engine narrowphase model on the same box pile; section 3
measures kernel-level parallel speedup on a large enough mesh to clear the
fork/join grain.

## Master output files

For each build label (`sse2`, and `avx2` when enabled/available):

| File | Contents |
|---|---|
| `environment.txt` | date/host/cores/git commit/compiler/CMake/thread list/flags |
| `<label>-configure.txt`, `<label>-build.txt` | CMake configure and build logs |
| `<label>-ctest.txt`, `<label>-ctest-list.txt`, `<label>-tests.tsv` | full test log, configured test list, per-test status/seconds |
| `<label>-solver_bench.txt` | `solver_bench` console output |
| `<label>-all_solvers_bench.txt`, `<label>-all_solvers.csv` | all-solvers console table and machine-readable CSV |
| `<label>-parallel_bench.txt` | engine/thread-scaling benchmark output |
| `summary.md` | run summary, settings, result file listing |

The historical `tools/bench/comparisons.md` table description is preserved as
the reference format; master runs produce the raw logs/CSV needed to refresh
it. The older focused `run_comparisons.sh`/`bench.py`/`verify.sh` harnesses
were removed; use `run_all.sh` for the complete suite.

Consolidated conclusions from the December-2026 campaign (solver verdicts,
hybrid duplication, Newton-cap experiment, roadmap) are written up in
`docs/SOLVER-FINDINGS.md`; `python3 tools/bench/make_report.py [results-dir]`
regenerates the plots, setup diagrams and `report.pdf` for a run.
