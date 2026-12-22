# Solver findings (December 2026 benchmark campaign)

**How to read this document.** Section 1 is the story in plain language and
first principles: what each solver computes, what it costs per geometry
regime, and why. Sections 2–6 carry the numbers behind each claim in the same
order (per-pair single core → wrapper → threads → experiments). Section 7 is
the actionable roadmap. If you read only one section, read section 1; if you
doubt a claim, follow its pointer to the table that supports it.

**Runs.** Campaigns of 2026-12-21 via `tools/bench/run_all.sh`: baseline
`20261221-103854`, cap-4 experiment `20261221-132550`, consistent-naming
rerun `20261221-161008`, and the final AVX2-only rerun `20261222-005727`
(numbers below are from that run; historical values are named explicitly).
Machine: 16 CPUs, AVX2 Release build (the SSE2 variant exists in
`tools/bench/run_all.sh` via `RUN_SSE2=1`, but the report tracks AVX2),
commit at run time `73bd870a` (branch `plot-audit-notes`). Raw logs, CSVs,
plots and the PDF report live in `tools/bench/results/<run>/` (regenerate
with `tools/bench/make_report.py`).

**Glossary.** *Pair* = two triangles (or bodies) that might touch.
*Newton iteration* = one step of the iterative closest-point solve in the
penalty method (a 4x4 linear system per iteration). *SIMD lanes* = pairs
processed simultaneously by one vector instruction (2 on SSE2, 4 on AVX2).
*Coplanar* = both triangles lie in the same plane — the degenerate case
where Newton does not converge. *Fallback* = rerunning bruteforce for pairs
the penalty solver gave up on. *fb* (in plots) = the percentage of pairs
that fell back. *Wrapper* = the full narrowphase call (pairs → contact
points → hardened normals → filtering), which parallelizes internally over
triangles of A.

## 1. The solvers, their geometry regimes, and the single-core story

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
  below tolerance or the iteration cap (8, 4 in hybrid) is reached. If
  Newton fails — degenerate, near-parallel, coplanar — the pair is flagged
  and rerun exactly with `bfSolver`.
- **`penalty-block`** — the same math hand-vectorized: one fixed triangle A
  splatted into AVX2 vectors, 4 B triangles solved per instruction stream
  (`kSimdLanes = 4`), with a per-lane coplanarity pre-check *before* any
  Newton work (coplanar lanes exit immediately with the fallback flag).
- **`hybrid`** — the production contract: penalty-block first, then the
  exact bruteforce kernel per *failed* pair. Guaranteed bit-identical to
  bruteforce by `tests/parallel_test.cpp`. `hybrid-batch` is the same code
  (duplicate; see ARCHITECTURE).
- **`penalty-boundary-aware`** — runs the same penalty Newton but *accepts
  its answer only when it certifies an interior, separated solution*
  (barycentric coordinates strictly inside both triangles, non-zero
  distance). Everything else — degenerate, coplanar/parallel, boundary
  touches — goes to an exact 6 vertex-face + 9 edge-edge + parallel-face
  solver. The result matches bruteforce everywhere while keeping the
  iterative path where it is valid.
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
| Converging | parallel overlap, gap 0.5–3.5 mm | converges in 2–3 iterations on every pair, 0 % fallback | `penalty-block` 84 ns vs bruteforce 160 ns (1.9×) |
| Failing-fast | coplanar walls (same plane, 1.5 mm shift) | cap on 100 % of pairs, pre-check rejects before Newton | `penalty-block` 20 ns — but it is a *rejection*, every pair reruns bruteforce |
| Failing-slow | random oriented pairs | cap on 100 % of pairs, *after* burning iterations | `penalty-block` 131 ns vs bruteforce 379 ns — still faster, but no pair is actually solved (100 % fallback) |

The random-oriented row is the subtle one: SIMD block "wins" there while
producing **zero solved pairs** — its 130 ns is the cost of *trying and
failing* Newton in vectorized form, which is still cheaper than bruteforce's
379 ns of exact evaluation, but every answer comes from the fallback. Any
claim that "SIMD wins on general geometry" must be read as "SIMD fails
cheaper on general geometry".

Two structural points complete the picture:

**The converging regime cannot be realized in an all-pairs kernel call.**
The pair-bench converging numbers (84 vs 160 ns) come from a B mesh stacked
on top of A. In an all-pairs A×B evaluation, most pairs are *far apart*
(nothing a broadphase would have kept), Newton fails on them exactly as on
random pairs, and the hybrid contract reruns bruteforce for every failed
pair. That is why hybrid never beats bruteforce in absolute time in any
all-pairs measurement — the converging potential is only realizable after
pair filtering (broadphase).

**The soup quantifies the wasted toll.** On the beyond-margin soup (2.25 M
pairs, zero possible contacts) hybrid costs 95 ms vs bruteforce's 60 ms at
16 threads: the entire +57 % is rerunning the exact fallback for pairs that
cannot produce a contact. Gating the fallback on a conservative per-triangle
distance bound (skip the rerun only when the pair is provably beyond the
margin) would drop hybrid to roughly the block cost — ~40 % below
bruteforce — with bit-identical output. This is a concrete, low-risk
optimization; see §6.

`hybrid-pair` (penalty-first + bruteforce on fallback, measured per pair
without SIMD amortization; cap 8 vs production cap 4, so it slightly
overstates the production toll) confirms the arithmetic: on coplanar walls it
pays penalty + bruteforce (262 vs 145 ns), on random pairs likewise
(880 vs 379 ns, within timing noise of penalty+bruteforce), on coplanar
walls a little over the sum (262 vs 225 ns, single-shot reps=1), and on
converging pairs it is just penalty (222 ns). The production `hybrid`
wrapper amortizes the toll over SIMD lanes and threads on coplanar walls
(343 vs 319 ms, +7 %) — but on the soup the toll *grows* to +57 % (95 vs
60 ms), because every failed pair pays the exact rerun even beyond the
margin.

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

## 2. Per-pair results (1 thread, ns/pair) — run 20261221-213205

| workload | bruteforce | penalty-scalar | penalty-block | hybrid-pair | penalty-boundary-aware |
|---|---|---|---|---|---|
| coplanar walls (100 % fb for penalty/hybrid) | 145 | 80 | **20** | 262 | 262 |
| random oriented (100 % fb) | 379 | 494 | **131** | 880 | 904 |
| parallel overlap (0 % fb) | 160 | 223 | **84** | 222 | 299 |

Contacts (coplanar walls): bruteforce 6196, penalty* 2374, hybrid-pair 6196,
penalty-boundary-aware 6191. The penalty-scalar/block pair-level rows do not
include the fallback — that is what `hybrid-pair` adds (−62 % contact loss
is the *without-fallback* number, included for diagnosis).

Key reading of the coplanar row: penalty-block "wins" there because the
coplanar pre-check *exits* instead of solving — every pair is flagged
`failed` and the callers rerun the bruteforce kernel (`bfSolver`). The 20 ns
is a cheap refusal, not a fast contact answer; the wrapper-level penalty
ends at bruteforce-cost + pre-check (wrapper 358 vs 322 ms).

## 3. Solver verdicts

- **`bruteforce`** — the fastest *accurate* model on degenerate-heavy
  workloads at the kernel level (kernel call 8.6× scaling, 319 ms/call
  walls, 5.7× pile). Does not benefit from SIMD lanes (branch-heavy
  closed-form evaluations), but scales fine over threads.
- **`penalty` (block)** — 2.7–4.0× over scalar penalty and 1.9× (converging)
  to 7× (coplanar rejection) vs bruteforce per pair, but remember *what it is faster at*: on
  parallel overlap it solves; on coplanar walls it rejects cheaply; on
  random pairs it fails cheaply and everything falls back. Not usable
  without the fallback.
- **`penalty-boundary-aware`** — accuracy oracle: bruteforce-level
  agreement (6191 vs 6196 contacts; 0 certified mismatches on all
  workloads). ~1.8–2.4× bruteforce per pair, ~13× per wrapper call
  (4350 ms), and does not parallelize (1.00×). Reference tool, not a
  production path.
- **`hybrid`** — bruteforce-accuracy at ≈bruteforce wrapper cost
  (343 vs 319 ms in the final run), bit-identical to bruteforce by test
  contract. Pair level (no SIMD amortization) it is 1.4–2.4× bruteforce —
  the block amortization is what closes the gap. The Newton cap was reduced
  from 8 to 4 (see §5).
- **`hybrid-batch`** — duplicate of `hybrid` (same code, cosmetic diff);
  kept labelled as duplicate, CLI `hybridbatches` maps to `hybrid` with a
  warning.
- **`convex` (GJK/EPA)** — 1254 ns per convex cube pair (199/200 pairs
  within 4 mm), the fastest engine model on the 36-box pile (0.9 ms/step),
  but scaling saturates at ~1.5× (per-pair serial work).
- **`sphere`** — analytic, driver-bound; 16 threads can even *lose* speed
  (0.8×) on the pile because the workload is too small to amortize
  fork/join.

## 4. Parallelism picture (run 20261222-005727)

| level | result |
|---|---|
| full kernel call, 1 → 16 threads, coplanar walls | 8.1–8.6× for bruteforce/penalty/hybrid; 1.00× for boundary-aware; hybrid +7 % over bruteforce |
| full kernel call, soup beyond margin (2.25 M pairs, 0 contacts) | 7.6–10.4×; hybrid **+57 %** over bruteforce — pure fallback toll |
| full kernel call, near-parallel stacks | 8.7–9.1×; hybrid +36 % over bruteforce |
| wrapper call (same path incl. contactpoint build), 16 threads | bruteforce 319, penalty 349, hybrid 343, hybrid-batch 345, boundary-aware 4347 ms (coplanar walls) |
| engine models, 36-box pile, 1 → 16 threads | 5.4–7.2× for triangle models; sphere 0.8× (driver-bound), convex 1.5× |
| hopper, 15 651 bodies, 1 → 16 threads | 1.96× ceiling — serial driver/broadphase dominates (Amdahl) |

Note the wrapper numbers are max-thread measurements (the wrappers
parallelize internally); the CSV now records `threads=16` for them. Two
harnesses report this path: `parallel_bench` §3 uses 5-rep averages (the
319/343 ms quoted here); the single-rep `all_solvers_bench` wrapper section
reads 330/382 ms for the same call — same code, more run-to-run noise.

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
- **Pair-level hybrid measurement added** (`hybrid-pair` rows in
  `all_solvers_bench`): quantifies the fallback toll without SIMD
  amortization, which the wrapper numbers had hidden.
- **Per-geometry kernel section** (`parallel_bench` §3 now runs coplanar
  walls, a beyond-margin random soup, and near-parallel stacks): isolates
  the fallback toll per regime and surfaces the distance-gate opportunity
  (soup: hybrid 95 vs bruteforce 60 ms at 16 threads, 0 contacts).

## 6. Roadmap (ordered by expected payoff)

1. **Broadphase for the triangle models** — kernels currently receive all
   A×B pairs; `TriBvh`/`ObstacleBvh`/Verlet grid already exist but only the
   `Convex` model uses them. Fewer pairs beats faster pairs, and it is the
   only fix for the hopper's 1.96× ceiling.
2. **Warm-started Newton** — seed iteration *t* from the previous step's
   barycentric coordinates (contacts persist); typically 2–3 iterations → 1.
3. **Distance-gate the fallback** — skip the exact rerun for pairs provably
   beyond the margin (conservative per-triangle vertex+edge bound). On the
   soup this alone takes hybrid from +57 % to ~40 % *below* bruteforce,
   with bit-identical output. Sound bound required: the block's failed-lane
   vertex distance is only an upper bound of the true closest distance.
4. **Vectorized bruteforce fallback** (`bfSolverBlock`) — hybrid's failed
   pairs currently rerun scalar `bfSolver` pair by pair.
5. **Single precision** — `iREAL` is double; float doubles the AVX2 lane
   count and halves memory traffic. Verify accuracy against bruteforce
   first.
6. **Parallelize the serial parts** — boundary-aware's exact coplanar solver
   (1.00×) and the Sphere driver pair-loop (loses speed at 16 threads).

Not worth more effort: more cap tuning, bruteforce SIMD lanes, hoisting the
coplanar check — all measured or bounded to noise by this campaign.

## 7. Naming (canonical set)

One canonical name per solver across CLI, enum, benchmarks and docs:
`sphere`, `bruteforce`, `penalty` (SIMD block + fallback; kernel variants
`penalty-scalar`/`penalty-block`), `penalty-boundary-aware`, `hybrid`,
`hybrid-pair` (pair-level hybrid decision cost), `hybrid-batch` (duplicate,
labelled as such in outputs), `convex`. Deprecated CLI aliases:
`hybridbatches`, `penaltyboundaryaware`.
