# Solver findings (December 2026 benchmark campaign)

**How to read this document.** Section 1 tells the story in plain language:
what the solvers do, where each wins, and why. Sections 2–5 carry the numbers
behind each claim, in the same order (per-pair → wrapper → threads →
experiments). Section 7 is the actionable roadmap. If you read only one
section, read section 1; if you doubt a claim, follow its pointer to the
table that supports it.

**Runs.** Campaigns of 2026-12-21 via `tools/bench/run_all.sh`: baseline
`20261221-103854`, cap-4 experiment `20261221-132550`, final
consistent-naming rerun `20261221-162707` (numbers below are from that run
unless noted). Machine: 16 CPUs, SSE2 + AVX2 Release builds, commit
`fc30131`. Raw logs, CSVs, plots and the PDF report live in
`tools/bench/results/<run>/` (`report.pdf` combines setup diagrams and
plots; regenerate with `tools/bench/make_report.py`).

**Glossary.** *Pair* = two triangles (or bodies) that might touch.
*Newton iteration* = one step of the iterative closest-point solve in the
penalty method (4x4 linear system per iteration). *SIMD lanes* = pairs
processed simultaneously by one vector instruction (2 on SSE2, 4 on AVX2).
*Coplanar* = both triangles lie in the same plane — the degenerate case
where Newton does not converge. *Fallback* = rerunning bruteforce for pairs
the penalty solver gave up on. *Wrapper* = the full narrowphase call
(pairs → contact points → hardened normals → filtering).*

## 1. What we measured, and the story

Three solver-level workloads isolate three regimes, plus two engine scenes
for the whole-system picture:

| workload | geometry | what it isolates |
|---|---|---|
| Coplanar walls | two 45x45 grids (4050 tris each) **in the same plane**, shifted 1.5 mm laterally — *not* two parallel planes | the degenerate case: penalty Newton hits the iteration cap on 100 % of pairs; measures coplanar pre-check and fallback cost |
| Random oriented pairs | 200 A x 1000 B (~200 k pairs), random positions/orientations | general triangle-triangle cost, bruteforce-agreement, fallback rates |
| Parallel overlap | 1 A x 200 k B aligned in projection, z gap 0.5–3.5 mm | converging path: Newton needs 2–3 iterations, 0 fallbacks, exact bruteforce agreement |
| Convex cubes | 200 cube pairs, gap −4..+4 mm, 100 reps | GJK/EPA per-pair cost |
| 36-box pile / hopper | engine scenes, 10/20 steps, 1–16 threads | driver vs kernel parallel scaling |

The story in three sentences: **on easy (converging) pairs the SIMD penalty
block is the fastest thing we have** (2–5× over bruteforce); **on degenerate
(coplanar) pairs penalty degenerates into bruteforce plus a small pre-check
toll**, because every pair fails Newton and falls back; **and at the engine
level the serial driver/broadphase, not the solvers, is what limits
throughput** — the hopper gains only 1.8× from 16 threads while the same
kernels scale 8–9× when called directly. Everything else in this document
quantifies those three sentences.

## 2. Per-pair results (1 thread, ns/pair)

| workload | bruteforce | penalty-scalar | penalty-block | penalty-boundary-aware |
|---|---|---|---|---|
| coplanar walls (sse2) | 178 | 91 | 32 | 295 |
| coplanar walls (avx2) | 147 | 82 | **21** | 259 |
| random oriented (avx2) | 364 | 496 | **131** | 908 |
| parallel overlap (avx2) | 161 | 224 | **84** | 300 |

Key reading of the coplanar row: penalty-block "wins" there because the
coplanar pre-check (a few SIMD dot products) *exits* instead of solving —
every pair is flagged `failed` and the callers rerun ``bfSolver` (bruteforce kernel)`. The 21 ns is
a cheap refusal, not a fast contact answer; wrapper-level penalty ends at
bf-cost + pre-check (344 vs 320 ms).

## 3. Solver verdicts

- **`bruteforce`** — the fastest *accurate* model on degenerate-heavy workloads
  (walls, pile) at 16 threads: kernel 8.5× scaling, ~330 ms/call walls,
  ~2.7 ms/step pile (AVX2). Does not benefit from SIMD lanes (0.86–0.93×,
  branch-heavy closed-form evaluations), but scales fine over threads.
- **`penalty` (block)** — 3–4× over scalar penalty everywhere; 2–5× faster
  than bf on *converging* workloads (random pairs 131 vs 364 ns). AVX2 doubles
  its lanes (128→80 ns random). On coplanar geometry it degenerates to
  pre-check + bf fallback. Plain penalty without the fallback is unsafe:
  −62 % contacts on walls.
- **`penalty-boundary-aware`** — accuracy oracle: bf-level agreement, 0
  certified mismatches on all workloads. ~1.7–2.4× bf per pair, ~12× per
  wrapper call (4.4 s vs ~0.34 s), and does not parallelize (1.01×). Reference
  tool, not a production path.
- **`hybrid` (triangle-pairs fallback)** — bruteforce-accuracy at ≈bf-cost
  (wrapper ≈bf-cost (343 vs 339 ms at cap 4)), bit-identical to brute force
  by test contract. An insurance policy: never much slower than bf, sometimes
  much faster (converging meshes). With the Newton cap at 4 the toll shrank
  from 362→343 ms; SSE2 hybrid remains noisier (469/571 vs bruteforce 369).
- **`hybridWithPerBatchFallBack` is a duplicate** of
  `hybridWithPerTriangleFallBack` — the source diff is cosmetic only and
  benchmarks agree (identical contacts, timings within noise). Recorded in
  `docs/ARCHITECTURE.md`; remove or actually differentiate.
- **`Convex` (GJK/EPA)** — 1.26 µs/pair; by far the fastest engine model on
  the pile (0.9 ms/step) but scaling saturates at ~1.7× (per-pair serial work).

## 4. Parallelism picture

| level | result |
|---|---|
| kernel call, 1→16 threads | 8–9× for bf/penalty/hybrid; 1.01× for boundary-aware |
| engine models, 36-box pile | 5.3–7.1× for triangle models; Sphere driver-bound (can *lose* speed at 16 T) |
| hopper, 15 651 bodies | 1.8× ceiling — serial driver/broadphase dominates (Amdahl) |

## 5. Experiments performed

- **Newton cap 8 → 4 for hybrid** (this change is in the tree:
  `penaltySolverBlock` takes `maxNewtonIterations`; hybrid passes 4).
  Effect: toll reduction on walls (wrapper 362→343 ms AVX2), pile 1T
  20.7→17.6 ms; pairs that would converge at 5–8 iterations now take the
  exact bf path. Marginal but positive; AVX2 clean, SSE2 hybrid noisy.
- **Coplanar-check hoisting** (analysed, not implemented): the per-pair
  coplanarity test must be paid wherever it sits and is already SIMD-amortized
  inside the block; expected gain ≤ ~7 % on the wall workload only, within
  noise. Not worth restructuring for.

## 6. Roadmap (ordered by expected payoff)

1. **Broadphase for the triangle models** — kernels currently receive all
   A×B pairs; `TriBvh`/`ObstacleBvh`/Verlet grid already exist but only the
   `Convex` model uses them. Fewer pairs beats faster pairs, and it is the
   only fix for the hopper's 1.8× ceiling.
2. **Warm-started Newton** — seed iteration *t* from the previous step's
   barycentric coordinates (contacts persist); typically 2–3 iterations → 1.
3. **Vectorized bf fallback** (``bfSolver` (bruteforce kernel)Block`) — hybrid's failed pairs
   currently rerun scalar ``bfSolver` (bruteforce kernel)` pair by pair.
4. **Single precision** — `iREAL` is double; float doubles the AVX2 lane
   count and halves memory traffic. Verify accuracy against bf first.
5. **Parallelize the serial parts** — boundary-aware's exact coplanar solver
   (1.01×) and the Sphere driver pair-loop (loses speed at 16 threads).

Not worth more effort: more cap tuning, bf SIMD lanes, hoisting the coplanar
check — all measured or bounded to noise by this campaign.
