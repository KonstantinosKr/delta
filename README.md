# Delta

## Major updates

- 2026-12-21: Benchmark campaign (SSE2/AVX2, 16 CPUs) — penalty-block SIMD
  verdicts, hybrid Newton cap reduced to 4, hybrid-variant duplication
  identified. See `docs/SOLVER-FINDINGS.md` and
  `tools/bench/results/20261221-162707/`.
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

### December 2026 campaign — how to read the numbers

Latest full run: `tools/bench/results/20261221-162707` (all 18 ctest tests
pass on both builds). This section builds the picture in three steps, from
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
  inner loop is pure arithmetic, so it can process 2 (SSE2) or 4 (AVX2)
  pairs at once — that vectorized kernel is called *penalty-block*. When
  Newton fails (degenerate, coplanar geometry) the wrapper falls back to
  bruteforce, so results stay exact.
- **`hybrid`** — the same penalty-first-then-fallback contract, guaranteed
  bit-identical to bruteforce by a test.
- **`penalty-boundary-aware`** — a mathematically certified penalty variant
  (see `docs/penalty-boundary-aware.pdf`). As accurate as bruteforce, much
  slower — our accuracy oracle.
- **`sphere` / `convex`** — the fast paths for spheres and convex bodies
  (analytic overlap / GJK+EPA).

**Step 1 — one solver call, one thread: scalar vs SIMD.** The workloads are
two same-plane triangle grids shifted 1.5 mm (worst case: everything is
coplanar), random oriented pairs (the general case), and near-parallel pairs
with a 0.5–3.5 mm gap (the easy case). Reading `pair_solvers.png`:

![Pair solver latency](docs/benchmarks/pair_solvers.png)

- On *easy* pairs penalty converges in 2–3 Newton iterations and its SIMD
  block kernel wins outright (84 vs 161 ns/pair).
- On *coplanar* pairs Newton can't converge; penalty-block detects that with
  a cheap pre-check and exits (21 ns), and the wrapper then pays bruteforce.
- `bruteforce` gains nothing from SIMD — its case analysis doesn't
  vectorize — so scalar vs SIMD is only meaningful for penalty/hybrid.
- AVX2 (4 lanes vs 2) roughly halves penalty-block's cost.

**Step 2 — a full narrowphase call on two whole meshes.** Now we include
contact-point construction, normal hardening and filtering
(`wrapper_calls.png`). All bruteforce-accurate models land within ~340–400 ms
per call; `penalty-boundary-aware` is ~12× (4.4 s) — use it to check others,
not in production.

![Wrapper calls](docs/benchmarks/wrapper_calls.png)

**Step 3 — many threads.** The final question: what happens at 16 threads?
Three regimes, one per plot:

- The **kernel call** on 16.4 M pairs scales 8–9× — there is enough work per
  fork/join. (`kernel_speedup.png`)
- The **36-box pile** — the same models inside the engine — scales 5–7×; the
  driver eats part of the win. SSE2/AVX2 is only split for penalty and
  hybrid (the models with the SIMD path); models without one are averaged
  across builds. (`thread_scaling.png`)
- The **hopper** (15 651 spheres) caps at ~1.8×: the serial
  driver/broadphase dominates, so parallelizing solvers further won't help —
  the broadphase is the next target. Sphere has no SIMD path, so its plot
  averages both builds. (`hopper.png`)

![Kernel parallel speedup](docs/benchmarks/kernel_speedup.png)
![36-box pile scaling](docs/benchmarks/thread_scaling.png)
![Hopper scaling](docs/benchmarks/hopper.png)

**Which solver should I use?**

| situation | model |
|---|---|
| spheres / convex bodies | `sphere` / `convex` (fast paths) |
| general meshes, want exactness with SIMD speed where possible | `hybrid` |
| degenerate-heavy geometry (coplanar walls) | `bruteforce` |
| verifying another model's accuracy | `penalty-boundary-aware` |

Workload setup diagrams (what each benchmark actually builds) are in
`report.pdf` of every results directory and in `plots/setup_*.png`;
regenerate with `python3 tools/bench/make_report.py [results-dir]`.
