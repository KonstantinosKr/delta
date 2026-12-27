# TODO

Status: the AMReX MPI backend build (`DELTA_USE_AMREX=ON`, AMReX 25.11 MPI,
OpenMP on) passes the full ctest suite, including np1/np2/np4 multi-rank tests.
The optional GPU ON build (`DELTA_ENABLE_GPU=ON`, `DELTA_GPU_BACKEND=OPENMP`,
`-fopenmp -foffload=nvptx-none`) also passes using the OpenMP host fallback path
(`OMP_TARGET_OFFLOAD=disabled`); no physical GPU is available in this dev
container, so offload-target compilation and host-fallback runtime are validated
but hardware execution/timing are not. Benchmarks were not run in this dev
container; speedup is unmeasured.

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
- Contact-law baseline and full triangulated inertia-tensor wiring on every
  body path (`contact_law_baseline`).
- Multi-point contact manifolds (face/SAT clipping to 4 points, convex
  support-face and mesh face clusters, local anchors/feature identity,
  normal-force normalisation; `manifold_*` ctests).
- Persistent per-pair contact cache with tangential spring and static/dynamic
  Coulomb stick/slip in the serial Engine, plus selectable legacy velocity
  damping (`persistent_*` ctests).
- Contact-law calibration (E/L→k_n, restitution↔damping, static/dynamic/rolling
  friction) and shared explicit `dt <= fraction·sqrt(m_eff/k_n)` cap in the
  serial Engine and chapter-7 `DtController` (`calibration_*` ctests).
- Seam double-contact guard for convex/mesh pieces sharing a nonzero global
  body ID (`convex_engine`).
- Phase 5 validation consolidation: new `integrated_scene` mixed-scene smoke
  test (calibrated params, persistent friction, convex manifolds, cube stack,
  falling sphere, 1-vs-N determinism), cache pair identity under shared global
  IDs (`persistent_shared_global_ids`) and chapter-7 stability-cap coverage
  (`dt_controller`, also built/run in the serial suite).
- AMReX multi-rank Adaptive/Reluctant support: global body snapshot and
  ghost-filled partner views for cross-rank hierarchy pairs, unique pair
  reporting, global sorted `contactPairs`/`contactPairCount`, and
  rank-consistent `dynamicDt`; covered at np1/np2/np4 by
  `dem_phase1_amrex_np*` (Regular/Adaptive/Reluctant pair equality with serial
  brute force, serial velocity parity, partition invariance, dynamicDt).
- C++/CLI UI workbench half (contract sections 1-4): version-1 scenario JSON
  loader/validator with sphere/mesh/STL/inline-mesh/lattice bodies, materials,
  contact params incl `frictionLaw`, recursive `--out`, frame-0/every-N/final
  VTU frames with physical PVD timesteps, summary JSON on success/failure,
  serial contact-log JSON and `supported:false` fallback for AMReX/GPU,
  `--convert-mbfcp` with inline CONVEXES mesh, `--input` for JSON/legacy
  `.mbfcp`, strict `delta`/`delta2d` flags with top-level try/catch,
  install rules + `CMakePresets.json`, and `scenario_io`/`contact_log`/`cli`
  ctests (optional `ui_api`/`ui_validation` registered when UI files exist).
- Sphere-only GPU offload backend (`src/dim3/backends/gpu/GpuDemEngine.*`,
  `GpuDemKernels.h`): `DELTA_ENABLE_GPU`/`DELTA_GPU_BACKEND=OPENMP` compile-time
  switch, GPU-resident particle state, device sphere broadphase/narrowphase,
  persistent Coulomb friction history, normal spring-dashpot force/torque
  accumulation, integration/position-orientation update and boundary walls;
  `delta --backend gpu` (sphere-only) and `gpu_offload` / `gpu_cli_*` ctests
  (serial equivalence within 1e-9 covering contacts, boundary walls, shared
  global IDs, legacy friction and dt cap; bit-identical repeated runs;
  multi-step stability; ON build compiles nvptx-none target regions and links
  through CMake's own `-fopenmp -foffload=nvptx-none`, and runs on
  `OMP_TARGET_OFFLOAD=disabled` host fallback).

## Open

### Correctness / thesis completeness
- [ ] Offline convex decomposition for concave STL — blocked in this
      environment: no reliable decomposition library/vendored dependency, and
      pieces sharing a body ID are not yet rigidly coupled in the solver.
      Keep the triangle-soup/BVH path for non-convex assets; exact blocker and
      validation/assemblage contract are documented in
      `docs/ARCHITECTURE.md` §5 ("Optional load-time convex decomposition").
- [ ] Chapter 3 hopper study: 1000 particles, 10–40 triangles, symmetry metrics
      `IEx/IEmass/Mx/Mm/Varx/Varm`.
- [ ] AMReX parity for the persistent contact cache/static friction (serial
      Engine only; AMReX parity tests pin the legacy law) — the DtController
      stability cap is seeded from ContactParams when dynamicDt is enabled.
- [ ] Optional GPU OpenMP-reduction mapping audit: `GpuDemEngine.cpp` uses
      `map(tofrom:)` on the two reduction variables (`dtBound`, `maxF`); the
      interaction of an explicitly mapped list item that is also a reduction
      variable is implementation-defined — rely on implicit mapping instead and
      verify on hardware.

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
- [ ] GPU hardware validation/benchmarking on a workstation with a physical
      NVIDIA GPU (current container only compiles the nvptx-none target and runs
      the host fallback). Also remaining GPU work: sphere-vs-mesh obstacle parity,
      device-side contact compaction instead of host prefix scan, cell-list/sort
      broadphase to replace the `O(N^2)` device scan and `n*64` contact capacity,
      and larger-scale tuning.
- [ ] Threading plumbing: affinity/pinning, NUMA first-touch, persistent thread
      pool, tuned grains.
- [ ] Run `tools/bench/run_all.sh` on a benchmark machine, record results, and
      add a CI benchmark gate.
