# Historical notes (archived)

Archived work reports, plans and audit notes kept for provenance. They describe earlier branches/states of the tree; current behaviour is in [ARCHITECTURE.md](ARCHITECTURE.md), current numbers in [SOLVER-FINDINGS.md](SOLVER-FINDINGS.md), and open work in [ROADMAP.md](ROADMAP.md).

---

## AMReX backend and grid morphologies — work report (2026-11-12)

> Historical work report from 2026-11-12 (branch `amrex-integration`). Test
> counts and commit references below describe that point in time; current tree
> has 16 serial ctest targets (18 with AMReX), retained `GridHierarchy`, seed-once
> `DtController`, and no TBB/ISPC scaffolding. See `docs/ARCHITECTURE.md`.

Date: 2026-11-12  
Branch: `amrex-integration`

### What this covers

Making AMReX the default 3D backend of delta, porting the thesis grid
morphologies out of the `amrex_contact` experiment tree (now `tests/thesis/`) into the backend, and
shrinking that tree to the parts delta does not have.

### Commits

| commit | subject |
|---|---|
| `fc447e06` | build: AMReX backend on by default, `--backend`/`--mode`, grid mode `regular` |
| `7a7918e6` | backend: adaptive broadphase hierarchy (thesis 6.3/6.4.2), `--mode adaptive` |
| `c3ef011b` | backend: reluctant mode + chapter-7 dt controller |
| `bfaf28a1` | layout: `docs/`, `tools/` and a shrunken thesis reference tree |

#### `fc447e06` — AMReX reachable, default, and correct

- `find_package(AMReX CONFIG QUIET)` now drives `DELTA_USE_AMREX`, so a machine
  with the vendored install builds the parallel backend without an extra flag.
  `-DDELTA_USE_AMREX=OFF` still forces the serial build.
- `apps/dem3d`: `--backend serial|amrex` and `--mode` through a small `Backend`
  adapter (`apps/dem3d/backend.h`); `amrex::Initialize`/`Finalize` are owned by
  the app, which passes only the program name so delta's own flags never reach
  AMReX's ParmParse.
- `GridMode::Regular`: `dx` from the *smallest* body (thesis 6.3) instead of the
  largest, with the halo widened automatically (`nneighbor = ceil(reach/dx)`,
  which the soundness condition `nneighbor*dx >= reach` requires). `NoGrid`
  deliberately keeps the configured `nneighbor`, because the sizing test needs
  to build an unsound grid on purpose.
- **Bug fixed**: `DemAmrexEngine::syncTo` aborted on any scene with static
  obstacles (`particle N was not found on exactly one rank`). Obstacles are
  never in the AMReX container, so they carry no marker, but the loop checked
  every record. Its test scene has no obstacles, so this had never run.
- **Bug fixed**: `delta_dem_amrex_test` did not compile at all — with
  `AMReX_MPI=OFF`, `amrex::mpidatatypes::MPI_Comm` is an `int` and does not
  convert to OpenMPI's pointer type. The test is now gated on `AMReX_MPI`.
- Renames: `amrex_grids` → `amrex_contact`, `delta_lib` → `delta3d_core`,
  `delta_dem2d` → `delta2d_core`, `delta_dem2d_io` → `delta2d_io`; the dead
  `-DDim3` compile definition is gone (0 references in the tree).
- `tools/` and `viz/` moved under `apps/dem3d/`; `input/dim2/` removed.
- `tests/grid_modes_test.cpp`: mixed-size scene (0.01/0.02/0.04 radii), demands
  the identical contact pair set as `nogrid`.

#### `7a7918e6` — adaptive

`src/dim3/backends/amrex/GridHierarchy.{h,cpp}`: `naturalLevel` per body, a
level exists only where a body of that level or deeper sits, coarse bodies
inherited downwards as virtual particles, candidate pairs from the 3³ stencil
plus a reach test, deduplicated.

The completeness argument is in the header: a pair whose bodies live on
different levels is found on the finer of the two, because the coarser body is
present there; a pair on one level is found there. That is what makes it legal
to replace AMReX's neighbour list.

`DemAmrexEngine`: `GridMode::Adaptive` routes `forcePass` through
`forcePassByPairs`, and the apply pass (`applyForceCache`) is shared with the
neighbour-list path so both go through the same serial ordering. Per pair both
endpoints are evaluated from their own perspective — the serial engine stores
every contact twice with the B copy's normal negated, so one-sided accumulation
would halve the force.

**Historical limit (resolved 2026-12-27):** single rank only at the time. AMReX's neighbour list did the cross-rank
ghost exchange for the other modes; a hierarchy pair has no notion of a remote
body.

#### `c3ef011b` — reluctant + dt controller

- `buildReluctant`: everything starts on the mono-cell; a cell is refined only
  when it holds `>= minBodiesToRefine` bodies and one pair within
  `approachGap` cells is not separating. At rest the approach dot product is
  exactly 0, so rest counts as approaching — otherwise a static pile would never
  refine and reluctant would collapse to the mono-cell for every scenario here.
  This deviation is documented in the source.
- Pair collection now bins a body only on its own level and the finer ones it is
  inherited into. The previous version put every body on level 0, which was
  correct but made the search asymptotically equivalent to `nogrid`.
- `DtController` (Algorithms 11/12): critical-approach bound `0.5*gap/|v_n|`,
  growth by the constant factor, no-tunnelling `0.5*h_min/Vmax`, and it never
  relaxes the incoming step — that value carries the contact spring's
  explicit-stability limit. `--dt-source grid` wires it in; the engine owns the
  step from then on.
- `tests/dt_controller_test.cpp`: gap bound, interpenetration guard (an
  overlapping pair must *not* tighten, or dt collapses to zero and the run
  freezes), tunnel rule, growth cap, separation.

#### `bfaf28a1` — layout

- `amrex_contact/docs/*.md` → `docs/`; `build_amrex.sh` → `tools/`;
  `bench.py`, `verify.sh` → `tools/bench/`.
- `amrex_contact` (since moved to `tests/thesis/`) keeps only what delta does not have: `src/grid`,
  `src/physics`, `include/contact`, and the two suites that measured them.
  `geom`, `scenario`, `io` and `app` were duplicates and are deleted.
  `DELTA_BUILD_AMREX_CONTACT` now defaults to `OFF` because nothing links it.

### Verification (before `bfaf28a1`)

```
hopper, 15 651 bodies, 10 steps of dt = 1e-5
--mode nogrid     step 0 contacts=47600 max|v|=1.01835622   step 9 max|v|=10.29417399
--mode regular    identical
--mode adaptive   identical
--mode reluctant  identical

ctest: 12/12 pass  (viz_write, dem_phase0, dem2d, dem2d_viz, regression,
                    mesh_buffer, grid_modes, dt_controller, narrowphase,
                    physics, scenario, grid)
```

`--mode regular` is a no-op on the hopper and that is correct: all 15 625
spheres are radius 0.02, so `minReach == maxReach`. The mixed-size test scene is
what distinguishes the modes.

`--dt-source grid` on the hopper changes the trajectory slightly
(`max|v|` at step 9: 9.40 instead of 10.29) because the controller found
critical approaches and tightened the step. That is the intended behaviour.

### Not verified

- The shrunken `amrex_contact` (now `tests/thesis/`) was configured and built with
  `-DDELTA_BUILD_AMREX_CONTACT=ON` (10/10 tests) *before* `bfaf28a1`. The moves
  in that commit changed `build_amrex.sh`'s `ROOT` and nothing else CMake reads,
  so configuration is expected to be unaffected — but it was not re-run.
- `tools/bench/verify.sh` and `bench.py` are **stale**: they still drive the
  deleted `contact_dem` binaries. Both are marked `STALE` in a header comment.
  `verify.sh` will fail at its first `BIN` call.
- The former `docs/RESULTS.md` (removed; numbers now in `docs/SOLVER-FINDINGS.md`) reported numbers produced by the deleted experiment
  binaries. Nothing regenerates them.

### Known gaps

1. **`src/dim3/contact/detection` has no direct test coverage.** The 2 472 lines
   of narrowphase/scenario assertions were deleted with the code they tested;
   `grid_modes` exercises the kernel only indirectly through the sphere path.
   This is the largest gap and it predates this work.
2. **Two tri-tri implementations became one by deletion, not by decision.** The
   survivor is delta's (`bf`/`penalty`/`hybrid`/`gjk`), which is the less-tested
   one. Port the deleted assertions onto it.
3. **`adaptive`/`reluctant` were single-rank (resolved 2026-12-27: multi-rank global snapshot + ghost partner views).** Making them parallel meant asking
   AMReX for the multi-level pair list and keeping `GridHierarchy` only as the
   cell-set constructor (option "A" in the design discussion).
4. **Contact force direction is still unverified.** An earlier investigation
   found `src/dim3/contact/forces/forces.cpp` applying the normal spring along
   the normal rather than against it, so overlapping bodies accelerate towards
   each other — reproduced with two spheres, and visible at scale as the
   hopper's `max|v|` ramping 1 → 10 m/s from rest. Both backends call the same
   `forces.cpp`, so both agree on it. No test asserts a contact direction.
5. **Naming:** `DemAmrexEngine` / `DemParticleContainer` / `DemParallelConfig`
   carry a redundant `Dem` prefix inside a codebase called delta; the `Backend`
   contract lives in `apps/dem3d/backend.h` rather than `src/core/backend.h`.

### Interfaces added

```cpp
// src/dim3/backends/amrex/GridHierarchy.h
void build(const std::vector<GridBody>& bodies, lo, hi, iREAL maxReach);
const std::vector<std::pair<int,int>>& candidatePairs() const;
int naturalLevel(iREAL diameter) const;

// src/dim3/backends/amrex/DtController.h
ApproachState stateOf(const GridBody& a, const GridBody& b, iREAL& vn, iREAL& gap) const;
DtDecision update(const std::vector<GridBody>&, const std::vector<std::pair<int,int>>&, iREAL hMin);

// src/dim3/backends/amrex/DemAmrexEngine.h
enum class GridMode { NoGrid, Regular, Adaptive, Reluctant };   // DemParallelConfig::mode
bool dynamicDt; DtState dtState;                                 // DemParallelConfig
iREAL stepSize() const;
const DtDecision& lastDtDecision() const;
int levels() const; long cells() const; iREAL minReach() const;
```

---

## Parallel + SIMD contact kernels — plan and measurements (historical)

> Status: measurements below were taken on an 8-CPU macOS/AppleClang machine
> before the persistent Verlet broadphase cache and convex/BVH additions. They
> remain relevant for the **OpenMP driver/kernel** baseline; test count is now
> 15 (was 10), TBB and `.ispc` prototypes were removed, and convex support
> mapping / BVH modules were added. Re-benchmark on a dedicated machine before
> quoting current speedups.

Goal: every contact method has a multicore path and a SIMD path, gated at build
time, with the serial scalar loop unchanged as the reference.

### What the thesis says, and what the code has

| Thesis | In this repo before this work |
|---|---|
| Ch. 5.4/5.6/5.8 — vectorised narrowphase, loop-footprint optimisation, Algorithm 7 hybrid-on-batches | scalar C++; `THESIS-MAPPING.md` §3: "No explicit SIMD; compiler auto-vectorisation only" |
| Ch. 8.1 triangle-mesh parallelisation, 8.2 particle-to-particle, 8.3 grid producer–consumer, 8.4 grain size, Algorithms 13/15/16 | none; `THESIS-MAPPING.md` §3: out of scope |
| reference implementation (`tests/thesis/`) | scalar — checked, no `omp`/`simd`/`thread` outside comments |

What existed before this work was dead scaffolding (the TBB branches were later removed; the TBB help text too):

* `#ifdef OMPProcess` / `#ifdef OMPTriangle` pragmas in `detection/bf.cpp`,
  `detection/hybrid.cpp`, `detection/penalty.cpp`, `contact/contactpoint.cpp`,
  `geometry/operators/mesh.cpp`, `geometry/hull/hullcube.cpp`. Neither macro is
  defined anywhere, and the build had no `-fopenmp`, so all of it compiled out.
* `detection/bf.ispc`, `detection/penalty.ispc` — dead SIMD prototypes with no
  CMake rule, call site, compiler or parity tests; removed before this work
  (recoverable from git history if SIMD becomes a measured target).
* One bare `#pragma omp parallel for` in `Engine::updatePosition` (mesh vertices),
  inert for the same reason.

So: not in the code. This plan adds it.

### Two layers

**1. Driver (`backends/serial/Engine.cpp`)** — where the work actually is:
`binnedCandidates`, `evaluateCandidates` (the pair loop) and `deriveForces`
(the per-particle force accumulation). Parallelising the driver gives *every*
`CollisionModel` multicore behaviour with one change, because they all flow
through `evaluateCandidates`.

**2. Kernels (`detection/*.cpp`)** — per method, inside the existing signatures:

| model | function | parallel over | SIMD over |
|---|---|---|---|
| `Sphere` | `sphere()` | pairs (driver), triangles for the barrier variants | batched pairs (SoA) |
| `BruteForce` | `bf()` | triangles of A | triangle pairs of the inner loop |
| `Penalty` | `penalty()` | triangles of A | triangle pairs, penalty iterations |
| `HybridOnBatches` | `hybridWithPerBatchFallBack()` | batches | batch lanes |
| `HybridOnTrianglePairs` | `hybridWithPerTriangleFallBack()` | triangles | triangle pairs |

Rules for both layers:

* include `src/core/Parallel.h`, never `<omp.h>` directly;
* no `std::vector::push_back` inside a parallel region — per-thread buffers,
  appended in a deterministic order at the end;
* nested parallel regions are disabled by the driver
  (`omp_set_max_active_levels(1)`), so a kernel region inside a pair region
  runs with one thread and costs nothing;
* with `-DDELTA_ENABLE_OPENMP=OFF` the code must be the scalar loop exactly as
  today, and the suite must stay green.

### Build

`DELTA_ENABLE_OPENMP` (default ON). `find_package(OpenMP)` first; on AppleClang,
where CMake's module cannot see MacPorts/Homebrew, fall back to
`/opt/local/include/libomp` + `/opt/local/lib/libomp` (verified working, 8
threads). Without libomp the build prints a status line and stays scalar.

### Acceptance

1. `ctest` green with OpenMP off **and** on.
2. For each `CollisionModel`: same contact-pair set and same positions after N
   steps at 1 thread vs T threads (tolerance 1e-12 relative — accumulation order
   may differ, the physics must not).
3. A benchmark table: ms/step for each model, 1 thread / all threads, on the
   hopper scenario.

### Files

| workstream | owns |
|---|---|
| foundation (done) | `src/core/Parallel.h`, the `DELTA_ENABLE_OPENMP` block in `CMakeLists.txt` |
| kernels | `src/dim3/contact/detection/{sphere,bf,penalty,hybrid}.cpp` |
| driver | `src/dim3/backends/serial/Engine.{h,cpp}` |
| tests + bench | `tests/parallel_test.cpp`, `tools/bench/parallel_bench.cpp` |

### Result (measured)

`./builds/build_main/parallel_bench` on this machine (8 CPUs, macOS, AppleClang, Release).
All numbers are ms/step; speedup is against 1 thread.

**1. The real scenario — `hopper.mbfcp`, 15 651 bodies, `CollisionModel::Sphere`**
(measured with `hf_big`, 500 steps, 1 vs 8 threads: 262.9 → 136.8 ms/step,
1.92×, and the two runs' 15 625 positions are bit-identical.)

| threads | 1 | 2 | 4 | 8 |
|---|---|---|---|---|
| ms/step | 261.0 | 185.6 | 147.6 | 134.2 |
| speedup | 1.00× | 1.41× | 1.77× | **1.95×** |

Serial reference: the same driver linked against the pre-parallel library
(`git worktree`, HEAD) runs this scenario at 237.3 ms/step, so the parallel
build at 8 threads is **1.77× faster than the code it replaced**, and its own
1-thread figure carries ~10 % overhead from the deterministic merge (per-pair
result slots and the serial replay).

2× and not 8× because the parallel part is the pair loop and the force pass;
the binned broad phase's binning, the serial merge into the collision map and
`addCollision` are still one thread, and they are a large share of 15 651
bodies × ~47 600 contacts.

**2. 36-box pile + floor, every triangle model (driver-level parallelism)**

| model | 1 | 2 | 4 | 8 |
|---|---|---|---|---|
| `Sphere` | 0.35 | 0.31 (1.13×) | 0.32 (1.12×) | 0.33 (1.06×) |
| `BruteForce` | 18.98 | 10.49 (1.81×) | 5.76 (3.30×) | 3.80 (**4.99×**) |
| `Penalty` | 14.45 | 7.61 (1.90×) | 3.99 (3.62×) | 2.51 (**5.75×**) |
| `HybridOnBatches` | 14.65 | 7.64 (1.92×) | 4.12 (3.56×) | 2.61 (**5.61×**) |
| `HybridOnTrianglePairs` | 14.60 | 7.58 (1.93×) | 4.09 (3.68×) | 2.62 (**5.57×**) |

The meshes here are 12 triangles, below the kernels' fork/join grain (512), so
this is the driver's pair loop doing the work — which is the point of putting
parallelism there: every model benefits without touching its kernel.

**3. Kernel-level path — one `detection::*` call, two 4050-triangle walls**

| kernel | 1 thread | 8 threads | speedup |
|---|---|---|---|
| `bf` | 2272.8 ms | 599.3 ms | 3.79× |
| `penalty` | 3903.0 ms | 638.8 ms | 6.11× |
| `hybrid` (per-triangle) | 3868.8 ms | 642.1 ms | 6.03× |

This is where the kernels' own `parallel for` over triangles of A and their
`omp simd` inner loop over triangles of B engage. The SIMD half is compiler
work (clang vectorises the `bfSolver`/`penaltySolver` inner loop, which is why
those helpers carry `declare simd` with the `linear(...:3)` clause); the
parallel half is the pragma.

### Two bugs this work surfaced

* **560 KB of stack per loop iteration.** `bf`/`penalty`/`hybrid` kept
  `xPA[10000] … d[10000]` on the stack. Once the triangle loop is parallel, each
  thread needs that frame and the 512 KB OpenMP thread stack overflows — a bus
  error the first time a 4050-triangle mesh ran at 8 threads. They are heap
  buffers now, and sized from the partner mesh instead of a hard-coded 10000
  (that bound was never checked).
* `updatePosition`'s bare `#pragma omp parallel for` (mesh vertices, inside the
  per-particle loop) fired 15 651 fork/joins per step once OpenMP was actually
  on: 353 ms/step at 8 threads versus 2 ms at 1. It is gated now
  (`if(numberOfVertices > 1024)`), which is why the suite's wall time fell from
  44.9 s to 15.1 s.

### Verification

* `tests/parallel_test.cpp` (ctest `parallel`): every model, 1 thread versus all
  threads, **bit-identical** contacts and state — the driver merges per-candidate
  results in candidate order, so accumulation order is the serial one.
  The scenes are sized so the guards are actually true (730 bodies / 2025
  contacts for `Sphere`, 110 contacts for the mesh models) and a second section
  calls `bf`, `penalty` and `hybridWithPerTriangleFallBack` directly on two
  1352-triangle walls, which clears the 512-triangle grain: 66k/67k contacts
  compared element-wise at 1 and 8 threads. Without that, the first version of
  this test compared the scalar loop with itself — every grain guard was false.
* `ctest` was green with `-DDELTA_ENABLE_OPENMP=ON` (10/10) and
  `-DDELTA_ENABLE_OPENMP=OFF` (10/10) at the time of this measurement; the
  current tree has 16 serial tests (18 with AMReX) and passes the serial build.
* The three kernels return the same contact count in the ON and OFF builds
  (205 194 `bf`, 211 469 `penalty`/`hybrid` on the 4050-triangle pair), which is
  how the `declare simd` layout was checked.

### Review findings that were acted on

* `bf.h` declared `linear(...:3)` for the **A** triangle pointers too, but the
  enclosing `omp simd` loop runs over triangles of B while A is loop-invariant:
  a lane k would be told to read `A + 3k`. Dropped; only the B pointers are
  linear now. (No behaviour change with the current clang — the contact counts
  above are unchanged — but the clause described a layout the call site does not
  have.)
* The grain guards made the first version of `parallel_test` vacuous (5 bodies,
  ≤12 triangles: every `if()` false). Fixed as described above.
* Left as-is, with comments: `omp_set_max_active_levels(1)` is process-global
  (deliberate — the driver owns the outer region); `hybridWithPerTriangleFallBack`
  walks A's triangles with B's triangle count (pre-existing bug, flagged with a
  `shortcut:` comment — fixing it changes results); per-triangle scratch is
  heap-allocated per outer iteration rather than thread-local (works, ~35k small
  allocations in the worst measured call).

---

## Benchmark plot audit notes (pre-gate, 2026-12-21)

Branch purpose: record the review of the committed benchmark plots/README so the
next benchmark run on a compute node can regenerate a correct, complete set.
No plots were regenerated in this branch because `tools/bench/results/` is
git-ignored and was not present.

**Note (2026-12-22):** all numbers below predate the AABB gate added to the
bruteforce wrapper and hybrid's fallback that day; they are superseded by
`docs/SOLVER-FINDINGS.md` and run `tools/bench/results/20261222-095004/`.

### What is already correct (run 20261221-162707)

- `docs/benchmarks/pair_solvers.png`: bar values match the findings table:
  144/81/20/261, 356/492/130/899, 162/231/93/301 ns/pair.
- `docs/benchmarks/scalar_vs_simd.png`: left panel now shows all four pair
  solvers per geometry; right panel has all five kernel entries (1T vs maxT).
- `docs/benchmarks/wrapper_calls.png`: expected bars (~350/372/4400/354 ms).
- `docs/benchmarks/kernel_speedup.png`: bf/penalty/hybrid ~8x,
  penalty-boundary-aware ~1x.
- `docs/benchmarks/hopper.png` and `thread_scaling.png`: expected models
  present.

### Issues to fix before regenerating/claiming a full comparison

1. **Wrapper timings are multi-threaded but recorded/labelled as 1 thread.**
   `tools/bench/all_solvers_bench.cpp:444` reads `omp_get_max_threads()`, but
   neither its wrapper section nor its loops force a single thread; the
   detection wrappers use `omp parallel for` for 4050 triangles. The wrapper
   CSV rows hardcode `threads=1` at `all_solvers_bench.cpp:488-490`.
   Consequence: ~350 ms bf vs ~372 ms penalty and ~4.4 s boundary-aware are
   max-thread comparisons; the "~12x wrapper cost" conflates serial
   boundary-aware with parallel bf/penalty/hybrid. Either set one thread for
   the wrapper section (and record it) or explicitly label the actual thread
   count and qualify the prose.

2. **Pair plots hide fallback/rejection rates.**
   `pair_solvers.png` and `scalar_vs_simd.png` plot only `ns_per_pair`;
   `contacts` and `fallback` from the CSV are ignored. On coplanar walls
   penalty-block's 20 ns is a 100%-fallback rejection, not a solved contact.
   Plain penalty's missed degenerate contacts on walls are also invisible in
   `wrapper_calls.png`. Add annotations/panels for fallback % and/or contacts.

3. **Hybrid is missing from pair-level plots.**
   `all_solvers_bench.cpp:455` measures only bf, penalty scalar/block,
   boundary-aware. README recommends `hybrid` and says SIMD matters for
   penalty/hybrid, but neither pair plot has a hybrid series. Add hybrid to
   the pair-solver benchmark or clearly state the omission.

4. **Convex GJK/EPA is measured but never plotted.**
   The CSV has a `convex` section and `setup_convex_cubes.png` exists, but
   `make_report.py` never creates a convex chart and README only cites
   1.26 us/pair in prose. Add a convex plot and embed it.

5. **`thread_scaling.png` is incomplete and has a bar-offset bug.**
   - Right panel plots only penalty/hybrid/hybrid-batch; bf, convex,
     boundary-aware and sphere scaling are absent, so the claimed
     5.3-7.1x / 1.7x / <1x comparison is not shown.
   - `hybrid-batch (duplicate)` is plotted as a distinct model alongside
     `hybrid`.
   - `make_report.py:499`: `off` is `-0.19` for SIMD models even when only the
     AVX2 build is present, shifting penalty/hybrid/hybrid-batch bars left of
     their ticks. Guard `off` on `len(vals_1t) == 2` as the alpha guard was.

6. **"Kernel" vs "wrapper" is not a real distinction.**
   `parallel_bench.cpp` `kernelCall()` calls the same detection functions as
   `all_solvers_bench.cpp` `timeWrapper()`. Setup figures 7 and 8 describe the
   same full narrowphase path as different levels. Reword the setup/report.

7. **Hardcoded 16 threads.**
   `make_report.py:432` hardcodes "1 vs 16 threads"; tick lists at lines
   536/560 hardcode `[1,2,4,8,16]`; README says 1-vs-16. Derive these from
   `BENCH_THREADS`/data so 8- or 32-core runs do not get wrong titles/ticks.

8. **Hopper body-count wording.**
   `README.md:186` and the setup caption say "15 651 spheres".
   `input/dim3/hopper.mbfcp` has 15,625 spheres + 26 obstacle bodies (208 wall
   triangles) = 15,651 bodies total. The plot title already says bodies.

9. **Stale prose numbers in docs.**
   - `docs/SOLVER-FINDINGS.md`: says "21 ns" vs table 20 ns; "random pairs
     131 vs 364 ns" vs table 130 vs 356 ns.
   - `docs/full_documentation/chapters/12_tests_bench.tex`: old pre-162707
     numbers (21 ns, 32 ns SSE2, 344 vs 320 ms, 131 vs 364 ns, 84 vs 161 ns,
     327 ms, 8.5x, 343 vs 339 ms) and says the runner builds SSE2+AVX2 while
     it now defaults to AVX2 only.
   - `tools/bench/README.md`: convex gap says "+3.8 mm" but code goes to
     +4 mm.

10. **Minor presentation gaps.**
    `wrapper_calls.png` and `kernel_speedup.png` draw every bar in one blue
    color, contradicting the consistent-per-solver-color comment; wrapper plot
    shows `hybrid` and duplicate `hybrid-batch` as separate models. Collapse
    or annotate duplicates and use the shared palette.

### Compute-node checklist

1. Run `tools/bench/run_all.sh` on the compute node with the intended thread
   list (and `RUN_SSE2=0` for the AVX2-only report, or decide to include SSE2).
2. Fix the script issues above, then run
   `python3 tools/bench/make_report.py tools/bench/results/<new-run>`.
3. Copy regenerated relevant PNGs to `docs/benchmarks/` and update README /
   `docs/SOLVER-FINDINGS.md` / full-documentation numbers from the same run.
4. Verify the final plots include: all pair solvers (including hybrid signal),
   wrapper comparison with thread count, convex plot, full engine-model thread
   scaling, and fallback/contact annotations.
