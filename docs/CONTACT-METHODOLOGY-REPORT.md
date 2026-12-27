# Contact-methodology branch report

Comparison: current `contact-methodology` working tree vs `origin/master`
(`8c6919e8`, 2026-12-24). This report itself is not included in the line counts
below.

## Summary

- **Scope:** 56 files changed, +11448 / -463 lines across contact laws,
  backends, core geometry/IO, apps, tests, build scripts and documentation.
- **Branch theme:** contact methodology phases 0–5, AMReX MPI multi-rank
  support, and an optional OpenMP-target GPU backend extended to convex GJK/EPA and triangle-soup contacts.
- **Verification:** `ctest` in `builds/build_main` passes **42/42** (AMReX MPI
  build; GPU off by default). The GPU ON build was validated earlier through
  the OpenMP host fallback path (`OMP_TARGET_OFFLOAD=disabled`); no physical
  GPU is available in this development container.

## Differences by area

| Area | Files | Added | Removed |
|---|---:|---:|---:|
| `src/dim3/contact` | 13 | 2141 | 209 |
| `src/dim3/backends/gpu` | 4 | 3600 | 0 |
| `src/dim3/backends/amrex` | 5 | 313 | 84 |
| `src/dim3/backends/serial` | 2 | 229 | 26 |
| `src/core, geometry, world` | 9 | 262 | 29 |
| `apps/dem3d` | 2 | 140 | 13 |
| `tests/` | 11 | 4038 | 4 |
| `docs/`, `README.md` | 8 | 579 | 85 |
| `CMakeLists.txt`, `tools/` | 2 | 146 | 13 |

### Contact laws and manifolds

- Multi-point contact manifolds in `src/dim3/contact/detection/manifold.*`:
  face/SAT clipping up to 4 points, convex support-face and mesh face clusters,
  local anchors, feature identity, stable reference-face selection, and
  per-point normal-force normalisation.
- Persistent per-pair contact cache in `src/dim3/contact/contact_cache.*`:
  canonical pair key with local indices for duplicate global IDs, feature key,
  tangential displacement in a contact tangent frame, Coulomb stick/slip and
  normal-force history. The serial `Engine` updates the cache serially before
  the parallel force pass so thread count does not change results.
- Physical calibration in `src/core/ContactParams.h`: Young's modulus ×
  characteristic size → normal stiffness, restitution ↔ damping ratio,
  static/dynamic/rolling friction, and shared explicit stability cap
  `dt <= fraction·sqrt(m_eff/k_n)` used by the serial `Engine` and chapter-7
  `DtController`.
- Full triangulated inertia tensors wired through `BodySpec`, `Object`,
  mesh loaders and mBFCp readers; spheres use the exact solid-sphere tensor.
  `BodySpec::angularImpulse()` now applies the inverse 3×3 tensor.
- Rolling friction for spheres, sphere-on-mesh anchor fixes, convex support-face
  winding fix, and `TriangleA/B` metadata on hybrid/mesh contacts.
- Sanitizer-driven fixes in contact scratch buffers, `Mesh` input bounds and
  hybrid SIMD tail padding.

### Serial engine

- Persistent contact-cache lifecycle (`beginStep`/`preparePair`/`finishStep`/
  `updateHistory`/`applyToActiveCollisions`), stability-cap application, and
  configured step-size reset each iteration.
- Partner snapshots now carry `localParticleIndex` so bodies sharing a global ID
  remain distinct.
- Triangle-index remapping after obstacle-BVH filtering preserves cached
  feature identity.

### AMReX backend

- Multi-rank Adaptive/Reluctant support: global body snapshot, ghost-filled
  partner views for cross-rank hierarchy pairs, unique global pair reporting,
  globally sorted `contactPairs`/`contactPairCount`, and rank-consistent
  `dynamicDt`.
- Fail-fast duplicate global-ID guard in `initFrom()`; AMReX keys lookups by
  global ID and requires unique IDs (serial/GPU support shared-ID seam pieces).
- Calibrated contact-stability inputs seeded into the chapter-7 controller.
- **Friction-law divergence made explicit:** AMReX has no persistent contact
  cache and still uses `LegacyVelocityDamping`. If
  `ContactParams::frictionLaw` is set to `PersistentTangentialSpring`, the engine
  now prints a one-time warning on rank 0 stating that AMReX uses the legacy law
  and serial/GPU friction will differ.

### GPU backend

- New optional `DELTA_ENABLE_GPU` / `DELTA_GPU_BACKEND=OPENMP` backend
  (`GpuDemEngine.*`, `GpuDemKernels.h`, `GpuContactKernels.h`): GPU-resident
  particle and mesh/hull geometry, device sphere/convex/triangle narrowphase
  via fixed-array GJK/EPA, fixed-size convex face manifolds, multi-contact
  persistent Coulomb friction history, full-tensor force/torque accumulation,
  integration/rotation update and boundary walls.
- `delta --backend gpu` supports `sphere`, `convex` and `bruteforce` collision
  models (mixed sphere/mesh scenes are rejected), plus `gpu_offload` and
  `gpu_cli_*` tests (sphere serial equivalence within `1e-9`, device GJK/EPA and
  triangle narrowphase, convex cube-face manifold parity, triangle-soup
  BruteForce dynamics, deterministic repeated runs, multi-step stability,
  legacy-law parity).
- Compiles OpenMP target regions for `nvptx-none`; runtime in this container
  uses the host fallback path.

### Apps, IO, build and tests

- `delta` gains `--backend gpu`; mBFCp surface blocks accept optional
  `STATIC_FRICTION`/`MU_S`, `DYNAMIC_FRICTION`/`MU_D`,
  `ROLLING_FRICTION`/`ROLLING` and `RESTITUTION` keys.
- CMake build options for AMReX MPI and GPU offload; `tools/build_amrex.sh`
  updated.
- New test executables: `contact_law_baseline`, `manifold` (7 cases),
  `persistent_contact` (5 cases), `calibration` (4 cases), `integrated_scene`,
  `dem_phase1_amrex_dupgid`, `gpu_offload`; expanded `convex_engine`,
  `dt_controller`, `dem_phase1_amrex` and `regression` coverage.
- Documentation updated: `README.md` build recipes/major updates,
  `docs/VERSIONS.md` (generated history), `docs/SPEC.md` contact laws and
  calibration, `docs/ARCHITECTURE.md` methodology/backends/tests,
  `docs/THESIS-MAPPING.md`, `docs/SOLVER-FINDINGS.md`, `docs/ROADMAP.md`,
  `docs/README.md`. Obsolete `TODO/TODO.md` was removed (master-side change)
  and its open items were merged into `docs/ROADMAP.md`.

## Compatibility and migration notes

- **Default friction law changed:** `ContactParams::frictionLaw` defaults to
  `PersistentTangentialSpring`. Callers wanting pre-Phase-2 friction must set
  `ContactLaw::LegacyVelocityDamping`. There is still no scenario key or CLI
  flag for selecting the law; AMReX always uses legacy friction and warns when
  persistent is configured.
- **AMReX requires unique global IDs:** duplicate IDs now abort with a
  diagnostic instead of silently collapsing bodies. Use the serial or GPU
  backend for shared-ID mesh/convex pieces.
- **Inertia is no longer scalar** for mesh bodies and `BodySpec::angularImpulse`;
  calls now use the full 3×3 tensor. Sphere bodies keep exact isotropic inertia.
- **Manifold normal forces are normalised by active point count**, so a flat
  N-point face contact has the same total stiffness as a single-point contact.
- **New contact params:** `tangentialStiffness`, `youngModulus`,
  `characteristicSize`, `restitution`, `staticFriction`, `dynamicFriction`,
  `rollingFriction`, `stabilityFraction`. Default sentinels preserve legacy
  coefficients unless a physical input is set.
- **GPU backend limits:** `sphere` model is sphere-sphere only; `convex` uses
  device GJK/EPA + face manifolds for convex meshes and triangle-soup GJK/EPA
  fallback otherwise; `bruteforce` uses triangle-soup GJK/EPA with per-pair
  coplanar face clustering/manifold clipping and an explicit fixed cap of 32
  contacts per pair. Mixed sphere/mesh
  scenes are rejected, mesh pairs sharing a nonzero global ID are skipped
  (serial seam guard), and oversized support/clip/EPA buffers fail closed.
  Broadphase is an explicit `O(N²)` pair scan; contacts have an initial
  `min(pairCount*32, max(1024, n*64))` capacity and grow automatically on
  overflow.

## Scenario comparison: current vs master

All seven `granulate_scenarios` scenarios were run with both the current
`contact-methodology` tree and an `origin/master` worktree
(`/workspace/delta-master`). Both were Release builds of the serial scenario
runner; the physics defaults and step counts match the runner defaults.
`hopper_sph10000` used `--frame-every 60` on both sides to limit CSV size; the
simulation still ran all 3,600 steps. Threads per branch were matched: 4 for
`floor1`/`diagonal2`/`hopper1`/`floor100`/`hopper100`, 6 for
`hopper_gran1000`, 12 for `hopper_sph10000`. Raw CSV/log outputs are in
`output/cm_runs/{current,master}/` (git-ignored).

| Scenario | Dynamic particles | Final contact pairs cur / master | Mean pos diff (m) | Max pos diff (m) | Mean speed diff (m/s) | Runtime cur / master (s) | Narrowphase cur / master (s) | Forces cur / master (s) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `floor1` | 1 | 1 / 1 | 0.0444 | 0.0444 | 0.1156 | 0.20 / 0.12 | 0.15 / 0.08 | 0.02 / 0.01 |
| `diagonal2` | 2 | 0 / 0 | 0.00372 | 0.00382 | 0.00413 | 0.07 / 0.07 | 0.02 / 0.01 | 0.01 / 0.01 |
| `hopper1` | 1 | 0 / 0 | 0.0449 | 0.0449 | 0.4379 | 0.05 / 0.05 | 0.01 / 0.01 | 0.01 / 0.01 |
| `floor100` | 100 | 201 / 170 | 0.0352 | 0.0917 | 0.101 | 52.90 / 28.82 | 45.35 / 25.76 | 5.61 / 1.20 |
| `hopper100` | 100 | 136 / 113 | 0.0203 | 0.1077 | 0.154 | 27.80 / 23.45 | 24.19 / 21.24 | 1.70 / 0.38 |
| `hopper_gran1000` | 1000 | 3054 / 3513 | 0.0767 | 0.376 | 0.147 | 271.80 / 152.26 | 213.90 / 134.89 | 46.61 / 5.98 |
| `hopper_sph10000` | 10000 | 41810 / 45861 | 0.0376 | 0.258 | 0.0254 | 275.15 / 98.05 | 175.03 / 55.45 | 53.66 / 7.02 |

Observations:

- **Every scenario diverges from master.** The change is not only in dense
  contact regions: single-granulate `floor1` and `hopper1` end up at different
  resting positions/speeds because the contact manifolds and persistent
  tangential history change how the grain settles/rolls. `floor1` current stays
  near the centre (`z=0.0009`) with speed `0.005`, while master drifts to
  `z=0.0443` with speed `0.121`; `hopper1` similarly differs in resting
  height/speed. `diagonal2` (zero friction) still differs by ~3.8 mm, but that
  scenario is the serial `HybridOnTrianglePairs` path and the branch also
  changed inertia tensors, so the delta is a combined branch effect (manifold,
  contact-geometry and inertia changes), not isolated to manifolds.
- **Contact-pair snapshots differ:** current resolves more pairs in the dense
  `floor100`/`hopper100` cases (201 vs 170, 136 vs 113) but fewer final pairs in
  the large hopper cases (`hopper_gran1000` 3054 vs 3513, `hopper_sph10000`
  41810 vs 45861), consistent with the changed contact response and settling
  state.
- **Cost is higher for contact-heavy scenes:** the current tree is ~1.1–2.8x
  slower overall. `narrowphase` increases where manifold construction runs
  (`floor100`, mesh contacts, and the sphere hopper path), and `forces` grows
  substantially where the serial persistent-history update runs over every
  cached contact each step (`floor100`, `hopper_gran1000`,
  `hopper_sph10000`). Small scenes (`floor1`, `hopper1`, `diagonal2`) have
  negligible runtime difference.

## Known gaps / risks

- AMReX still lacks persistent contact-cache and calibrated friction parity
  with the serial engine (now warned at startup).
- No scenario key/CLI flag selects `frictionLaw` or exposes all new calibration
  parameters.
- GPU backend has no physical-GPU hardware execution/timing validation; mesh
  obstacle parity, device-side contact compaction, cell-list/sort broadphase
  and larger-scale tuning remain open.
- Offline convex decomposition for concave STL is still blocked.
- The scenario set above was run current-vs-master; the full AVX2 benchmark
  campaign in `docs/SOLVER-FINDINGS.md` was not rerun in this container.

## Verification

```sh
cmake --build builds/build_main -j
(cd builds/build_main && ctest)
# 100% tests passed, 0 tests failed out of 42
```
