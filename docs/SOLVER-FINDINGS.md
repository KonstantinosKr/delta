# Solver findings (December 2026 benchmark campaign)

**How to read this document.** Section 1 is the story in plain language and
first principles: what each solver computes, what it costs per geometry
regime, and why. Sections 2–6 carry the numbers behind each claim in the same
order (per-pair single core → wrapper → threads → experiments). Section 6 is
the actionable roadmap. If you read only one section, read section 1; if you
doubt a claim, follow its pointer to the table that supports it.

**Runs.** Campaigns of 2026-12-21/22 via `tools/bench/run_all.sh`: baseline
`20261221-103854`, cap-4 experiment `20261221-132550`, consistent-naming
rerun `20261221-161008`, the AVX2-only rerun `20261222-095004` (pre-hoist
gate state), `20261222-114458` (gate hoist + hybrid2d SIMD 2D fallback),
and the final rerun `20261222-120623` (hybrid2d added to the pair/pile
benchmarks and all plots; numbers below are from that run; historical
values are named explicitly).
Machine: 16 CPUs, AVX2 Release build (the SSE2 variant exists in
`tools/bench/run_all.sh` via `RUN_SSE2=1`, but the report tracks AVX2),
commit at run time `f09f0600`. Raw logs, CSVs,
plots and the PDF report live in `tools/bench/results/<run>/` (regenerate
with `tools/bench/make_report.py`).

**Glossary.** *Pair* = two triangles (or bodies) that might touch.
*Newton iteration* = one step of the iterative closest-point solve in the
penalty method (a 4x4 linear system per iteration). *SIMD lanes* = pairs
processed simultaneously by one vector instruction (2 on SSE2, 4 on AVX2).
*Coplanar* = both triangles lie in the same plane — the degenerate case
where Newton does not converge. *Fallback* = rerunning bruteforce for pairs
the penalty solver gave up on. *fb* (in plots) = the percentage of pairs
whose Newton solve failed (no-fallback penalty emits no contact for them;
hybrid reruns bruteforce). *Wrapper* = the full narrowphase call (pairs → contact
points → hardened normals → filtering), which parallelizes internally over
triangles of A.

## 1. The solvers, their geometry regimes, and the single-core story

![Dense parallel stack geometry](benchmarks/setup_dense_stack.png)


### 1.1 What each solver actually computes

- **`bruteforce` (`bfSolver`)** — the exact closest points by direct case
  analysis: 6 point-to-triangle + 9 edge-to-edge evaluations per pair
  (Ericson-style closest-feature tests), then the nearest of the 15
  candidates. No iteration, no convergence question: ~150 closed-form dot/
  cross products and a branch per feature case. Always exact; the oracle
  every other solver is measured against.
- **`penalty`** — reformulates closest-point search as *minimizing the
  squared distance between the two triangles over their barycentric
  coordinates* (s,t,u,v), with a barrier term that keeps the coordinates in
  the triangle. Newton iterations on the 4x4 Hessian system; starts from a
  fixed guess (0.33, 0.33, 0.33, 0.33); stops when the gradient norm drops
  below tolerance or the iteration cap (8; 4 in hybrid) is reached.
  **No fallback** (since 2026-12-22): failed pairs — degenerate, coplanar,
  non-converging — emit **no contactpoint**. Raw speed, no exactness
  guarantee; the exact contract is `hybrid`'s.
- **`penalty-block`** — the same math hand-vectorized: one fixed triangle A
  splatted into AVX2 vectors, 4 B triangles solved per instruction stream
  (`kSimdLanes = 4`), with a per-lane coplanarity pre-check *before* any
  Newton work (coplanar lanes exit immediately with the fallback flag).
- **`hybrid`** — the production contract: penalty-block first, then the
  exact bruteforce kernel per *failed* pair — **gated by a sound per-triangle
  AABB precheck** (since 2026-12-22): if the triangle bounding boxes are
  farther apart than the contact margin (the box distance is a lower bound
  on the triangle distance), no contact is possible and the pair is skipped
  — since the same day's hoist, before the penalty attempt, not only
  before bf. Guaranteed bit-identical to bruteforce by
  `tests/parallel_test.cpp`. `hybrid-batch` is the same code (duplicate; see
  ARCHITECTURE).
- **`penalty-boundary-aware`** — runs the same penalty Newton but *accepts
  its answer only when it certifies an interior, separated solution*
  (barycentric coordinates strictly inside both triangles, non-zero
  distance). Everything else — degenerate, coplanar/parallel, boundary
  touches — goes to an exact 6 vertex-face + 9 edge-edge + parallel-face
  solver. Distances/witnesses agree with bruteforce to ~1e-15 while keeping
  the iterative path where it is valid; contact counts can differ by FP
  rounding for pairs sitting exactly on the margin (§2).
- **`convex` (GJK/EPA)** — for convex bodies: GJK walks the Minkowski
  difference with support mappings until the simplex certifies separation;
  on intersection EPA expands the simplex to measure penetration depth.
  Touching/degenerate cases return a zero-depth contact with a normal from
  a fallback.
- **`sphere`** — analytic: sphere-sphere overlap and sphere-vs-triangle
  plane/edge/vertex distance. No iteration, no SIMD (nothing to amortize),
  driver-bound.

### 1.2 The three geometry regimes — and the measurement that pins them

The pair benchmarks (1 thread) show that **Newton's convergence, not the
arithmetic volume, decides who wins**:

| regime | workload | Newton behavior | winner at 1 thread |
|---|---|---|---|
| Converging | parallel overlap, gap 0.5–3.5 mm | converges in 2–3 iterations on every pair, 0 % fallback | `penalty-block` 84 ns vs bruteforce 174 ns (2.1×) |
| Failing-fast | coplanar walls (same plane, 1.5 mm shift) | cap on 100 % of pairs, pre-check rejects before Newton (no contact emitted) | `penalty-block` 21 ns — a *rejection*, not an answer; plain penalty emits no contact |
| Failing-slow | random oriented pairs | cap on 100 % of pairs, *after* burning iterations | `penalty-block` 132 ns vs bruteforce 364 ns — still faster, but no pair is actually solved (100 % fail) |
| Converging all-near | dense parallel stack | converges on 100 % of pairs, all within margin | `penalty-block` 75 ns vs bruteforce 202 ns (2.7×); `hybrid-pair` 77 ns |

The random-oriented row is the subtle one: SIMD block "wins" there while
producing **zero solved pairs** — its 132 ns is the cost of *trying and
failing* Newton in vectorized form, which is still cheaper than bruteforce's
364 ns of exact evaluation. Under the no-fallback contract plain penalty
emits no contact for them; hybrid reruns bruteforce for failed pairs that are
within the contact margin and now skips it otherwise (AABB gate). Any claim
that "SIMD wins on general geometry" must be read as "SIMD fails cheaper on
general geometry".

Two structural points complete the picture:

**The converging regime cannot be realized in an all-pairs kernel call.**
The pair-bench converging numbers (84 vs 174 ns) come from a B mesh stacked
on top of A. In an all-pairs A×B evaluation, most pairs are *far apart*
(nothing a broadphase would have kept), Newton fails on them, and — under
the no-fallback contract — plain penalty emits no contact for them. Hybrid's
AABB gate — **hoisted before the block attempt since 2026-12-22** — culls
those far pairs without needing a broadphase, and after the same gate landed
in `bf()`'s wrapper the models sit within noise on the degenerate walls
(hybrid2d 23.9 / hybrid 24.5 vs bf 25.4 ms kernel, `20261222-120623`); with
the SIMD 2D fallback, `hybrid2d` also leads the stacks kernel and ties the
walls wrapper (§3). Note the kernel "converging stacks" workload is
*near-parallel*, not exactly parallel: Newton fails on most of its
margin-resident pairs (plain penalty emits 16 154 of bruteforce's 164 025
contacts) — the pair-bench variant of that construction is the truly
converging one (0 % fallback).

**The soup quantifies what the AABB gate removed.** On the beyond-margin
soup (2.25 M pairs, zero possible contacts) the ungated hybrid paid 73 ms
vs bruteforce's 66 ms at 16 threads (run 20261222-005727). With the AABB
gate in hybrid's fallback, hybrid dropped to 20 ms (run 20261222-095004);
after the same gate landed in `bf()`'s wrapper, gated bruteforce is
**2.1 ms**; after the hoist, hybrid is 1.79 ms and hybrid2d 1.90 ms
(0 contacts, 20261222-120623). Plain penalty is 31 ms (no fallback,
0 contacts).

**Near-pair break-even.** With hybrid's gate hoisted before the penalty
attempt and bf's gate before bfSolver, only near pairs remain and the
per-pair costs are regime-dependent: converging pairs — bf 174 ns vs
penalty-block 84 ns (hybrid wins outright); coplanar-type failures — bf
159 ns vs hybrid's 21 ns attempt + 159 ns fallback = 180 ns (bf wins by
~13 %); slow-failing pairs — hybrid's ~132 ns attempt + fallback ≈ 310 ns
can never beat bf. On a mixed near set with coplanar-type failures, hybrid
wins iff the converging fraction is roughly `c > (180−159)/(180−84) ≈ 0.22`;
on random-heavy near sets (all slow-fail) gated bf wins. The measured walls
call (hybrid2d 23.9 / hybrid 24.5 vs bf 25.4 ms kernel) sits inside that
noise band; the SIMD 2D fallback is what tips the sparse geometries.

**The dense parallel stack is the hybrid-favouring setup.** 2 mm right
triangles confined to two parallel planes 2 mm apart, rotated in-plane and
jittered in a 0.5 mm box (normals parallel, planes separated, every pair
inside the 4 mm margin — measured 100 % contacts, 0 % fallback).
Pair level: penalty-block 75 ns,
hybrid-pair 77 ns, bruteforce 202 ns; kernel 16T: hybrid 37.4 ms vs bf 44.4 ms
(both 640 000 contacts); 1T: 96 vs 179 ms. Bruteforce does not vectorise
(0.86–0.93× under SIMD) while penalty-block runs 4 AVX2 lanes. Hybrid's
*absolute* time is better at every thread count; its thread-speedup **ratio**
is lower (2.56× vs bf 4.03×) because both wrappers share a serial
contact-list assembly floor — reduce/parallelise that copy to make the ratio
favour hybrid too.

`hybrid-pair` (penalty-first + bruteforce on fallback, measured per pair
without SIMD amortization; cap 8 vs production cap 4, so it slightly
overstates the production toll). Careful with the walls row: only
`hybrid-pair` pays the AABB gate there (the bruteforce row calls `bfSolver`
directly), so 28 vs 159 ns reflects the **gate**, not cheaper solver
arithmetic. On random pairs both are ungated and the toll is real:
521 vs 364 ns (within noise of attempt + fallback); on converging pairs
hybrid-pair is just penalty (85 ns). The production `hybrid` wrapper with
the AABB-gated fallback was the fastest exact model (walls 63 vs 322 ms,
soup 19 vs 60 ms, stacks 148 vs 325 ms — run 20261222-084120) until the
same gate was added to `bf()`'s wrapper, when bruteforce led
every measured call (33 vs 65 ms walls wrapper; 1.9 vs 20 ms soup; 24 vs
162 ms stacks) until the gate hoist and hybrid2d (§3); hybrid keeps exactness and the converging near-pair
upside (break-even above).

### 1.3 Per-iteration cost, from first principles

One penalty Newton iteration is ~4 gradient dot products + a dense 4x4
elimination (~60–100 flops) + feasibility checks — roughly 300–500 uniform,
branch-light flops for a 2–3-iteration pair. Bruteforce is ~150–200 flops
but spread over 15 branchy feature cases. So:

- scalar: bruteforce's lower flop count wins on every regime except deep
  convergence (parallel overlap, where scalar penalty is still ~1.4× slower).
- SIMD: the penalty math parallelizes perfectly across lanes (same code path
  for every pair); bruteforce's case analysis does not (measured 0.86–0.93×,
  slightly slower vectorized). With 4 lanes, penalty-block amortizes its
  heavy arithmetic and beats bruteforce everywhere — but on the two failing
  regimes the "win" is a cheaper *failed attempt* (coplanar) or a cheaper
  *fallback pipeline stage* (random).

## 2. Per-pair results (1 thread, ns/pair) — run 20261222-120623

| workload | bruteforce | penalty-scalar | penalty-block | hybrid-pair | hybrid2d-pair | penalty-boundary-aware |
|---|---|---|---|---|---|---|
| coplanar walls (100 % fb for penalty/hybrid) | 159 | 83 | **21** | 28 | 30 | 281 |
| random oriented (100 % fb) | 364 | 500 | **132** | 521 | 553 | 944 |
| parallel overlap (0 % fb) | 174 | 225 | **84** | 85 | 85 | 295 |
| dense parallel stack (0 % fb, all 200k contacts) | 202 | 244 | **75** | 77 | 77 | 312 |

Contacts (coplanar walls): bruteforce 6196, penalty* 2374, hybrid-pair 6196,
hybrid2d-pair 6191,
penalty-boundary-aware 6191. The 5-contact pba gap (and 205 045 vs 205 194 at
wrapper level) is not a solver disagreement: on the 2 mm grid with a 4 mm
margin many pair distances sit exactly on the threshold; `parallelFaceSolver`
projects coplanar pairs into a 2D frame and lifts back, perturbing `d²` by
~1e-20 and flipping the `<= margin` comparison (full walls: 283 flips, 216
lost, 67 gained). (*) pair-level penalty = raw kernel, no
fallback — diagnostic only: under the library contract the wrapper
emits 0 of 205 194 contacts on walls (−100 %). Caveat: the pair benchmark
counts a "contact" whenever the pair distance is within the margin *without*
checking the failed flag, so the 2 374 figure is an artefact — it includes
leftover Newton guesses from failed pairs and is not a real contact set (the
library wrapper for the same geometry emits 0). The penalty-scalar/block pair-level rows do not
include the fallback — that is what `hybrid-pair` adds.

Key reading of the coplanar row: penalty-block "wins" there because the
coplanar pre-check *exits* instead of solving — every pair is flagged
`failed`, and under the no-fallback contract the callers emit nothing for
them. The 21 ns is a cheap refusal, not a fast contact answer; the
wrapper-level penalty skips the whole workload (40 vs 29 ms hybrid2d, 0 contacts).

## 3. Solver verdicts

- **`bruteforce`** — exact scalar oracle, **AABB-gated in its `bf()`
  wrapper** (bfSolver itself stays exact for direct callers): the bit-exact
  baseline; kernel walls 25.4 ms (vs hybrid2d 23.9 / hybrid 24.5), soup
  2.1 ms (vs hybrid 1.79), stacks 19.9 ms (vs hybrid2d 20.5 — the one
  geometry where bf is still ahead, by 3 % within run-to-run noise), dense
  stack 44.4 ms (vs hybrid 37.4); wrapper walls 29.4 ms (vs hybrid2d 28.6 /
  hybrid 30.8); 4.0–9.0× kernel scaling (the only serial parts are the B-mesh AABB
  precompute and the result-list copy — the gate sits inside the parallel
  loop), 2.6× pile. Does not benefit from SIMD lanes.
- **`penalty` (block)** — 2.7–4.0× over scalar penalty and 2.1× (converging)
  to 7.6× (coplanar rejection) vs bruteforce per pair, but remember *what it is faster at*: on
  parallel overlap it solves; on coplanar walls it rejects cheaply; on
  random pairs it fails cheaply and emits nothing. Not usable where failed
  pairs matter.
- **`penalty-boundary-aware`** — accuracy oracle: distances/witnesses agree
  with bruteforce to ~1e-15; contact counts differ only by exact-margin FP
  rounding on coplanar walls (6191 vs 6196 pair-level, 205 045 vs 205 194
  wrapper-level; see §2). (The "0 certified mismatches" figure in
  `solver_bench` is plain penalty vs bf, not a pba measurement.)
  ~1.5–2.6× bruteforce per pair, ~155× the gated bf wrapper per
  call (4538 vs 29 ms), and does not parallelize (1.00×). Reference tool, not a
  production path.
- **`hybrid`** — bruteforce-accuracy (bit-identical by test contract); its
  AABB gate is now **hoisted before the penalty-block attempt** (2026-12-22,
  applied only to `hybrid`/`hybrid2d`, not the legacy batch variants): only
  margin-resident pairs are attempted and the fallback reruns bf on the same
  pairs as before, so results stay bit-identical while the wasted block work
  on far pairs disappears — walls kernel 108.7 → 24.5 ms (bit-identical
  contacts); wrapper walls 30.8 ms vs bf 29.4 ms (0.4 ms apart, noise-level).
  Pair-level `hybrid-pair` uses block+AABB gate: walls 28 vs 159 ns bf
  (gate-dominated — only hybrid-pair pays the gate there), converging
  overlap 85 vs 174 ns. Newton cap is 4 (see §5).
- **`hybrid-batch`** — legacy duplicate of `hybrid`: same penalty+fallback
  algorithm, kept labelled as duplicate; **keeps the old gate-after-block
  structure** (the hoist below applies only to `hybrid`/`hybrid2d`).
- **`hybrid2d`** — hybrid with (a) the AABB gate hoisted *before* the
  penalty-block attempt and (b) coplanar/parallel failed pairs solved by the
  **4-lane SIMD 2D projection solver** (`coplanarParallelSolverBlock`, math
  shared with penalty-boundary-aware's `coplanarParallelSolver` — verified
  bit-identical to it on 20k random coplanar pairs) instead of scalar
  `bfSolver`. Non-coplanar failed pairs still rerun bfSolver
  bit-identically; 2D-solved pairs agree with bf in distance to FP tolerance
  but contact membership at an exact margin tie can flip (205 267 vs bf's
  205 194 on walls; net +73, while the oracle's 2D solver nets −149 on the
  same walls — the difference is not yet explained). Kernel walls 23.9 ms (fastest exact; bf 25.4 /
  hybrid 24.5), stacks 20.5 ms (bf 19.9, 3 % the other way), soup 1.90 ms
  (hybrid 1.79), walls wrapper 28.6 ms (fastest; bf 29.4 / hybrid 30.8),
  all `20261222-120623`.
- **`convex` (GJK/EPA)** — 1233 ns per convex cube pair (199/200 pairs
  within 4 mm); scales poorly on the 36-box pile (~0.8× at 16 threads,
  per-pair serial work).
- **`sphere`** — analytic, driver-bound; 16 threads can even *lose* speed
  (0.8×) on the pile because the workload is too small to amortize
  fork/join.

## 4. Parallelism picture (run 20261222-120623)

| level | result |
|---|---|
| full kernel call, 1 → 16 threads, coplanar walls | hybrid2d **23.9 ms** (205 267, margin-tie flips) vs hybrid 24.5 ms (205 194, bit-identical to bf) vs bruteforce 25.4 ms; penalty 40.3 ms (0 contacts); speedups: hybrid2d 6.0×, hybrid 4.4×, bf 4.6×; boundary-aware 1.00× |
| full kernel call, soup beyond margin (2.25 M pairs, 0 contacts) | hybrid **1.79 ms** vs hybrid2d 1.90 ms vs bruteforce 2.12 ms (all 0 contacts); penalty 30.5 ms; hybrid 9.9×, hybrid2d 9.5×, bf 9.0× |
| full kernel call, near-parallel stacks | bruteforce **19.9 ms** vs hybrid2d 20.5 ms vs hybrid 24.7 ms (164 025 contacts identical; 3 % bf edge, noise-level); penalty 224 ms but only 16 154 contacts (Newton fails on most margin-resident pairs — near-parallel, not exactly parallel); hybrid2d 6.9×, bf 5.8× |
| full kernel call, dense parallel stack (800×800, 640 000 contacts) | hybrid **37.4 ms** vs hybrid2d 37.7 ms vs bruteforce 44.4 ms (penalty 34.4 ms, no fallback contract); hybrid 2.6×, bf 4.0× |
| wrapper calls (walls, 16 threads) | hybrid2d **28.6** (205 267), bruteforce 29.4 (205 194), hybrid 30.8 (205 194), penalty 39.7 (0), boundary-aware 4538 ms |
| engine models, 36-box pile, 1 → 16 threads | 2.5–7.0× for triangle models (bf 2.7, penalty 4.1, pba 7.0, hybrid 2.5, hybrid2d 3.6, hybrid-batch 3.4); sphere 0.6×, convex 0.8× |
| hopper, 15 651 bodies, 1 → 16 threads | 1.83× ceiling — serial driver/broadphase dominates (Amdahl) |

## 5. Experiments performed

- **Newton cap 8 → 4 for hybrid** (`penaltySolverBlock` takes
  `maxNewtonIterations`; hybrid passes 4). Toll reduction on walls
  (wrapper 363→343 ms in the `132550` experiment). Pairs that would converge
  at 5–8 iterations now take the exact bruteforce path. Marginal but
  positive on AVX2.
- **Coplanar-check hoisting** (analysed, not implemented): the per-pair
  coplanarity test must be paid wherever it sits and is already
  SIMD-amortized inside the block; expected gain ≤ ~7 % on the wall workload
  only, within noise. Not worth restructuring for.
- **AABB precheck in hybrid's fallback** (2026-12-22): each triangle gets
  a 3-axis AABB; for a failed pair, if the AABB-to-AABB lower-bound distance
  exceeds the contact margin, `bfSolver` is skipped (and `d` forced out of
  margin since failed-lane points can lie outside the triangle). Applied to
  all four hybrid variants. Sound: AABB distance ≤ true triangle distance.
  Results: hybrid became fastest exact on all three geometries (60 vs 319
  ms walls, 19 vs 60 soup, 148 vs 325 stacks; contact counts unchanged) —
  **superseded the same day** by the gate in `bf()`'s wrapper, then
  re-superseded by the gate hoist (below), which recovers the win with
  bit-identical results (§3).
- **No-fallback contract for plain penalty** (2026-12-22): `penalty()` and
  `penaltyStat()` no longer rerun `bfSolver` for failed pairs — they emit no
  contactpoint instead. Plain penalty no longer wins any walls or soup call
  (gated bf 23.3 ms walls kernel vs penalty's 40.6 ms, 0 contacts; soup 1.9
  vs 31 ms); its only lead is the dense-stack kernel (34.4 vs hybrid
  37.4 ms) — the fallback was also its degenerate-geometry path.
  Exactness moves entirely to `hybrid`. Tests updated to the new contract
  (narrowphase/parallel).
- **Serial broadphase reach fix + lightweight collision snapshot** (2026-12-22):
  `haloOverlap()` compared centre distance against the sum of halo *diameters*
  (2.2× the true sphere contact reach) and used the same diameter scale for the
  cell size and obstacle query; now uses half-halo sum + skin (still 1.1×
  conservative), and `Collisions` stores a partner kinematics snapshot instead
  of copying the full `ParticleRecord` per contact pair. Hopper probe (15 651
  bodies, 20 steps): candidates 739 185 → 87 088, contactDetection 1T
  ~179 → ~67 ms, 16T ~95 → ~56 ms, total step 1T ~197 → ~83 ms (~2.4×), 16T
  ~106 → ~66 ms (~1.6×), contacts identical (312 660 contact events over 20
  steps). Not yet in a full campaign rerun; ctest 42/42 passes with AMReX MPI.
- **Pair-level hybrid measurement added** (`hybrid-pair` and
  `hybrid2d-pair` rows in `all_solvers_bench`): quantifies the fallback toll
  without SIMD amortization, which the wrapper numbers had hidden. Both
  rows now also appear in the pair-solver plots, and `hybrid2d` is measured
  in the engine 36-box pile.
- **Per-geometry kernel section** (`parallel_bench` §3 now runs coplanar
  walls, a beyond-margin random soup, near-parallel stacks and the dense
  parallel stack): isolates the fallback toll per regime and surfaced the
  distance-gate opportunity (pre-gate run: hybrid 95 vs bruteforce 60 ms at
  16 threads, 0 contacts — superseded; after the gates, run 095004: hybrid
  20.4 vs gated bf 1.9 ms; after the hoist, run 120623: hybrid 1.8 vs bf
  2.1 ms and hybrid2d 1.9 ms).
- **Gate hoist in `hybrid`/`hybrid2d` + SIMD 2D fallback** (2026-12-22, run
  `20261222-120623`): hybrid's AABB gate now runs before the penalty-block
  attempt (compacted candidate list; results bit-identical to bf — verified
  by `narrowphase_test` and `parallel_test`), and hybrid2d's coplanar/
  parallel fallback is a 4-lane SIMD 2D projection block
  (`coplanarParallelSolverBlock`, branchless, verified bit-identical to the
  scalar 2D path on 20k random coplanar pairs). Outcome: the penalty family
  is fastest on the walls, soup and dense-stack kernels (§3, §4), ties the
  walls wrapper, and sits within 3 % on the stacks kernel; all hybrid2d /
  hybrid pair and pile rows are now in the benchmark plots.

## 6. Roadmap (ordered by expected payoff)

1. **Broadphase for the triangle models** — triangle-model kernels currently
   receive all A×B pairs; `TriBvh`/`ObstacleBvh` and the serial Verlet grid
   already exist and are used elsewhere (`ObstacleBvh` for sphere/hybrid
   obstacle filtering, Verlet cache for the serial engine). Feeding the
   triangle models from the broadphase beats faster pairs, and it is the only
   fix for the hopper's 1.83× ceiling.
2. **Warm-started Newton** — seed iteration *t* from the previous step's
   barycentric coordinates (contacts persist); typically 2–3 iterations → 1.
3. **Single precision** — `iREAL` is double; float doubles the AVX2 lane
   count and halves memory traffic. Verify accuracy against bruteforce
   first.
4. **Parallelize the serial parts** — boundary-aware's exact coplanar solver
   (1.00×) and the Sphere driver pair-loop (loses speed at 16 threads).

Not worth more effort: more cap tuning, bruteforce SIMD lanes, hoisting the
plain-penalty coplanar check — all measured or bounded to noise by this
campaign. (The hybrid gate hoist and the hybrid2d 2D fallback were worth it
and are implemented — see §3.)

## 7. Naming (canonical set)

One canonical name per solver across CLI, enum, benchmarks and docs:
`sphere`, `bruteforce`, `penalty` (SIMD block, no fallback; kernel variants
`penalty-scalar`/`penalty-block`), `penalty-boundary-aware`, `hybrid`,
`hybrid-pair` (pair-level hybrid decision cost), `hybrid2d` (2D-fallback
hybrid), `hybrid-batch` (duplicate,
labelled as such in outputs), `convex`. Deprecated CLI aliases:
`hybridbatches`, `penaltyboundaryaware`.

---

## 8. Results publication note (former RESULTS.md)

No benchmark numbers are currently published. The earlier tables in this file
were produced by experiment binaries and a `tools/verify.sh` that no longer
exist; they were marked stale and removed rather than kept next to the current
tree.

Current reproducible baseline:

- Serial build (`CMAKE_BUILD_TYPE=Release`, `DELTA_USE_AMREX=OFF`, OpenMP on):
  **15/15 ctest pass** (historical; the current tree passes 42/42 with AMReX MPI).
- Benchmarks were intentionally not run in the development container. To
  run `tools/bench/run_all.sh` on a dedicated benchmark machine and record
  ms/step, candidate pairs, narrowphase fallback rates and wall time per
  collision model/mode. The old `verify.sh`/`bench.py` harnesses were removed.
- [HISTORY.md](HISTORY.md) keeps the historical OpenMP measurements and
  other archived notes (they predate the Verlet broadphase cache and convex/BVH
  additions).
