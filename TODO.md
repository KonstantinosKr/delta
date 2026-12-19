# TODO

Status: **15/15 ctest pass** on the serial build (`DELTA_USE_AMREX=OFF`, OpenMP
on). Benchmarks were not run in this dev container; speedup is unmeasured.

## Implemented (kept for reference, not active work)

- Convexity classification, support mapping, GJK distance and EPA penetration
  (`convexity.*`, `convex_narrowphase.*`).
- Engine `CollisionModel::Convex` path with cached hull support sets, convex/
  non-convex/mixed pairs and `--collision-model`.
- Non-convex pruning via per-body `TriBvh` + epsilon-margin candidate queries;
  static `ObstacleBvh` for wall contacts.
- Persistent Verlet candidate cache with skin, flat hash/counting-sort bins,
  forward half-stencil, cached obstacle pairing; broadphase rebuild counter.
- Narrowphase: scale-relative degeneracy guard, per-pair brute-force fallback,
  bit-exact hybrid/bf tests, scratch-buffer reuse, GCC SIMD declarations.
- Engine wall resting-contact threshold and per-axis gravity rest speed.
- `tests/narrowphase_test.cpp`, `tests/broadphase_test.cpp`, `tests/bvh_test.cpp`,
  `tests/convex_narrowphase_test.cpp`, `tests/convex_engine_test.cpp`, and
  baseline test fixes (`dem_phase0`, `dem2d_viz`, `regression`).
- TBB and dead ISPC prototype code/text removed.

## Open

### Correctness / thesis completeness
- [ ] Multi-point contact manifolds (face/SAT clipping) for flat-face stacking;
      current models emit one contact per pair.
- [ ] Persistent contact cache / warm start across steps.
- [ ] Offline convex decomposition for concave STL; keep triangle-soup/BVH path
      for non-convex assets and guard seam double contacts.
- [ ] Full inertia tensor from triangulated geometry (current BodySpec/scalar
      approximation remains on some paths).
- [ ] Chapter 3 hopper study: 1000 particles, 10–40 triangles, symmetry metrics
      `IEx/IEmass/Mx/Mm/Varx/Varm`.
- [ ] Remove or repair dead `src/dim3/contact/detection/gjk.cpp` (`delete` vs
      `new[]` UB; superseded by `convex_narrowphase`).
- [ ] AMReX multi-rank adaptive/reluctant ghost exchange and cross-rank
      hierarchy pairs.

### Performance (single machine)
- [ ] Offline/scheduled SIMD batching for Algorithm 7 hybrid/penalty lanes
      (AVX2/AVX-512 or optional xsimd); verify bit-identical to scalar.
- [ ] Broader SoA particle geometry and fused pair-eval + force accumulation
      (scratch reuse is done; particle records are still AoS).
- [ ] Broadphase: Morton/spatial sort, AABB sweep-and-prune for polydisperse
      bodies, ellipsoidal stencil.
- [ ] Remaining serial bottlenecks: collision-map merge / `addCollision`,
      AMReX `forcePassByPairs`/hierarchy build, deterministic reductions.
- [ ] Dynamic dt + subcycling (chapter 7) enabled by default where safe.
- [ ] GPU offload on one workstation (GPU-resident particles, device broadphase
      + narrowphase + force reduction).
- [ ] Threading plumbing: affinity/pinning, NUMA first-touch, persistent thread
      pool, tuned grains.
- [ ] Repair `tools/bench/verify.sh` / benchmark gate, measure ms/step on a
      benchmark machine, and regenerate results tables.
