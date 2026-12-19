# TODO — narrowphase plan

Context: triangle-pair brute force is the exact oracle and stays as fallback. The
goal is to stop testing every triangle pair of every body pair.

## 1. Classify geometry once at load
- [ ] Detect/ensure convexity for each mesh (closed manifold, consistent winding,
      all vertices inside the hull).
- [ ] Store a support-capable representation: hull vertices, triangle adjacency,
      AABB, bounding sphere, cached convexity flag.
- [ ] Convex bodies: spheres, generated granulates/cubes, hopper wall pieces
      (`input/dim3/hopper.mbfcp` is 26 convex meshes).
- [ ] Non-convex or concave STL: do NOT run GJK on the whole mesh. Choose per
      asset: keep triangle-soup path, or convex-decompose at load.

## 2. Convex narrowphase: GJK + EPA/MPR
- [ ] Implement support-mapped GJK distance for separated pairs.
- [ ] On overlap, compute penetration normal/depth with EPA (or MPR) so the
      spring/dashpot force has a real direction and overlap.
- [ ] Handle touching/coplanar/degenerate simplices explicitly; keep brute
      force as oracle and fallback on non-certified cases.
- [ ] Wire as an optional `CollisionModel`/narrowphase path behind a flag first.

## 3. Non-convex narrowphase: prune, don't brute-force all pairs
- [ ] Build a per-body AABB BVH (or sphere tree) over triangles at load; refit
      per step. Traverse BVH–BVH and only run triangle–triangle tests at
      overlapping leaf pairs.
- [ ] Add cheap per-triangle AABB/sphere early-out before the 15-primitive test.
- [ ] Optional: offline convex decomposition (V-HACD-like); run GJK/EPA per
      convex piece pair. Guard against double-counted contacts at seams.
- [ ] Static obstacle BVH/grid for hopper/floor meshes; do not scan every wall
      triangle for every sphere.

## 4. Manifolds, caching, validation
- [ ] Multi-point contact manifold generation (face clipping / SAT feature
      clipping) for stable flat-face stacking; start with one deepest contact
      behind a flag until manifolds exist.
- [ ] Persistent contact cache/warm start across steps.
- [ ] Extend `tests/narrowphase_test.cpp`: convex GJK/EPA vs brute-force oracle,
      touching/parallel/coplanar/degenerate cases, convex decomposition seams,
      BVH no-false-negative checks, unequal/non-convex meshes.
- [ ] Benchmark: ms/step and candidate/tri-pair/contact counts for brute force,
      BVH triangle path, GJK/EPA (convex), and convex-decomposed path.

## Related single-machine performance backlog
- [ ] Broadphase: persistent Verlet neighbor lists + skin, spatial (Morton)
      sorting/cell lists, AABB sweep-and-prune for polydisperse bodies,
      parallel count-sort binning, static obstacle index, ellipsoidal stencil.
- [ ] Remove serial bottlenecks: parallel broadphase/merge/collision-map and
      AMReX `forcePassByPairs`/hierarchy build; deterministic reductions.
- [ ] SoA particle/vertex/support data, per-thread scratch, no heap allocations
      in inner loops, fuse pair evaluation and force accumulation.
- [ ] Batched SIMD narrowphase (Algorithm 7) with branchless lanes; AVX2/AVX-512
      or optional xsimd/ISPC target; verify bit-identical to scalar.
- [ ] Dynamic dt + subcycling (chapter 7): default adaptive/reluctant where safe.
- [ ] GPU offload on one workstation: GPU-resident particles, device broadphase +
      narrowphase + force reduction (AMReX GPU or custom); keep CPU integration
      fallback for small scenes/IO.
- [ ] Threading plumbing: affinity/pinning, NUMA first-touch, persistent thread
      pool, dynamic scheduling/tuned grains.
