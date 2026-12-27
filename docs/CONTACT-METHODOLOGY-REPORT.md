# Contact-methodology branch report

Comparison: current `contact-methodology` working tree vs `origin/master`
(`8c6919e8`, 2026-12-24). This report itself is not included in the line counts
below.

## Summary

- **Scope:** 55 files changed, +8772 / -461 lines across contact laws,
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
| `src/dim3/backends/gpu` | 3 | 1386 | 0 |
| `src/dim3/backends/amrex` | 5 | 313 | 84 |
| `src/dim3/backends/serial` | 2 | 229 | 26 |
| `src/core, geometry, world` | 9 | 262 | 29 |
| `apps/dem3d` | 2 | 118 | 11 |
| `tests/` | 11 | 3639 | 4 |
| `docs/`, `README.md` | 8 | 544 | 85 |
| `CMakeLists.txt`, `tools/` | 2 | 140 | 13 |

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
  fallback otherwise; `bruteforce` uses triangle-soup GJK/EPA (max 8 contacts
  per pair). Mixed sphere/mesh scenes are rejected. Broadphase is an explicit
  `O(N²)` pair scan and contact capacity is `min(pairCount*8, max(1024, n*64))`
  with overflow throwing.

## Known gaps / risks

- AMReX still lacks persistent contact-cache and calibrated friction parity
  with the serial engine (now warned at startup).
- No scenario key/CLI flag selects `frictionLaw` or exposes all new calibration
  parameters.
- GPU backend has no physical-GPU hardware execution/timing validation; mesh
  obstacle parity, device-side contact compaction, cell-list/sort broadphase
  and larger-scale tuning remain open.
- Offline convex decomposition for concave STL is still blocked.
- Benchmarks were not rerun in this container; performance claims rely on the
  previous AVX2 campaign in `docs/SOLVER-FINDINGS.md`.

## Verification

```sh
cmake --build builds/build_main -j
(cd builds/build_main && ctest)
# 100% tests passed, 0 tests failed out of 42
```
