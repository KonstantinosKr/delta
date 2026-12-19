# Thesis match + performance plan (status)

This started as the ordered plan after the P0 review passes. Most of P0 and
the first implementation wave are done; the live open list is `TODO.md`.

## Done

- **P0 baseline/docs**: `SPEC.md`, `THESIS-MAPPING.md`, `README.md`, `ROADMAP.md`
  and `RESULTS.md` reconciled with the current tree; stale TBB/ISPC prototypes
  removed; build fixed under GCC with OpenMP.
- **Narrowphase**: hybrid A-bounds, Algorithm 5 tuning/certification,
  per-pair brute-force fallback, bit-exact hybrid/bf tests, normalized
  scale-relative degeneracy guard (`sin²θ <= 1e-24`), shared `hardenNormal`,
  thread-local scratch reuse, GCC `declare simd` declarations.
- **Physics/integration**: relative-velocity friction with Coulomb cap and
  torque, clamped nonnegative normal force, infinite-mass obstacles, safe
  inverse inertia, energy formulas, SO(3) renormalisation, AABB walls with
  gravity-loaded resting threshold (per-axis gravity threshold).
- **Broadphase**: persistent Verlet candidate cache with skin, flat
  open-addressed cell hash + counting-sort bins, forward half-stencil,
  deterministic OpenMP binning, cached obstacle pairing, rebuild counter.
- **Convex/BVH**: convexity classification, support mapping, GJK + EPA,
  `TriBvh` + `ObstacleBvh`, `CollisionModel::Convex` Engine path with cached
  hull support sets, non-convex triangle-pair pruning, lazy obstacle index,
  CLI `--collision-model`, engine-level tests.
- **Grid/dt (AMReX)**: hierarchy constructed once, half-stencil/stats,
  `minCellEdge`, seed-once `DtController`, `dtMin=1e-4`, dt-source gated to
  adaptive/reluctant.
- **Tests**: 15/15 serial ctest pass including new narrowphase, broadphase,
  bvh, convex_narrowphase, convex_engine suites.

## Open (P1/P2)

1. **SIMD batching** (thesis 5.6/5.8, Algorithm 7): explicit batch lanes over
   SoA pairs, AVX2/AVX-512 or optional xsimd; verify bit-identical to scalar and
   benchmark.
2. **Broadphase/cross-rank**: Morton sorting, AABB sweep-and-prune for
   polydisperse bodies, ellipsoidal stencil; AMReX multi-rank ghost exchange and
   multi-level hierarchy pairs.
3. **Adaptive dt**: benchmark chapter-7 controller on 7.3/hopper; make
   `--dt-source grid` default where safe once verified.
4. **Benchmark gate**: repair `tools/bench/verify.sh`, generate reproducible
   ms/step/contact/fallback tables, gate CI.
5. **Manifolds / persistent contacts**: multi-point contact manifold clipping,
   warm-start contact cache; one contact per pair remains.
6. **Other thesis gaps**: full inertia tensor from mesh on all paths, offline
   convex decomposition for concave STL seams, chapter 3 hopper study + symmetry
   metrics, manycore producer–consumer/GPU, removal/repair of dead `gjk.cpp`.

## Ordering

Done: P0 correctness + docs, narrowphase semantics, physics, broadphase cache,
convex/BVH integration. Next: measure on a benchmark machine → SIMD/batching →
remaining serial bottlenecks / multi-rank AMReX → manifolds/persistent contacts →
thesis studies and GPU.
