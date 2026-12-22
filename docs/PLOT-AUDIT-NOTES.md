# Benchmark plot audit notes (for the next compute-node run)

Branch purpose: record the review of the committed benchmark plots/README so the
next benchmark run on a compute node can regenerate a correct, complete set.
No plots were regenerated in this branch because `tools/bench/results/` is
git-ignored and was not present.

**Note (2026-12-22):** all numbers below predate the AABB gate added to the
bruteforce wrapper and hybrid's fallback that day; they are superseded by
`docs/SOLVER-FINDINGS.md` and run `tools/bench/results/20261222-095004/`.

## What is already correct (run 20261221-162707)

- `docs/benchmarks/pair_solvers.png`: bar values match the findings table:
  144/81/20/261, 356/492/130/899, 162/231/93/301 ns/pair.
- `docs/benchmarks/scalar_vs_simd.png`: left panel now shows all four pair
  solvers per geometry; right panel has all five kernel entries (1T vs maxT).
- `docs/benchmarks/wrapper_calls.png`: expected bars (~350/372/4400/354 ms).
- `docs/benchmarks/kernel_speedup.png`: bf/penalty/hybrid ~8x,
  penalty-boundary-aware ~1x.
- `docs/benchmarks/hopper.png` and `thread_scaling.png`: expected models
  present.

## Issues to fix before regenerating/claiming a full comparison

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

## Compute-node checklist

1. Run `tools/bench/run_all.sh` on the compute node with the intended thread
   list (and `RUN_SSE2=0` for the AVX2-only report, or decide to include SSE2).
2. Fix the script issues above, then run
   `python3 tools/bench/make_report.py tools/bench/results/<new-run>`.
3. Copy regenerated relevant PNGs to `docs/benchmarks/` and update README /
   `docs/SOLVER-FINDINGS.md` / full-documentation numbers from the same run.
4. Verify the final plots include: all pair solvers (including hybrid signal),
   wrapper comparison with thread count, convex plot, full engine-model thread
   scaling, and fallback/contact annotations.
