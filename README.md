# Delta

## Major updates

- 2026-12-22: Hybrid AABB fallback precheck — hybrid is now the fastest
  exact model on every geometry (walls 66 vs bruteforce 320 ms, soup 19 vs
  61 ms, stacks 147 vs 329 ms). See `docs/SOLVER-FINDINGS.md` and
  `tools/bench/results/20261222-083127/`.
- 2026-12-21: Benchmark campaign (AVX2, 16 CPUs) — penalty-block SIMD
  verdicts, hybrid Newton cap reduced to 4, hybrid-variant duplication
  identified. See `docs/SOLVER-FINDINGS.md` and
  `tools/bench/results/20261222-083127/`.
- 2026-12-21: Layout change — all build trees now live under `builds/`
  (`builds/build_main` for daily work); `tools/bench/make_report.py`
  generates plots/setup diagrams and `report.pdf` from a benchmark run.
- 2026-12-20: New triangle narrowphase models — AVX2/SSE2 vectorized
  penalty block, penalty-boundary-aware accuracy oracle, coplanar fast path
  and hybrid fallback. See `docs/SOLVER-FINDINGS.md` and
  `docs/penalty-boundary-aware.pdf`.
- 2026-12-19: Collision-model selection and narrowphase/broadphase
  integration — `--collision-model` (`sphere`, `convex`, `bruteforce`,
  `penalty`, `penalty-boundary-aware`, `hybrid`), Verlet-pair/flat-grid
  broadphase, triangle/obstacle BVH pruning, and convex GJK/EPA engine path.
  See `docs/ARCHITECTURE.md`.
- 2026-12-19: Contact/physics/IO hardening and expanded CTest coverage —
  wired suites for `dem_phase0`, `narrowphase`, `broadphase`, `bvh`,
  `convex_narrowphase`, `convex_engine`, `penalty_boundary_aware`,
  `regression`, `stl_read`, `hopper`, `hopper_fall`, and `frame_staging`.
  See `docs/ARCHITECTURE.md`.
- 2026-11-15: OpenMP threading and `omp simd` vectorization added to serial
  narrowphase/particle loops; `parallel_test` enforces 1-vs-N bit-identical
  results and `parallel_bench` measures model/kernel scaling. See
  `docs/PARALLEL-PLAN.md`.
- 2026-11-14: AMReX backend integrated and default when AMReX is found —
  `delta --backend serial|amrex`, grid modes `nogrid`/`regular`/`adaptive`/
  `reluctant`, `--dt-source grid` chapter-7 controller, and vendored AMReX
  bootstrap. See `docs/REPORT-amrex-backend.md` and
  `docs/ARCHITECTURE.md`.
- 2026-11-14: Project restructured into `src/{core,dim2,dim3}`, `apps/`,
  `tests/`, `tools/`, `docs/`; added `delta2d` and CMake build, removed
  legacy `multiscale`/`zoltan`/Peano trees, and moved to VTK-free VTU plus
  native STL/mbfcp readers. See `README.md` Layout and
  `docs/ARCHITECTURE.md`.

## Layout

```
src/core/     shared platform: ParticleRecord, State, FrameStaging, mbcfp/STL readers
              (read.cpp; there is no separate geometry/loaders directory)
src/dim2/     the 2D solver (circles and triangles, SAT narrowphase)
src/dim3/     the 3D solver
  contact/    broad + narrow phase, contact forces
              detection/: sphere, bruteforce, penalty, coplanar, hybrid,
              penalty_boundary_aware, convexity, convex_narrowphase,
              tri_bvh, obstacle_bvh
  geometry/   mesh/ (exact), hull/ (approximate), structure/ and operators/
  dynamics/   integration, inertia, rotation
  world/      objects, scenarios, obstacles
  io/         VTU writer
  backends/   serial (Engine) and amrex (DemAmrexEngine, particle container,
              GridHierarchy for the four grid modes, DtController)
apps/         one directory per app
  dem3d/      main.cpp, backend.h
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
input/dim3/   hopper.mbfcp scenario data
output/       generated artefacts, git-ignored
```

## Build

```sh
cmake -S . -B builds/build_main -DCMAKE_BUILD_TYPE=Release
cmake --build builds/build_main -j && (cd builds/build_main && ctest)   # all tests pass on the serial build
```

Binaries: `delta` (3D) and `delta2d` (2D), both take `--help`.

`delta` runs either 3D backend from the same binary (`--scenario diagonal` runs
the thesis 7.3 two-body setup; `--collision-model sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid` selects the narrowphase, default sphere):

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
| `penalty` | Algorithm 5 penalty Newton (SIMD block solver); **no fallback** | fastest raw kernel — but pairs where Newton fails (coplanar/degenerate) emit **no contact**; use `hybrid` when exactness matters |
| `penalty-boundary-aware` | interior penalty only when certified; otherwise exact 6 vertex–face + 9 edge–edge + coplanar/parallel 2D solver | separate model, no brute-force rerun; CLI alias `penaltyboundaryaware` |
| `hybrid` | penalty first, per-triangle-pair brute-force fallback gated by a sound AABB precheck | bit-identical to brute force; skips bf for pairs provably beyond the contact margin |

Math and comparison of the two penalty variants: `docs/penalty-boundary-aware.pdf`
(generated by `tools/report/make_penalty_boundary_pdf.py`, dated 2026-12-20).

## Benchmarks

Run the complete benchmark suite (build, all ctest tests, and every solver
benchmark) on a dedicated machine with one command:

```sh
tools/bench/run_all.sh
```

It builds AVX2 (when supported), runs every configured ctest
test, then runs `solver_bench`, `all_solvers_bench` (bruteforce, penalty scalar/block,
penalty-boundary-aware, wrappers, convex GJK/EPA, CSV output) and
`parallel_bench` (engine models and thread scaling). Results are written under
`tools/bench/results/<UTC timestamp>/`. See `tools/bench/README.md` for the
descriptions of every test and benchmark table, environment overrides, and
output file columns.

### December 2026 campaign — how to read the numbers

Latest full run: `tools/bench/results/20261222-083127` (all 18 ctest tests
pass on the AVX2 build). This section builds the picture in three steps, from
one solver call to the whole simulation. Full analysis with tables:
`docs/SOLVER-FINDINGS.md`.

**Step 0 — the solvers in plain English.** For every pair of *triangles* (or
bodies) that might touch, the narrowphase computes where they touch and how
deep:

- **`bruteforce`** — the exact answer, evaluated directly (6 point-to-triangle
  + 9 edge-edge checks per pair). Slow-ish but always right. The reference
  everything else is measured against.
- **`penalty`** — instead of case analysis, solves a small optimization
  problem (Newton iterations on a 4x4 system) for the closest points. The
  inner loop is pure arithmetic, so it can process 4 (AVX2) pairs at once —
  that vectorized kernel is called *penalty-block*. It has **no fallback**:
  pairs where Newton fails (coplanar, degenerate — see step 1) emit no
  contact. Raw speed, no exactness guarantee; the exact contract is
  `hybrid`'s.
- **`hybrid`** — the same penalty-first-then-fallback contract, guaranteed
  bit-identical to bruteforce by a test.
- **`penalty-boundary-aware`** — a mathematically certified penalty variant
  (see `docs/penalty-boundary-aware.pdf`). As accurate as bruteforce, much
  slower — our accuracy oracle.
- **`sphere` / `convex`** — the fast paths for spheres and convex bodies
  (analytic overlap / GJK+EPA). The convex path measured 1.22 µs per cube
  pair, 199/200 within 4 mm (`convex.png`):

![Convex GJK/EPA](docs/benchmarks/convex.png)

**Step 1 — one solver call, one thread: scalar vs SIMD, per geometry.**
Three workloads pin down three regimes (`pair_solvers.png`,
`scalar_vs_simd.png`; bars marked "fb" show the fraction of pairs whose
Newton solve failed — under the no-fallback contract those pairs emit no
contact):

- **Converging** (parallel overlap, gap 0.5–3.5 mm): Newton converges in
  2–3 iterations on *every* pair, 0 % fallback. Penalty-block wins outright:
  84 vs 167 ns/pair. This is the regime where SIMD is a pure win.
- **Failing fast** (coplanar walls: two grids in the *same* plane, shifted
  1.5 mm): Newton cannot converge; penalty-block detects coplanarity with a
  cheap pre-check and exits (20 ns). With the no-fallback contract, plain penalty emits
  no contact there. 100 % fb.
- **Failing slow** (random oriented pairs): Newton also fails on ~100 % of
  pairs, but only *after* burning its iterations. Penalty-block still costs
  less than bruteforce (131 vs 364 ns) — but it produces **zero solved
  pairs**; plain penalty emits no contact for them. SIMD "wins" here by
  failing cheaper, not by solving.

`hybrid` (the production contract: penalty first, exact bruteforce per
failed pair, bit-identical to bruteforce) measured per pair costs
penalty + bruteforce on the failing regimes (266/868 ns vs bruteforce's
145/364) — the wrapper gates the fallback with a sound AABB precheck, skipping bf
when the triangles are provably beyond the contact margin — hybrid is now
the fastest exact model everywhere (step 2/3).

![Pair solver latency](docs/benchmarks/pair_solvers.png)

The per-geometry comparison makes the trade-off explicit — same solvers,
three geometries side by side, plus the 1-vs-max-thread kernel picture on
the right (light = 1 thread, solid = max threads). `hybrid-pair` shows
the production contract without SIMD amortization:

![Scalar vs SIMD per geometry](docs/benchmarks/scalar_vs_simd.png)

**Step 2 — a full narrowphase call on two whole meshes.** Now we include
contact-point construction, normal hardening and filtering
(`wrapper_calls.png`, measured at 16 threads on this node — the wrappers
parallelize internally). Plain `penalty` is still the fastest call (41 ms)
but returns **0 contacts** on the coplanar walls (no fallback). With the new
**AABB-gated fallback**, `hybrid` is the fastest *exact* call everywhere:
**66 ms vs bruteforce's 320 ms** on the coplanar walls (identical 205 194
contacts), **19 vs 61 ms** on the soup (0 contacts, exact), and 147 vs
329 ms kernel-level on converging stacks (164 025 contacts). The gate skips
`bfSolver` only when the triangle AABBs are farther apart than the contact
margin — a sound lower bound, so results stay bit-identical.
`penalty-boundary-aware` remains the accuracy oracle at ~13.8× (4.4 s).

![Wrapper calls](docs/benchmarks/wrapper_calls.png)

**Step 3 — many threads.** What threading adds on top, per geometry:

- The **kernel call** ladder: with the AABB gate, `hybrid` beats bruteforce
  on every geometry at 16 threads — **61 vs 319 ms** on coplanar walls
  (identical contacts), **19 vs 61 ms** on the soup, **147 vs 329 ms** on
  near-parallel stacks — while keeping the bit-identical fallback contract.
  Plain `penalty` stays the raw-fastest (41 ms walls, 0 contacts). The exact
  models scale 7.6–9.9×. (`kernel_speedup.png`)
- The **36-box pile** (mixed geometry) scales 3.4–7.3×; the driver eats
  part of the win. (`thread_scaling.png`)
- The **hopper** (15 651 bodies: 15 625 spheres + 26 obstacles) caps at
  ~1.9×: the serial driver/broadphase dominates — the broadphase is the
  next target. (`hopper.png`)

![Kernel parallel speedup](docs/benchmarks/kernel_speedup.png)
![36-box pile scaling](docs/benchmarks/thread_scaling.png)
![Hopper scaling](docs/benchmarks/hopper.png)

**Which model to use and when.**

| workload | use | why |
|---|---|---|
| spheres / convex bodies | `sphere` / `convex` (fast paths) | analytic overlap / GJK+EPA |
| general meshes, want exact contacts | `hybrid` | bit-identical to bruteforce; penalty toll only where Newton fails |
| raw speed, missed degenerate contacts acceptable | `penalty` | fastest call on every geometry, no fallback |
| degenerate-heavy geometry | `bruteforce`, or `hybrid` for exactness | fastest accurate kernel; plain penalty returns 0 contacts there |
| verifying another model's accuracy | `penalty-boundary-aware` | matches bruteforce exactly, ~12.6× wrapper cost |

Bottom line: `hybrid` with AVX2 is the production triangle model
(bruteforce-accurate). Plain `penalty` is the raw-speed option — fastest
everywhere, but it drops every pair Newton cannot solve.
`penalty-boundary-aware` is an oracle only.
