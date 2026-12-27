# Delta

## Quick start — UI workbench

The browser UI is the primary workflow surface: drag-and-drop or template-driven
3D scenarios, run monitoring, Three.js VTU/PVD viewer, contact explainer,
calibration/validation cockpit and shareable reports (Vue 3 + Bootstrap 5
frontend, Python standard-library server, zero Python dependencies).

```sh
cmake -S . -B builds/build_main -DCMAKE_BUILD_TYPE=Release
cmake --build builds/build_main -j
tools/demo.sh          # opens http://127.0.0.1:8765/ (or PYTHONPATH=ui python3 -m delta_ui)
```

See [docs/UI-GUIDE.md](docs/UI-GUIDE.md) for the workflow, scenario JSON schema,
API, backend capability matrix and troubleshooting.

## Major updates

Updates are summarised per week (newest first).

- **2026-12-28:** UI workbench — Vue 3 + Bootstrap 5 + Vite + Three.js local
  web workbench (`python3 -m delta_ui`): JSON scenarios (`--input`), `delta`
  run-control/frame/summary/contact-log CLI flags, VTU/PVD viewer with contact
  explainer and normal/feature overlay, calibration wizard, validation runner
  and HTML reports; examples for sphere pile, hopper template, calibration and
  validation cases; Python server unit tests (`PYTHONPATH=ui python3 -m
  unittest discover -s ui/tests`), standalone validation runner and
  container/packaging scaffolding. See `docs/UI-GUIDE.md` and
  `docs/UI-CONTRACT.md`.
- **2026-12-27:** AMReX MPI multi-rank Adaptive/Reluctant — global body snapshot,
  ghost-filled partner views for cross-rank hierarchy pairs, unique global
  `contactPairs`/`contactPairCount`, and rank-consistent `dynamicDt` controller.
  Added `dem_phase1_amrex_np4` and cross-rank parity/determinism assertions at
  np1/np2/np4 (`--backend amrex --mode adaptive|reluctant` now runs correctly
  under MPI); combined tree passes 47/47 ctest with AMReX MPI. See
  `docs/ARCHITECTURE.md` and `tests/dem_phase1_amrex_test.cpp`.
- **2026-12-27:** Offloaded sphere-only GPU DEM backend — `DELTA_ENABLE_GPU=ON`
  with validated `DELTA_GPU_BACKEND=OPENMP` compiles OpenMP target regions for
  `nvptx-none` (`-fopenmp -foffload=nvptx-none`), covers GPU-resident particle
  state, device sphere broadphase/narrowphase, normal spring-dashpot + Coulomb
  friction force/torque accumulation, persistent contact history and
  integration/position-orientation update, and wires `delta --backend gpu`
  (sphere only). Added `gpu_offload` and `gpu_cli_*` ctest coverage (OFF switch
  unchanged; ON serial-equivalence within 1e-9, deterministic repeated runs,
  multi-step stability). No physical GPU exists in this container, so runtime
  validation uses the OpenMP host fallback (`OMP_TARGET_OFFLOAD=disabled`);
  hardware execution/timing remains open. See `docs/ARCHITECTURE.md` §6/§10/§11
  and `src/dim3/backends/gpu/`.
- **2026-12-27:** Contact methodology Phase 4 — verified full triangulated
  inertia-tensor wiring through every body creation path (including the
  `Object::setMesh(x,y,z)` vector overload, `BodySpec::mesh(STL)` and mBFCp
  convex/sphere loaders) and added an engine-level seam double-contact guard
  suppressing contacts between mesh/convex pieces that share a body ID.
  Built-in convex decomposition for concave STL remains blocked (no reliable
  decomposition dependency and no rigid multi-piece assemblage); the exact
  blocker and future hook/validation contract are documented in
  `docs/ARCHITECTURE.md` §5 and `TODO/TODO.md`. See `tests/contact_law_baseline_test.cpp`
  and `tests/convex_engine_test.cpp`.
- **2026-12-26:** Contact methodology Phase 3 — contact-law calibration:
  `ContactParams` now maps physical inputs (Young's modulus × characteristic
  size → normal stiffness, restitution ↔ damping ratio, separate
  `staticFriction`/`dynamicFriction`, `rollingFriction` for spheres) onto the
  unchanged linear spring-dashpot law, with legacy defaults preserved when the
  sentinel fields are unset. The serial Engine and chapter-7 `DtController`
  enforce the explicit stability cap `dt <= fraction·sqrt(m_eff/k_n)` through
  shared `core::contactStabilityStep()`, and mBFCp scenario blocks accept
  optional `STATIC_FRICTION`, `DYNAMIC_FRICTION`, `ROLLING_FRICTION` and
  `RESTITUTION` keys. Added `calibration_restitution_drop`,
  `calibration_inclined_plane`, `calibration_angle_of_repose` (deterministic
  rolling-friction surrogate) and `calibration_dt_stability` ctests (32/32
  passing). See `src/core/ContactParams.h`.
- **2026-12-25:** Contact methodology Phase 2 — persistent per-body-pair
  contact cache in the serial Engine (canonical `i<j` + feature key, tangential
  displacement in the contact tangent frame and normal-force history),
  persistent tangential spring with Coulomb stick/slip replacing velocity-only
  Coulomb damping by default, selectable legacy law (`ContactLaw::LegacyVelocityDamping`),
  `ContactParams::tangentialStiffness`, and `persistent_*` ctest cases; also
  inward-wound convex support-face orientation and sphere-on-mesh BA P/Q anchor
  regressions (28/28 passing). The AMReX path remains on the legacy
  instantaneous friction law; see `docs/ARCHITECTURE.md`. See
  `src/dim3/contact/contact_cache.h`.
- **2026-12-25:** Contact methodology Phases 0–1 — contact-law baseline and
  full triangulated inertia wiring, shared post-narrowphase multi-point
  contact manifolds (Sutherland-Hodgman face-face clipping up to 4 points,
  local anchors/feature identity/manifold grouping, stable reference-face
  selection, per-point stiffness/damping normalisation) and new `contact_law_baseline`
  plus `manifold_*` ctest cases (22/22 passing). See `src/dim3/contact/detection/manifold.h`.
- **2026-12-23:** Contact methodology Phase 5 — consolidated validation suite:
  analytical restitution (`calibration_restitution_drop`), calibrated
  friction/inclined plane (`calibration_inclined_plane`), cube-stack settling
  (`manifold_cube_stack`), manifold continuity (`manifold_normal_continuity`),
  1-vs-N thread determinism (`persistent_parallel_determinism`, `parallel`) and
  the new mixed-scene `integrated_scene` smoke test; `docs/ARCHITECTURE.md` and
  `TODO/TODO.md` describe the final contact methodology (the current AMReX MPI
  combined tree passes 47/47 ctest, including np1/np2/np4). See
  `tests/integrated_scene_test.cpp` and `docs/ARCHITECTURE.md` §5/§7/§11.
- **Week of 2026-12-21:** Benchmark and hopper performance campaign — AVX2/SSE2
  penalty-block verdicts (`docs/SOLVER-FINDINGS.md`), gate hoist + `hybrid2d`
  SIMD 2D fallback, dense-stack workload, serial broadphase half-halo/reach fix
  and lightweight partner snapshots. Added adaptive-grid mode for serial
  (`--mode`), solver-independent `ObstacleBvh` filtering, adaptive
  `GridCandidateCache` shortlist, hybrid whole-body AABB precheck/scratch
  reuse, skipped analytic-sphere rotation/vertex updates, and flattened
  per-particle collision buffers (cut sphere hopper narrowphase ~4×).
  Added granulate scenario tooling/videos (`tools/scenarios/`) and the hopper
  benchmark videos `hopper_sph10000.mp4` / `hopper_gran1000.mp4` with narrowed
  exits, outer safety shells, unique IDs, 1.20× zoom and 500-frame runs;
  documentation/version history consolidated (README index, `docs/VERSIONS.md`).
  Latest 12-thread hopper results: sphere **178.6 s → 89.1 s** with flattening;
  granulate **74.3 s → 67.4 s**.
- **Week of 2026-12-14:** Collision-model selection and narrowphase/broadphase
  integration (`--collision-model` sphere/convex/bruteforce/penalty/
  penalty-boundary-aware/hybrid, Verlet/flat-grid broadphase, triangle/obstacle
  BVH pruning, convex GJK/EPA), new vectorized penalty-block, boundary-aware
  oracle, coplanar fast path and hybrid fallback; contact/physics/IO hardening
  and expanded CTest suites. See `docs/ARCHITECTURE.md`,
  `docs/SOLVER-FINDINGS.md` and `docs/HISTORY.md`.
- **Week of 2026-11-09:** AMReX backend integration (`--backend amrex`, four
  grid modes, chapter-7 `--dt-source grid` controller, vendored AMReX
  bootstrap), OpenMP threading + `omp simd` vectorization with 1-vs-N
  bit-identical parallel tests, and project restructure into `src/`, `apps/`,
  `tests/`, `tools/`, `docs/` with `delta2d`, VTK-free VTU and native STL/mbfcp
  readers. See `docs/HISTORY.md` and `docs/ARCHITECTURE.md`.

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
docs/ROADMAP.md current open work list (correctness, performance, thesis gaps)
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
cmake --build builds/build_main -j && (cd builds/build_main && ctest)   # 47/47 with AMReX MPI (GPU off by default)
```

The AMReX install is built by `tools/build_amrex.sh`; it enables AMReX MPI
automatically when `mpicxx` is on the PATH (override with `AMREX_MPI=ON|OFF`),
which is what makes the np1/np2/np4 multi-rank ctest entries run:

```sh
tools/build_amrex.sh                                   # AMReX 25.11, MPI=ON when mpicxx exists
mpirun -n 4 --allow-run-as-root builds/build_main/delta_dem_amrex_test  # direct multi-rank run
```

### GPU offload build (separate tree)

The GPU backend is a compile-time switch, default OFF; serial/AMReX behaviour is
unchanged when OFF:

```sh
cmake -S . -B builds/build_gpu -DCMAKE_BUILD_TYPE=Release \
      -DDELTA_ENABLE_GPU=ON -DDELTA_GPU_BACKEND=OPENMP
cmake --build builds/build_gpu -j
(cd builds/build_gpu && OMP_TARGET_OFFLOAD=disabled ctest --output-on-failure)
OMP_TARGET_OFFLOAD=disabled ./builds/build_gpu/delta --backend gpu --scenario diagonal
```

GNU builds add `-fopenmp -foffload=nvptx-none` to compile and link options
automatically — no manual `CMAKE_CXX_FLAGS` are needed. The OpenMP target
backend is portable: with a physical NVIDIA GPU present the target regions run
on the device; without one (this validation container) set
`OMP_TARGET_OFFLOAD=disabled` to run them through the OpenMP host fallback. The
backend is sphere-only (`--backend gpu` rejects mesh/non-sphere scenes). See
`docs/ARCHITECTURE.md` §6 for the kernel/contract details and remaining GPU
hardware work.

Binaries: `delta` (3D) and `delta2d` (2D), both take `--help`.

`delta` runs either 3D backend from the same binary (`--scenario diagonal` runs
the thesis 7.3 two-body setup; `--collision-model sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid` selects the narrowphase, default sphere):

```sh
./builds/build_main/delta --backend serial              # default
./builds/build_main/delta --backend serial --collision-model convex
./builds/build_main/delta --backend serial --collision-model penalty-boundary-aware
./builds/build_main/delta --backend serial --mode adaptive --collision-model hybrid
./builds/build_main/delta --backend serial --mode reluctant --collision-model hybrid
./builds/build_main/delta --backend amrex               # parallel, uniform grid
./builds/build_main/delta --backend amrex --mode regular  # parallel, refined to smallest body
./builds/build_main/delta --backend amrex --mode adaptive   # levels by body size
./builds/build_main/delta --backend amrex --mode reluctant  # refine only approaching pairs
./builds/build_main/delta --backend amrex --mode reluctant --dt-source grid  # ch.7 step bound
```

`--mode` selects the broadphase grid for both backends (`--backend serial`
implements `regular`/`adaptive`/`reluctant` with `GridHierarchy` and keeps
`nogrid` as the uniform-cell grid; obstacles are paired outside the hierarchy):

| mode | grid |
|---|---|
| `nogrid` | original uniform tiling (`dx` from the largest body) |
| `regular` | thesis 6.3, `dx` from the smallest body, halo widened to cover the largest |
| `adaptive` | thesis 6.3/6.4.2, every body on its natural level, coarse bodies inherited downwards as virtual particles |
| `reluctant` | ch. 7, everything starts on the mono-cell and a cell is refined only when it holds >= 2 approaching bodies |

All four must produce the same contact set - that is what `tests/grid_modes_test.cpp`
(AMReX) and the serial grid-mode check in `tests/broadphase_test.cpp` assert.
`adaptive`/`reluctant` also work across MPI ranks: every rank gathers the
global body snapshot, builds the same `GridHierarchy` candidate pair list, and
evaluates only its own real endpoints against local and AMReX ghost-filled
partner views. `contactPairs`/`contactPairCount` gather the unique sorted
global pair set, and `dynamicDt` uses the same global bodies/pairs/`hMin` on
every rank. The `dem_phase1_amrex_np1/np2/np4` ctests check pair equality with
serial brute force, serial velocity parity, partition invariance and dynamicDt
rank consistency.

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
| `bruteforce` | 15 primitive evaluations per triangle pair; AABB precheck skips pairs provably beyond margin | exact oracle; no SIMD (case analysis does not vectorise) |
| `penalty` | Algorithm 5 penalty Newton (SIMD block solver); **no fallback** | raw kernel, fastest only on the dense-stack kernel — pairs where Newton fails (coplanar/degenerate) emit **no contact**; use `hybrid` when exactness matters |
| `penalty-boundary-aware` | interior penalty only when certified; otherwise exact 6 vertex–face + 9 edge–edge + coplanar/parallel 2D solver | separate model, no brute-force rerun; CLI alias `penaltyboundaryaware` |
| `hybrid` / `hybridbatches` | penalty first, per-triangle-pair brute-force fallback gated by a sound AABB precheck | bit-identical to brute force; gate hoisted before the block attempt so only margin-resident pairs are attempted; CLI alias `hybridbatches` maps to `hybrid` with a warning |
| `hybrid2d` | hybrid with the gate hoisted and coplanar/parallel failed pairs solved by a 4-lane SIMD 2D projection solver instead of scalar bf | fastest/tying exact model on walls/stacks kernels (23.9 walls, 20.5 stacks); non-coplanar pairs stay bit-identical to bf, 2D-solved pairs agree to FP tolerance (margin ties can flip, like `penalty-boundary-aware`) |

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

### Granulate scenario videos

`tools/scenarios/run_all.sh` runs five triangulated-granulate scenarios with
`--collision-model hybrid` on the adaptive grid and renders one mp4 per
scenario (`output/scenarios/<scenario>/adaptive/*.csv` →
`output/videos/<scenario>.mp4`). Every adaptive frame overlays the
grid refinement cells coloured by level; the hopper is lifted above the floor
and the runs are longer (20 000–24 000 steps):

| scenario | what it shows |
|---|---|
| `floor100` | 100 same-size granulates falling on a flat floor |
| `floor1` | one granulate falling on a flat floor |
| `diagonal2` | small + big granulate colliding and moving apart diagonally across the box |
| `hopper_sph10000` | hopper benchmark: 10 000 spheres through the compact-mouth hopper onto the floor |
| `hopper_gran1000` | hopper benchmark: 1 000 granulates through the compact-mouth hopper onto the floor |

The hopper benchmark runs are `hopper_sph10000` and `hopper_gran1000`; legacy
`hopper1`/`hopper100` runs were removed from the default run list. All CSV/video
outputs remain git-ignored under `output/`.

See `tools/scenarios/README.md` for the runner flags and renderer details.

### Hopper benchmark improvements — before/after

Speed benchmark of the two hopper setups (`hopper_sph10000`: 10 000 spheres,
3 600 steps, `dt=2e-4`; `hopper_gran1000`: 1 000 granulates, 6 000 steps,
`dt=1e-4`, `spring=2e3`), both adaptive grid, 12 threads, `--no-dump`. The
runner now prints per-section timings

```sh
OMP_NUM_THREADS=12 builds/build_main/granulate_scenarios \
  --scenario hopper_sph10000 --grid adaptive --out /tmp/bench --no-dump
OMP_NUM_THREADS=12 builds/build_main/granulate_scenarios \
  --scenario hopper_gran1000 --grid adaptive --out /tmp/bench --no-dump
# look for the "sections:" line; then regenerate charts:
python3 tools/scenarios/plot_hopper_sections.py
python3 tools/scenarios/plot_improvements.py
```

Earlier no-contact-geometry benchmark: `hopper_sph10000` **219.4 s → 34.8 s
(6.3×)**; `hopper_gran1000` **85.9 s → 60.1 s (1.4×)**. The rendered contact
videos use narrower exits, an outer safety shell, ±0.30 floor boundary and
1.20× zoom, so they spend much more time in the narrowphase (sphere 209 s,
granulate 105 s before flattening; unique particle IDs starting 10 000 avoid
obstacle IDs 0/1/2).

**Latest improvement — flattened collision storage (same contact-heavy scene,
12 threads, `--no-dump`):**

- collision lists are now `vector<vector<Collisions>>` indexed by local
  particle instead of `std::map<int, ...>`; alternating buffers are reused and
  inner vectors cleared in place;
- candidate and resolved-candidate vectors are reused across steps.

| run | before flatten | after flatten | change |
|---|---:|---:|---:|
| `hopper_sph10000` | 178.6 s | **89.1 s** | **2.0× faster** |
| `hopper_gran1000` | 74.3 s | **67.4 s** | **1.10× faster** |

Sphere narrowphase dropped from 135.3 s to 34.6 s; granulate narrowphase
64.5 s → 55.9 s. `ctest` passes 16/16 including parallel determinism.

![Before/after hopper wall time](docs/benchmarks/improvement_speedup.png)

Section breakdown after the improvements (also see the full bar charts):

![Hopper section times — 10k spheres](docs/benchmarks/hopper_sections_hopper_sph10000.png)
![Hopper section times — 1k granulates](docs/benchmarks/hopper_sections_hopper_gran1000.png)

#### 1. Adaptive grid shortlist cache (biggest win)

![Broadphase cache visual](docs/benchmarks/improvement_broadphase_cache.png)

**Simple terms.** The adaptive grid used to rebuild a fresh map of cells and
neighbours for every body on every step — even while all grains were simply
falling together. Now it keeps a *shortlist* of neighbour pairs with a small
safety margin (`skin`). While the grains move together (relative motion stays
within `skin/2`), the shortlist is reused and only filtered against the current
contact reach. The grid is rebuilt only when the shortlist expires. Also fixed
the grid reach to half-halo (the old value was 2× too wide).

```sh
# profiled command; compare broadphase_s in the "sections:" output
OMP_NUM_THREADS=12 builds/build_main/granulate_scenarios \
  --scenario hopper_sph10000 --grid adaptive --out /tmp/bench --no-dump
```

Broadphase: 190.0 s → 15.0 s (spheres), 25.9 s → 2.2 s (granulates).

#### 2. Mesh narrowphase: whole-body precheck, scratch reuse, obstacle BVH

![Hybrid/obstacle narrowphase visual](docs/benchmarks/improvement_hybrid_scratch.png)

**Simple terms.** Before comparing hundreds of small triangles, the engine now
checks the whole-grain bounding boxes first and skips obviously distant pairs.
It reuses per-thread work arrays instead of allocating fresh `vector`s for every
body pair. Obstacle meshes (floor + hopper) are in one flat triangle list and one
`TriBvh` (`ObstacleBvh`); a grain’s AABB query returns only nearby obstacle
triangles for any solver — including `hybrid`. Contact order stays
bit-identical.

Granulate narrowphase: 53.5 s → 51.9 s; obstacle filtering now runs for hybrid
too.

#### 3. Skip pointless analytic-sphere updates

![Sphere update visual](docs/benchmarks/improvement_sphere_update.png)

**Simple terms.** A sphere is not a mesh — it has no triangles/vertices. The
integrator no longer rotates an identity matrix or runs an empty vertex loop for
10 000 spheres each step; mesh granulates still update orientation/vertices as
before.

Sphere position/rotation section: 12.0 s → 2.5 s (4.7×); total sphere run
219.4 s → 34.8 s.

#### 4. One `ObstacleBvh` independent of the solver

![Obstacle BVH visual](docs/benchmarks/improvement_obstacle_bvh.png)

**Simple terms.** `ObstacleBvh` is a library index for all wall/floor triangles:
it is now built whenever obstacle meshes exist, not only for `Sphere`/`Convex`.
Its single `TriBvh` tree stores triangles from all obstacle meshes; a query by a
grain’s expanded AABB returns the obstacle triangle ids near that grain, and the
mesh-id map says which obstacle they came from.

```sh
# already active by default for adaptive hybrid hopper runs
OMP_NUM_THREADS=12 builds/build_main/granulate_scenarios \
  --scenario hopper_gran1000 --grid adaptive --out /tmp/bench --no-dump
```

### December 2026 campaign — how to read the numbers

Latest full run: `tools/bench/results/20261222-120623` (all 18 ctest tests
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
  contact. No exactness guarantee, and slower than `hybrid2d` on the walls
  (39.7 vs 28.6 ms); the exact contract is `hybrid`'s.
- **`hybrid`** — the same penalty-first-then-fallback contract, guaranteed
  bit-identical to bruteforce by a test.
- **`penalty-boundary-aware`** — a mathematically certified penalty variant
  (see `docs/penalty-boundary-aware.pdf`). Agrees with bruteforce to ~1e-15,
  much slower — our accuracy oracle; contact membership at the exact margin
  can flip by floating-point rounding (see `docs/SOLVER-FINDINGS.md` §2).
- **`sphere` / `convex`** — the fast paths for spheres and convex bodies
  (analytic overlap / GJK+EPA). The convex path measured 1.24 µs per cube
  pair, 199/200 within 4 mm (`convex.png`):

![Convex GJK/EPA](docs/benchmarks/convex.png)

**Step 1 — one solver call, one thread: scalar vs SIMD, per geometry.**
Four workloads pin down four regimes (`pair_solvers.png`,
`scalar_vs_simd.png`; bars marked "fb" show the fraction of pairs whose
Newton solve failed — under the no-fallback contract those pairs emit no
contact):

- **Converging** (parallel overlap, gap 0.5–3.5 mm): Newton converges in
  2–3 iterations on *every* pair, 0 % fallback. Penalty-block wins outright:
  86 vs 189 ns/pair. This is the regime where SIMD is a pure win.
- **Failing fast** (coplanar walls: two grids in the *same* plane, shifted
  1.5 mm): Newton cannot converge; penalty-block detects coplanarity with a
  cheap pre-check and exits (21 ns). With the no-fallback contract, plain penalty emits
  no contact there. 100 % fb.
- **Converging all-near** (dense parallel stack: 2 mm right triangles confined
  to parallel planes 2 mm apart, rotated in-plane in a 0.5 mm box): every
  pair is within the 4 mm margin and near-parallel separated, so Newton
  converges on 100 % of pairs. Penalty-block is 2.7× faster than bruteforce
  (77 vs 205 ns/pair); hybrid-pair follows the block (79 ns) — the setup
  where hybrid beats bf without a gate advantage. Bruteforce does not
  vectorise: its branchy 15-feature evaluation runs 0.86–0.93× *slower*
  under SIMD.
- **Failing slow** (random oriented pairs): Newton also fails on ~100 % of
  pairs, but only *after* burning its iterations. Penalty-block still costs
  less than bruteforce (132 vs 371 ns) — but it produces **zero solved
  pairs**; plain penalty emits no contact for them. SIMD "wins" here by
  failing cheaper, not by solving.

`hybrid` (the production contract: penalty-block first, exact bruteforce per
failed pair that passes the AABB gate, bit-identical to bruteforce) is
measured at pair level in the `hybrid-pair` row. With the gate now also in
`bf()`'s wrapper, the call-level winner is geometry-dependent — see step 2
and the near-pair break-even analysis below. The pair-level plot now carries
both `hybrid-pair` and `hybrid2d-pair`; on walls only those pair-level rows
pay the gate (the bruteforce row is ungated), so their 28/30 ns there
reflects the AABB gate skipping the fallback, not cheaper solver arithmetic.
`hybrid2d-pair` differs from `hybrid-pair` by using the SIMD 2D solver for
coplanar/parallel failures (6191 contacts on the walls subset vs 6196).

![Pair solver latency](docs/benchmarks/pair_solvers.png)

The per-geometry comparison makes the trade-off explicit — same solvers,
four workloads side by side, plus the 1-vs-max-thread kernel picture on
the right (light = 1 thread, solid = max threads). `hybrid-pair` shows
the production contract without SIMD amortization:

![Scalar vs SIMD per geometry](docs/benchmarks/scalar_vs_simd.png)

**Step 2 — a full narrowphase call on two whole meshes.** Now we include
contact-point construction, normal hardening and filtering
(`wrapper_calls.png`, measured at 16 threads on this node — the wrappers
parallelize internally). With hybrid's gate hoisted before the block and
hybrid2d's 2D fallback in place, the penalty family now wins too:

| wrapper call, coplanar walls, 16T | ms | contacts |
|---|---|---|
| **hybrid2d** (2D fallback) | **28.6** | 205 267 |
| bruteforce (AABB-gated) | 29.4 | 205 194 |
| hybrid (hoisted gate) | 30.8 | 205 194 |
| penalty (no fallback) | 39.7 | 0 |
| penalty-boundary-aware | 4538 | 205 045 |

The 149-contact gap between penalty-boundary-aware (205 045) and bruteforce
(205 194) is not a geometry disagreement: the walls are a 2 mm grid and the
margin is 4 mm, so many pair distances land exactly on the threshold; the
parallel-face solver's 2D projection/lift perturbs their `d²` by floating-point
rounding and flips the `<= margin` test (full walls: 283 flips, 216 lost,
67 gained).

Bruteforce's gate skips far pairs *before* any work; hybrid's hoisted gate
does the same and then runs the SIMD block only on the ~1.4 % of pairs that
survive it — so hybrid no longer pays the block over all 16.4 M pairs, and
it stays bit-identical to bf. Kernel level: hybrid2d 23.9 / hybrid 24.5 vs
bf 25.4 ms walls; hybrid 1.79 vs bf 2.12 ms soup; bf 19.87 vs hybrid2d
20.48 ms stacks (3 % reversal, inside run-to-run noise); hybrid 37.4 vs bf
44.4 ms dense stack (all `20261222-120623`).

**Near-pair break-even (analysis, once both gates sit before the solver):**
after gating, only pairs within margin remain, and the per-pair costs are
regime-dependent: converging pairs — bf 189 ns vs penalty-block 86 ns
(hybrid wins outright); coplanar-type failures — bf 163 ns vs hybrid's
21 ns attempt + 163 ns fallback = 184 ns (bf wins by ~13 %); slow-failing
pairs — hybrid's ~132 ns attempt + fallback ≈ 310 ns can never beat bf.
So on a mixed near set with coplanar-type failures, hybrid wins iff the
converging fraction is roughly `c > (184−163)/(184−86) ≈ 0.21`; on
random-heavy near sets (all slow-fail) gated bf wins — the walls result
(hybrid 24.5 vs bf 25.4 ms) sits inside that noise band, which is why the
hoist alone gives parity there and the SIMD 2D fallback is what tips the
sparse geometries (soup/stacks) to hybrid2d.

![Wrapper calls](docs/benchmarks/wrapper_calls.png)

**Step 3 — many threads.** What threading adds on top, per geometry:

- The **kernel call** ladder (AABB-gated wrappers): the penalty family now
  matches or beats gated bruteforce at 16 threads — hybrid2d **23.9** /
  hybrid **24.5** vs bf 25.4 ms on coplanar walls (hybrid contacts
  bit-identical), hybrid **1.79** vs bf 2.12 ms on the soup, hybrid2d
  **20.5** vs bf 19.9 ms on near-parallel stacks (3 % the other way, within
  run-to-run noise), hybrid **37.4** vs bf 44.4 ms on the dense stack. On
  the stacks, plain penalty emits only 16 154 of 164 025 contacts: most
  pairs there are near-parallel (not exactly parallel) and Newton fails on
  them despite being within margin — "converging stacks" names the intent,
  not the Newton behaviour (the pair-bench variant of that geometry is the
  truly converging one). Speedups: bf 4.0–9.0×, hybrid 2.6×/4.4×/9.9×
  (dense/walls/soup), hybrid2d 2.6×/6.0×/9.5× (dense/walls/soup); the only
  serial parts are the B-mesh AABB precompute and the result-list copy —
  the gate sits inside the parallel loop. (`kernel_speedup.png`)
- The **36-box pile** (mixed geometry) scales 2.5–7.0×; the driver eats
  part of the win. (`thread_scaling.png`)
- The **hopper** (15 651 bodies: 15 625 spheres + 26 obstacles) caps at
  ~1.9×: the serial driver/broadphase dominates — the broadphase is the
  next target. (`hopper.png`)

![Kernel call time per geometry at max threads](docs/benchmarks/kernel_speedup.png)
![36-box pile scaling](docs/benchmarks/thread_scaling.png)
![Hopper scaling](docs/benchmarks/hopper.png)

**Dense parallel stack — the setup where hybrid beats bruteforce.**
Two meshes of 2 mm right triangles (200 A × 1000 B pair bench; 800 × 800 for
the threaded kernel call) confined to parallel planes 2 mm apart, rotated
in-plane and jittered in a 0.5 mm box. Normals parallel, planes separated,
and every pair inside the 4 mm margin → Newton converges on every pair
(measured 0 % fallback, 100 % contacts in `20261222-120623`). Measured
(`20261222-120623`):

| metric | bruteforce | hybrid | takeaway |
|---|---|---|---|
| pair ns/pair | 202 | 77 (hybrid-pair, block+AABB gate) | hybrid ~2.6× faster; penalty-block 75 ns shows the SIMD win |
| kernel call 16T | 44 ms | 37 ms | hybrid faster in absolute time, same 640 000 contacts |
| kernel call 1T | 179 ms | 96 ms | same ratio at one thread |
| thread speedup 1→16 | 4.03× | 2.56× | **ratio** favours bf because both wrappers share a serial contact-list assembly floor; hybrid has less parallel work, so its speedup ratio is lower — absolute throughput is still better at every thread count |
| SIMD | no vectorisation (0.86–0.93× with SIMD) | 4-lane AVX2 block | hybrid is the SIMD path |

So the dense stack delivers **hybrid faster than bf at 1 and 16 threads and
SIMD-better**; it does **not** deliver a better thread-speedup *ratio* —
that is a shared-wrapper serial-floor effect, not a solver effect. To make
the ratio favour hybrid too, reduce or parallelise the final result-list
assembly (the `perTriangle → result` copy) so the faster solver isn't taxed
by the same serial floor as the slower one.

![Dense parallel stack geometry](docs/benchmarks/setup_dense_stack.png)

**Which model to use and when.**

| workload | use | why |
|---|---|---|
| general meshes, exact contacts | `hybrid` | bit-exact to bf and fastest on soup/dense-stack kernels (1.79 vs 2.12 ms; 37.4 vs 44.4 ms) |
| coplanar/parallel-heavy | `hybrid2d` | fastest on the walls kernel (23.9 vs bf 25.4 ms) and walls wrapper (28.6 vs 29.4 ms); within noise on the stacks (20.5 vs bf 19.9 ms) |
| dense near-parallel converging meshes, missed degenerate contacts acceptable | `penalty` | no fallback; its only lead is the dense-stack kernel (34.4 vs hybrid 37.4 ms); 39.7 ms walls but 0 contacts |
| spheres / convex bodies | `sphere` / `convex` | analytic / GJK-EPA fast paths |
| verifying another model's accuracy | `penalty-boundary-aware` | agrees with bruteforce to ~1e-15 (exact-margin contact membership can flip by FP rounding); ~155× the gated bf wrapper cost |

Bottom line: `hybrid` (hoisted gate, bit-identical) is the fastest exact
triangle model on the soup and dense-stack kernels, and `hybrid2d` (SIMD
2D fallback) the fastest on the coplanar walls. On the near-parallel stacks
gated bruteforce leads by 3 %, inside run-to-run noise. Plain `penalty` has
no fallback and beats the hybrid models only on the dense-stack kernel; `penalty-boundary-aware` an oracle; gated `bruteforce` remains the
bit-exact baseline every model is checked against.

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

I would like to thank Durham University for the supercomputing resources and technical assistance. This work was made possible with the use of Durham University's local HPC facilities Hamilton and Intel Xeon Phi coprocessor cluster. I appreciate the support from Intel through Durham's Intel Parallel Computing Centre (IPCC) which gave me access to latest Intel software. I also made use of the facilities of N8 HPC provided and funded by the N8 consortium and EPSRC (Grant No. N8HPC_DUR_TW_PEANO). The Centre is coordinated at the time by the Universities of Leeds and Manchester. I'm also grateful for the access to ATHOS HPC resources provided by EDF R&D in France and Advanced Research Computing High End Resource (ARCHER) HPC services at the Edinburgh Parallel Computing Centre.

Experiment videos can be found here: https://www.youtube.com/channel/UCZNTVjbweeKB0eKhsqBmXZQ

Konstantinos Krestenitis (contact @ ikonstantinos [dot] com)
