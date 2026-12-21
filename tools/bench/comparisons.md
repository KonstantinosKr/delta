# Benchmark comparison log

Machine: 16 cores, OpenMP on. Configs: Release, VTK/assimp disabled; SSE2 is
the default build (penalty block 2-wide), AVX2 is
`-DDELTA_ENABLE_AVX2=ON` (penalty block 4-wide, requires an AVX2 CPU).

## Solver-only comparison (1 thread, ns/pair)

`solver_bench` calls BF and Penalty directly on identical pair sets (no kernel
wrapper or contact construction). Penalty scalar = scalar `penaltySolver` per
pair; Penalty SSE2/AVX2 = `penaltySolverBlock`.

| workload | BF | Penalty scalar | Penalty SSE2 | Penalty AVX2 |
|---|---:|---:|---:|---:|
| coplanar 4050-tri walls (498k pairs) | 146-174 | 451-463 | 227 | 117 |
| random oriented pairs (200k) | 355-411 | 459-476 | 235 | 116 |
| parallel overlapping faces (200k) | 166-188 | 186-196 | 114 | 66 |

SIMD speedup over scalar Penalty: ~2.0x on SSE2 (2-wide), ~3.9x on AVX2
(4-wide). On AVX2 Penalty is faster than BF on all three workloads
(penalty/BF = 0.67x walls, 0.30x random pairs, 0.36x parallel faces).

### Newton-iteration histogram (Penalty, 8-iteration cap)

Parallel overlapping faces (certified path):
```text
  2 | ########################################  119521  59.76%
  3 | ###########################                80479  40.24%
>=4..8 |                                              0   0.00%
```
Coplanar walls and random oriented pairs (all pairs fail certificate):
```text
>=8 | ########################################  100.00%
```
Reducing the cap from 8 to 4 only speeded up already-failing pairs; certified
cases never exceed 3 iterations, and mismatches vs BF increased
(walls 162 -> 1090, random 185 -> 4280).

## `parallel_bench` — 36-box pile + floor (ms/step)

Pre-SIMD = original scalar penalty loops.

| model | build | 1T | 2T | 4T | 8T | 8T speedup |
|---|---|---:|---:|---:|---:|---:|
| Sphere | pre-SIMD | 0.30 | 0.26 | 0.26 | 0.28 | 1.10x |
| Sphere | SSE2 | 0.26 | 0.26 | 0.27 | 0.27 | 0.97x |
| Sphere | AVX2 | 0.27 | 0.27 | 0.26 | 0.32 | 0.82x |
| BruteForce | pre-SIMD | 15.41 | 9.08 | 4.89 | 3.16 | 4.87x |
| BruteForce | SSE2 | 15.91 | 9.32 | 5.18 | 3.15 | 5.04x |
| BruteForce | AVX2 | 15.80 | 9.84 | 5.13 | 3.50 | 4.52x |
| Penalty | pre-SIMD | 19.14 | 10.37 | 5.82 | 4.06 | 4.71x |
| Penalty | SSE2 | 10.81 | 6.15 | 3.52 | 2.47 | 4.38x |
| Penalty | AVX2 | 6.62 | 4.24 | 2.48 | 2.29 | 2.88x |
| HybridOnBatches | pre-SIMD | 32.57 | 17.29 | 9.53 | 6.03 | 5.40x |
| HybridOnBatches | SSE2 | 23.47 | 12.50 | 7.07 | 4.73 | 4.97x |
| HybridOnBatches | AVX2 | 19.84 | 11.26 | 6.27 | 3.84 | 5.16x |
| HybridOnTrianglePairs | pre-SIMD | 32.50 | 17.08 | 9.57 | 5.57 | 5.83x |
| HybridOnTrianglePairs | SSE2 | 23.48 | 12.76 | 6.98 | 4.65 | 5.05x |
| HybridOnTrianglePairs | AVX2 | 20.05 | 10.67 | 6.10 | 3.78 | 5.30x |

## `parallel_bench` — 4050-triangle walls kernel call (1 vs 8 threads)

| solver | build | 1T | 8T | speedup | contacts |
|---|---|---:|---:|---:|---:|
| bf | pre-SIMD | 2839.09 ms | 395.96 ms | 7.17x | 205194 |
| bf | SSE2 | 2831.05 ms | 448.96 ms | 6.31x | 205194 |
| bf | AVX2 | 2876.67 ms | 541.70 ms | 5.31x | 205194 |
| penalty | pre-SIMD | 7505.52 ms | 1071.35 ms | 7.01x | 210185 |
| penalty | SSE2 | 3800.63 ms | 655.28 ms | 5.80x | 210185 |
| penalty | AVX2 | 2016.64 ms | 372.94 ms | 5.41x | 210185 |
| hybrid | pre-SIMD | 10359.86 ms | 1706.33 ms | 6.07x | 205194 |
| hybrid | SSE2 | 6660.58 ms | 1059.65 ms | 6.29x | 205194 |
| hybrid | AVX2 | 4894.31 ms | 866.63 ms | 5.65x | 205194 |

## `parallel_bench` — hopper.mbfcp, 15651 bodies, Sphere (20 steps)

| build | 1T | 2T | 4T | 8T | 8T speedup |
|---|---:|---:|---:|---:|---:|
| pre-SIMD | 208.3 | 169.8 | 132.1 | 120.9 | 1.72x |
| SSE2 | 212.1 | 157.7 | 130.0 | 119.7 | 1.77x |
| AVX2 | 215.2 | 174.5 | 136.9 | 124.1 | 1.73x |

## Notes

- Penalty is slower than BF whenever its certificate fails (coplanar walls,
  boundary optima under the 1e-15 feasibility slack): SIMD runs all Newton
  iterations and Hybrid reruns BF for every failed pair. Where pairs converge
  in 2-3 iterations (parallel faces, random/interior pairs), Penalty wins.
- Default build is 2-wide SSE2 and portable. AVX2 is opt-in and 4-wide; it
  roughly doubles Penalty throughput again (and makes Penalty faster than BF
  even on the coplanar walls at 1 thread).
- Hybrid contacts always equal BF contacts (205194); standalone Penalty emits
  210185 on the walls because failed pairs keep their approximate point.
- Tests run after the SIMD changes: `delta_narrowphase_test`,
  `delta_parallel_test`, `delta_regression_test`,
  `delta_convex_narrowphase_test` all pass on SSE2 and the narrowphase test
  passes on AVX2.
- Reproduce both SSE2 and AVX2 runs:
  `tools/bench/run_all.sh` (historical logs were under `tools/bench/logs/`,
  override with `OUT=...`). Individually:
  `cmake --build build --target parallel_bench solver_bench`
  then `./builds/build_main/parallel_bench` / `./builds/build_main/solver_bench`.
  AVX2: configure with `-DDELTA_ENABLE_AVX2=ON` (requires AVX2 CPU).
