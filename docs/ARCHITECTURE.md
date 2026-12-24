# Code architecture — how Delta works

Delta is a discrete-element (DEM) rigid-body code with two solvers:

- **3D** (`delta3d_core`): spheres and triangulated bodies, serial and AMReX
  backends. This is the main solver.
- **2D** (`delta2d_core`): circles and triangles with a scalar-angle/SAT core.

Contacts are soft: bodies are detected with tolerance `epsilon`, and overlap
depth drives a linear spring–dashpot normal law plus Coulomb-limited friction.
The build currently passes **16/16 serial ctest** (`DELTA_USE_AMREX=OFF`, OpenMP
enabled), or **18/18 with AMReX** (`grid_modes`, `dt_controller`). Current
benchmark results are in `docs/SOLVER-FINDINGS.md`; see `docs/ROADMAP.md` for
open work.

---

## 1. Quick start

```sh
cmake -S . -B builds/build_main -DCMAKE_BUILD_TYPE=Release
cmake --build builds/build_main -j
(cd builds/build_main && ctest --output-on-failure)

# Serial 3D app (default: hopper.mbfcp if present, otherwise 10^3 sphere pile)
./builds/build_main/delta --help
./builds/build_main/delta --scenario diagonal --collision-model convex
./builds/build_main/delta --backend amrex --mode adaptive --dt-source grid

# 2D app
./builds/build_main/delta2d --help
```

CMake options:

| Option | Default | Meaning |
|---|---|---|
| `DELTA_ENABLE_OPENMP` | ON | OpenMP pair/particle/kernel loops and `omp simd` |
| `DELTA_USE_AMREX` | ON when AMReX is found | build AMReX backend + grid/DT tests |
| `DELTA_BUILD_AMREX_CONTACT` | OFF | opt-in `tests/thesis/` reference suites |

VTK and assimp are optional. Without VTK only the built-in ASCII `.vtu`
emitter is built; without assimp the native STL reader handles meshes.

---

## 2. Repository layout

```
src/core/                 shared types and IO plumbing
  algo.h                  iREAL, small math/macros (DOT, INVERT, ...)
  ContactParams.h         global spring/dashpot/friction parameters
  BodySpec.h              validated named body builder -> Object
  State.{h,cpp}           iteration counter, dt, comparison/collision stats
  Parallel.h              OpenMP/SIMD macros + fork/join grain thresholds
  data/ParticleRecord.*   runtime body (state, geometry SoA, mass, inertia)
  data/Structure.*        owns ParticleRecord vector
  data/Meta.h             CollisionModel, Plot enums, Simulation meta
  io/read.*               native STL + `.mbfcp` readers
  io/FrameStaging.*       validation + .vtu/.pvd ASCII and VTK emitters

src/dim2/                 plane DEM solver
  Vec2.h, Dem2D.{h,cpp}   particles, contact routines, Engine2D
  Dem2DWrite.{h,cpp}      VTU writer wrapper

src/dim3/
  contact/
    contactpoint.{h,cpp}  contact representation and normal conventions
    filter.{h,cpp}        legacy contact filter helpers
    forces/forces.*       spring/dashpot, friction, contact torque
    detection/
      sphere.*            sphere-sphere and sphere-barrier kernels
      bf.*                brute-force triangle-triangle distance (15 primitives)
      penalty.*           Algorithm 5 penalty triangle distance
      hybrid.*            penalty with per-pair brute-force fallback
      hardennormal.h      shared degenerate-contact normal hardening
      point.* box.* gjk.* tune.*  legacy/local helpers
      convexity.*         load-time convex mesh classification + hull vertices
      convex_narrowphase.* support mapping, GJK distance, EPA penetration
      tri_bvh.*           triangle AABB BVH + BVH-vs-BVH pair traversal
      obstacle_bvh.*      static index over many obstacle/wall meshes
  geometry/
    structure/Mesh.* Triangle.*   triangulated mesh representation
    operators/             mesh/triangle/vertex/physics helpers
      physics.*            signed volume, mass, inertia, inverse inertia
    hull/granulate.* hullcube.*  procedural convex meshes
    mesh/hopper.* cube.* surface.*  mesh constructors
    material.*             material enum + density map
  dynamics/
    dynamics.{h,cpp}       rotation update (exponential map + SO(3) renormalise)
    properties.{h,cpp}     kinetic/rotational energy helpers
  world/
    World.*                world/collision container + boundary
    structure/Object.*     body definition (mesh/sphere, mass/inertia/state)
    scenario/scenarios.*   named scenarios (hopper, two-particle diagonal, ...)
    scenario/configuration.* lattice/layout + mass/radius generation
  io/write.{h,cpp}         FrameStaging bridge for 3D frames
  backends/
    serial/Engine.*        serial reference engine (OpenMP-driven)
    amrex/                 AMReX particle backend
      DemAmrexEngine.*     particle container, neighbor-list/hierarchy passes
      DemParticleContainer.h  SoA AMReX particle type
      GridHierarchy.*      thesis grid morphologies, candidate pairs, stats
      DtController.*       chapter-7 dynamic time step

apps/dem3d/               `delta` CLI (serial or amrex via Backend adapter)
apps/dem2d/               `delta2d` CLI
tests/                    16 ctest executables serial (18 with AMReX; see §11)
tests/thesis/             opt-in thesis reference implementation (not linked)
tools/                    build_amrex.sh, bench/, report/
input/dim3/               hopper.mbfcp and STL assets
docs/                     SPEC, architecture, thesis mapping, plans, reports
```

---

## 3. End-to-end 3D flow

```
scenario / mbfcp / STL
        │
        ▼
Object (world::structure) ──► ParticleRecord (core::data)
        │                          │
        │                          ▼
        │                      Structure (owns records)
        │                          │
        ├─ Engine meta ────────────► Engine (serial)  or  DemAmrexEngine
        │                          │
        │                          ▼
        │               contactDetection()
        │                 ├─ broadphase → candidate pairs
        │                 └─ narrowphase (per candidate) → contactpoints
        │                          │
        │                          ▼
        │                deriveForces() → integrate velocities/rotation
        │                          │
        │                          ▼
        │                updatePosition() (+ gravity, walls, vertices)
        │                          │
        │                          ▼
        │                State update, optional VTU/PVD output
```

### Simulation step (`Engine::iterate`, serial)

1. `plot()` may write a VTU frame (`FrameStaging`).
2. If `meta.resolveContacts`:
   - `contactDetection()`:
     - broadphase candidate cache → candidate pairs;
     - `evaluateCandidates()` runs narrowphase in parallel over pairs,
       writing per-candidate result slots, then replays them serially through
       `addCollision()` so contact insertion order is deterministic.
   - `deriveForces()`:
     - parallel over particles; each particle evaluates its stored contact
       points with `getContactsForces()` and updates velocity/angular velocity;
     - updates `_maxForceMagnitude`.
   - Contact lists are flat `vector<vector<Collisions>>` indexed by local
     particle index (no per-step map); alternating active/next buffers keep
     their inner vector capacity. Candidate/resolved scratch vectors are reused
     across steps while preserving replay order.
3. `updatePosition()`:
   - gravity, semi-implicit position update, AABB walls, rotation matrix update,
     mesh vertex transform;
   - updates `State`.
4. `_state.update()` increments step and reports counters.

For a kinematic-only run set `Simulation::resolveContacts = false`: detection and
forces are skipped, only gravity/walls/integration run.

---

## 4. Bodies, material, and geometry

### `Object` → `ParticleRecord`

`world::structure::Object` is the user-side body: sphere radius or mesh pointer,
centre, material, obstacle/friction/convex flags, epsilon, velocities. It stores
mass/inertia/inverse (set by `BodySpec` or loaders).

`ParticleRecord` is the runtime body:
- position `_centre`, centre of mass `_centreOfMass`/`_refCentreOfMass`,
  orientation `_orientation[9]` (column-major 3×3), linear/angular/ref angular
  velocities;
- mesh geometry in SoA vectors `_xCoordinates/_yCoordinates/_zCoordinates`
  (3·numTriangles points, triangle order) plus `_ref*` body-frame copies;
- mass, radius, diameter, halo diameter, epsilon, inertia 3×3, inverse 3×3,
  bounding box, material, flags.

`Sphere` shapes keep empty mesh arrays; collision model `Sphere` uses the
radius/diameter fields directly.

### Units and reach

- `radius` / `getRad()` is the geometry bounding radius.
- `diameter` is `2·radius`.
- `epsilon` is the contact tolerance (separate per body).
- `haloDiameter = (diameter + 2·epsilon) · 1.1`.
- In narrowphase, a pair is accepted when surface gap `<= epsilonA + epsilonB`.
- Broadphase reach uses the halo diameters; the serial Verlet cache adds
  `skin = 0.25 · mean(haloDiameter)`.

### `BodySpec`

Typed builder that avoids positional/boolean argument mistakes:
`BodySpec::sphere(...)`, `BodySpec::mesh(path, centre, size)` (scales the STL to
bounding diagonal `size`), `BodySpec::withMesh(...)`; chainable setters
(`density`, `obstacle`, `frictionless`, `concave`, `epsilon`, `velocity`,
`angularVelocity`, `impulse`), then `.build()` returns an `Object`.

### Mesh operations and inertia

`Mesh` stores vertices/triangles and computes:
- `computeMass(material)` and `computeInertia(...)` via simplex integration in
  `geometry/operators/physics.cpp` (density `rho`; negative signed volume is
  normalised by flipping the integrals; zero-volume/flat shells get zero mass
  and inertia).
- `computeInverseInertia(...)`: singular tensor (`det == 0`) becomes zero
  inverse; obstacles get zero inverse.
- `scaleXYZ(s)` scales about the mesh centroid in place (`v → s(v−c)+c`) so the
  centroid is invariant.
- boundary getters compute/compute-on-demand min/max vertices (initialised
  fields, no uninitialised reads).

`BodySpec::mass()`/`inertia()` and runtime `ParticleRecord` both read the mesh
integrals (density rescaled by `BodySpec`); sphere bodies use solid-sphere
`ρ·4/3πr³` and `2/5 m r²`.

### Scenarios and lattice configuration

`world/scenario/scenarios.cpp` has named scenarios, including
`twoParticlesCrashDiagonal` (thesis 7.3 setup: centres `(0.2,0.2,0.2)` and
`(0.8,0.8,0.8)`, diagonal ±0.1 velocities, diameters 0.02/0.2).

`world/scenario/configuration.cpp` builds lattice grids and computes
sphere/mesh radii/masses so total mass matches the requested value; validates
lattice spacing, positive finite mass/radius, and rejects initial overlap.
The legacy helicopter/turbine/kaikoura/hopper scenarios and their STL assets
were removed; only the two-particle crash scenarios and the `hopper.mbfcp`
scenario remain. The app's default scenario loads `input/dim3/hopper.mbfcp` if present.

---

## 5. Collision models

`Meta::CollisionModel` selects the narrowphase:

| Model | Kernel | Notes |
|---|---|---|
| `Sphere` | `sphere()`, `sphereWithBarrierAB/BA` | analytic sphere-sphere / sphere-triangle; default in app |
| `BruteForce` | `bf()` | 6 point-to-triangle + 9 segment-to-segment evaluations per triangle pair |
| `Penalty` | `penalty()` | Algorithm 5 Newton penalty solver (SIMD block); **no fallback** — pairs where Newton fails (coplanar/degenerate) emit no contact; the exact fallback is hybrid's contract |
| `PenaltyBoundaryAware` | `penalty_boundary_aware.*` | separate model: interior penalty only when certified/interior; otherwise exact 6 vertex-face + 9 edge-edge + 2D coplanar/parallel-face solver |
| `HybridOnTrianglePairs` | `hybridWithPerTriangleFallBack()` | penalty first, per failing triangle pair falls back to `bfSolver`; AABB gate hoisted *before* the penalty-block attempt (sound lower-bound gate, results bit-identical to brute force) |
| `Hybrid2d` | `hybrid2dWithPerTriangleFallBack()` | same as `HybridOnTrianglePairs` with the hoisted gate, but coplanar/parallel failed pairs are solved by the 4-lane SIMD 2D projection solver (`coplanarParallelSolverBlock()` in `penalty_boundary_aware.*`) instead of scalar `bfSolver` — fastest exact model on the sparse kernels, not bit-identical on those pairs (FP-tolerance agreement); non-coplanar pairs stay bit-identical |
| `HybridOnBatches` | `hybridWithPerBatchFallBack()` | legacy duplicate of `HybridOnTrianglePairs`; same penalty+fallback algorithm but keeps the AABB gate after the penalty block (see “Hybrid duplicates” below) |
| `Convex` | `convex_narrowphase.*`, `TriBvh`, `ObstacleBvh` | new convex/non-convex path (see below) |
| `none` | none | no contacts |
| `PenaltyStat`, `Hybrid*Stat`, `GJK` | legacy/unwired in serial switch; report unsupported | listed in `Meta.h` for reference software |

### Hybrid kernel scratch and input prechecks

`hybridImpl` reuses thread-local scratch buffers (`Scratch.aabbB` and
`Scratch.perTriangle`) instead of allocating them per body pair; per-A-triangle
compaction and the 4-iteration penalty block are unchanged, so contacts stay
bit-identical to brute force. Whole-body mesh AABBs cached per pass and obstacle
triangle filtering (via `ObstacleBvh`) reduce the pairs entering the triangle
kernel.

### Hybrid duplicates (2026-12 benchmark finding)

`hybridWithPerTriangleFallBack()` and `hybridWithPerBatchFallBack()` use the
same penalty-first / per-failed-pair `bfSolver` fallback algorithm, but their
AABB gate placement differs: `hybridImpl` (used by `hybrid`/`hybrid2d`) hoists
the per-triangle AABB gate before the penalty block, while
`hybridWithPerBatchFallBack()` still runs `penaltySolverBlock` on all B
triangles and gates only the fallback. Contact counts match (205 194 on the
4050-triangle-wall workload), but on far pairs the batch path pays the full
block cost.

The “batch” name promises a different fallback or contact-granularity
(e.g. one nearest contact per batch) that was never implemented. Keep
`HybridOnTrianglePairs` and treat `HybridOnBatches` as a legacy duplicate to
remove or actually implement — do not rely on it for different behaviour.

### `contactpoint` and normals

Fields: midpoint `x`, unit `normal`, `depth`, closest points `P` (on body A) and
`Q` (on body B), `friction`, `epsilonTotal`, `master`, `slave`, `penetration`.

**Convention**: the contact-point normal is oriented from body B toward body A
(`(P−Q)/distance`, master-A convention). `addCollision()` stores the point once
for A and inserts a copy with negated normal for B. In `deriveForces`, each
particle uses its own stored copy so both sides receive equal-and-opposite
impulses without double counting.

At coincident points (`distance == 0`), `hardenNormal()` derives a normal from
real triangle vertices/centroids (A winding, then B, oriented B→A), or centroid
fallback for degenerate triangles.

### Brute force (`bf`)

For each pair of triangles it evaluates 15 primitives (6 point-triangle distances
for the vertices of one triangle against the other, 9 edge-edge distances) and
returns the closest point pair and distance. Robust oracle; no triangle pruning
inside one pair.

### Penalty (`penalty`)

Solves the closest-point problem with barycentric unknowns
`x=(a,b,g,d)` inside the two triangle simplexes, minimising squared distance with
penalty constraints `{-a,-b,a+b-1,-g,-d,g+d-1} <= 0`.
Constants follow thesis 5.5:
- `rho = 1e10 * s²`, fixed `delta = 1e-6 * s²`, `tol = 1e-14 * s²`, cap 8
  Newton steps (`s²` mean edge squared length); hybrid passes a cap of 4
  (`maxNewtonIterations` arg to `penaltySolverBlock`);
- `s2 == 0` or scale-relative zero-area edges (`sin²θ <= 1e-24`) mark the pair
  failed;
- residual `g·g <= tol²` **and** feasibility within `1e-15` are required to
  certify; near-zero/touching output also marks failed so hybrid falls back;
- `failed` propagates to hybrid's per-pair fallback and statistics
  (`getPenaltyFails`, `getBatchFails`, iteration histogram `MaxNumberOfNewtonIterations`).

The triangle-triangle `contactpoint` constructor sets `depth = 0` (contact-only
policy): closest-point distance cannot measure signed penetration for triangle
soup; overlap forces come from the dashpot while approaching. Sphere contacts
use real overlap `max(0, −gap)`, convex contacts use EPA depth.

**Penalty boundary-aware (`CollisionModel::PenaltyBoundaryAware`).** Separate
from the plain penalty kernel: if the interior penalty solve certifies a
strictly interior separated solution, use it; otherwise solve exact boundary
features (6 vertex-face + 9 edge-edge, deterministic tie order mirroring `bf`)
plus a 2D orthonormal-projection solver for coplanar/parallel faces. Triangle
contacts still use zero depth; see `docs/penalty-boundary-aware.pdf` for the
math and comparison with plain penalty.

### Convex / non-convex path (`CollisionModel::Convex`)

At first use, `Engine::prepareConvexCache()`:
- dedupes the triangle soup into welded indexed vertices/triangles;
- runs `classifyConvexMesh()` (closed connected manifold, consistent half-edge
  winding, every face plane supports all vertices; computes `hullVertices`);
- stores a `ConvexBody` containing only strict hull corner points (support
  mapping) and, lazily, a `TriBvh` over the full triangle soup for non-convex
  pairs;
- geometry hashes/snapshots refresh cache when a body moves or is edited in
  place.

For candidate pairs:
- **convex mesh–mesh**: `convexContact()` runs support-mapped GJK distance, then
  EPA on overlap for penetration normal/depth; result is converted to one
  `contactpoint` (midpoint, B→A normal, EPA depth if intersecting else zero inside
  the epsilon margin).
- **non-convex/mixed mesh–mesh**: whole-body expanded AABB precheck, then
  `TriBvh` candidate triangle pairs (raw AABB overlap + triangles whose AABB
  expanded by `epsTotal` overlaps, bounded pair materialisation with `bf()`
  fallback), `bfSolver()` per candidate pair, `hardenNormal()`, acceptance
  `d <= epsA+epsB`.
- **sphere/mesh**: `sphereWithBarrierAB/BA`; obstacle meshes are queried through
  `ObstacleBvh` (built lazily once, invalidated on obstacle metadata/triangle
  count changes or `invalidateObstacleBvh()`), filtered triangle arrays preserve
  ascending full-scan order.
- **sphere/sphere**: existing `sphere()` kernel.

---

## 6. Broadphase

### Serial `Engine` (Verlet-style cache + flat cells)

`binnedCandidates()` calls `rebuildCandidateCache()` when needed and then
filters cached pairs.

- Cache stores pairs, per-particle centre snapshot, particle/obstacle counts,
  skin, and rebuild generation (`getBroadphaseRebuildCount()`).
- Rebuild when invalid, counts change, or any body moved more than `skin/2`
  from its build snapshot. Otherwise cached pairs are filtered against the
  current halo reach, preserving a contact superset and deterministic order.
- Cache build:
  - reach is `½·(haloA + haloB) + skin` (halo diameter already includes the
    1.1 safety factor over `diameter + 2·epsilon`), and cell size is
    `(maxHalo + skin)·(1+1e-9)`;
  - binning into a flat open-addressed hash table + counting-sorted contiguous
    cell particle arrays (deterministic, thread-safe parallel key scatter);
  - forward 13-offset half-stencil of the 26-neighbourhood emits each unordered
    free-free pair once; sorting gives canonical deterministic order;
  - obstacles are paired against free bins over their bounding cell range
    (exact halo+skin predicate, fallback full free-particle scan when range is
    large), not rescanned every step.
- `contactDetectionBruteForce()` / `bruteForceCandidates()` remain as the
  all-pairs oracle (includes obstacle-obstacle; cached path intentionally pairs
  obstacles only with free particles).
- `evaluateCandidates()` runs narrowphase in parallel with per-candidate result
  slots (dynamic schedule grain 16 pairs), then serial replay through
  `addCollision()`. Each collision entry stores a lightweight partner snapshot
  (the force-relevant kinematics/material fields) instead of copying the whole
  `ParticleRecord`. Per-pass whole-body mesh AABBs are cached once
  (`stepMeshBounds`); `hybrid` uses `aabbsSeparatedBeyond()` to skip separated
  mesh pairs before triangle work. `_activeCollisions` and
  `_collisionsOfNextTraversal` are `vector<vector<Collisions>>` indexed by local
  particle index; `_resolvedCandidates` and `_candidateScratch` are member
  buffers reused across steps (cleared in `evaluateCandidates()` so the
  brute-force path also resets them).
- **Adaptive/reluctant `gridCandidates` cache (2026-12-22)**: `GridBody.reach`
  is `0.5*halo + 0.5*skin`, so GridHierarchy pair/node reach matches the
  half-halo `haloOverlap` predicate. A `GridCandidateCache` stores free-free
  pairs, particle/obstacle counts, skin and offsets relative to a reference free
  body; while every relative offset moves at most `skin/2`, the hierarchy is not
  rebuilt and cached pairs are filtered by current halo reach. Obstacles remain
  outside the hierarchy and are paired each step with an obstacle-AABB + halo
  cull. `refreshGridHierarchy()` rebuilds the retained hierarchy for video grid
  snapshots without invalidating cached pairs.
- **Obstacle BVH**: `ensureObstacleBvh()` is called whenever any obstacle mesh
  exists, independent of the collision model. `ObstacleBvh` wraps one `TriBvh`
  over all obstacle meshes' concatenated triangles plus per-triangle
  `(meshId, localTriangle)` maps; `Sphere`/`Convex` sphere-mesh use it through
  `sphereMeshContacts()`, and `hybrid` uses it for sphere-mesh and mesh-obstacle
  triangle filtering (`filterObstacleTriangles()` preserves ascending triangle
  order and skips the hybrid call when no obstacle triangles overlap).
- **Section profiling**: `Engine::sectionTimes()` accumulates wall seconds for
  broadphase, narrowphase, forces, position update and state; the scenario runner
  prints a `sections:` line and `granulate_scenarios --no-dump` benchmarks use it.

### AMReX backend

`DemAmrexEngine` stores particles in `DemParticleContainer`
(`amrex::NeighborParticleContainer`, SoA components). Each step
`detectAndDeriveForces()`:
1. builds/clears AMReX neighbour list (`Redistribute`, `fillNeighbors`,
   `updateNeighbors`, `buildNeighborList(CheckPair, 2·reach)`), even for
   hierarchy modes;
2. `forcePass()`:
   - `NoGrid`/`Regular`: iterate tiles/particle neighbour list, call `sphere()`,
     accumulate contact forces into `_forceCache`, then `applyForceCache(dt)`.
   - `Adaptive`/`Reluctant`: snapshot particles into `GridBody`, call
     `_hierarchy.build(...)` on the retained `GridHierarchy`, run the serial
     pair loop over `candidatePairs()` (both endpoints evaluated, matching serial
     engine's double storage), then apply cache.
3. `syncTo()` gathers state over ranks via reductions;
   `contactPairCount`, `maxForceMagnitude`, etc. use AMReX reductions.

`GridHierarchy` implements the four thesis morphologies:
- `NoGrid`: one mono-cell, all `N(N−1)/2` pairs;
- `Regular`: full levels `0..lastLevel` (smallest body), virtual downward
  inheritance;
- `Adaptive`: only active cells/levels, virtual coarse links, forward half
  stencil, stats (`rawPairs`, `uniquePairs`, `virtualLinks`, `cellsTotal`,
  `cellsOccupied`, `levels`, `finestLevel`, `minCellEdge`, `refinements`,
  `coarsenings`, `cellsRefused`);
- `Reluctant`: refine only cells with ≥2 refinable approaching bodies within
  `approachGap·h`; rest counts as approaching via `restEps`; coarsenings/refinements
  measure pass-to-pass level changes.

`DtController` implements chapter-7 step control:
- `inc=1.1`, `dtMin=1e-4`, `dtMax` from explicit cap;
- `stateOf` uses `GridBody::reach` (halo radius), closing `<0`, critical when
  extrapolated probe overlaps halos;
- critical pair bounds next step by `0.5·gap/|v_n|`; otherwise `dt *= inc`;
- grid bound `dt <= h_min/(2·inc·v_max)` and no-tunnelling
  `dt <= 0.5·h_min/v_max`;
- controller seeded once in `initFrom` and self-advances; it is gated to
  `adaptive`/`reluctant` in `apps/dem3d/backend.h`, and `NoGrid`/`Regular`
  use the AMReX neighbour-list path (documented contract mismatch).

The serial `Engine` accepts the same four `--mode` names through
`Meta::Simulation::gridMode`: `nogrid` uses the uniform-cell broadphase and
`regular`/`adaptive`/`reluctant` run free particles through the retained
`GridHierarchy`; obstacles stay outside the hierarchy (a large floor mesh would
inflate `maxReach`) and are paired against free bodies separately with the halo
predicate. Every mode filters with the same halo test, so contact sets agree
across grids (`tests/broadphase_test.cpp` checks this in serial).

Limits: adaptive/reluctant hierarchy is single-rank only; vendored AMReX is
built with `AMReX_MPI=OFF`; `--collision-model` non-sphere is rejected for
`--backend amrex`.

---

## 7. Contact forces and integration

`ContactParams` (global process-wide store via `forces::setParams/params`, also
configurable from scenario mBFCp with `--apply-scenario-contact`):
- `spring`, `dashpot`, `friction`; defaults in `src/core/ContactParams.h`.
- `normalForce(depth, reducedMass, closingVelocity)`:
  `fn = max(0, kn·depth + 2·dashpot·sqrt(kn·m_red)·v_n)`; `dashpot <= 0` gives
  pure penalty spring. Normal is clamped non-negative so separating contacts do
  not pull.
- `reducedMass = 1/(1/mA + 1/mB)`, with `mass <= 0` treated as infinite mass
  (inverse mass 0) so sphere/mesh obstacles damp against the free body.
- `friction()` uses relative contact-point velocity (`vi − vj`), removes normal
  component, computes `-μ·fn·vt` and rescales to Coulomb cap `μ·fn`.
- Torque `arm × (fn + ft)` is accumulated for both force trajectories
  (`getContactsForces`, `getContactForce`).

Dynamics (`dynamics.cpp`):
- Semi-implicit Euler: forces/contacts update linear velocity; gravity adds;
  position updates; angular velocity updated in body frame from inertia/torque;
  orientation updated by exponential map and re-orthonormalised onto SO(3)
  (column-major; degenerate columns reset to identity). `properties.cpp`
  computes kinetic energy `0.5·m·v²` and full-tensor rotational energy
  `0.5 ωᵀIω`.
- Analytic spheres with no mesh vertices and zero angular velocity skip the
  rotation-matrix update and vertex loop in `updatePosition()`; mesh granulates
  still update orientation and vertices.
- AABB walls in `Engine::updatePosition()`:
  - clamp position to `[lo+rr, hi−rr]`, clamp `rr <= 0.5·(hi−lo)`, skip obstacles;
  - per-axis rest speed `max(1e-3, 2·|gravity[axis]|·dt)`: slower/holding
    approach zeroes normal velocity with no tangential damping/impulse (resting);
  - faster impact reflects normal `-0.5·v`, damps other axes by 0.9 once, and
    records impulse `m·1.5·|v|/dt` in `_maxForceMagnitude`.
- Obstacles have mass 0 in `BodySpec`; runtime handles inverse mass as 0.

---

## 8. 2D solver (`src/dim2`)

`Dem2D` is a self-contained plane DEM:
- `Particle2D` = circle (radius) or triangle (three local vertices + cached world
  vertices), scalar angle/angular velocity, scalar mass/inertia, obstacle flag.
- `Contact2D` normal points **a → b** (opposite convention to 3D master-A);
  `depth` positive overlap.
- Narrowphase: `circleCircle`, `circleTriangle` (triangle edges/vertices),
  `triangleTriangle` (SAT edge-axis separation), `collide` dispatch.
- `Engine2D`: uniform-cell `binnedCandidates()` + brute-force oracle, contact
  impulse application, semi-implicit integration; exposed `contacts()` list.
- `Dem2DWrite` wraps `FrameStaging` for 2D `.vtu`/`.pvd` output.

---

## 9. IO, format, and visualisation

- `core/io/read.cpp`: native ASCII/binary STL parser (`readPartGeometry`/mesh
  loaders; binary count/size validation, truncated/partial rejection) and
  `readmbfcp()` for hopper scenario files (particles, obstacles, materials,
  gravity, surface spring/dashpot/friction).
- `dim3/io/write.*` builds a `FrameStaging` from `ParticleRecord`/grid data.
- `core/io/FrameStaging.*`:
  - `validate()` checks point/cell counts, components (`≥1`), finite sizes;
  - `writeVTU` through VTK when compiled (`DELTA_HAVE_VTK`), multi-component
    `InsertNextTuple` arrays, Int64/UInt8 handling, throws on write failure;
  - `writeVTUAscii` always available, same validation, emits Int64 via `%lld`,
    throws on open/close failure;
  - both call `writePVD()` which scans existing frames via `glob`, sorts frames,
    writes/replaces `.pvd`, throws on failure.
- The stale `apps/dem3d/viz/state.pvsm` ParaView session was removed (it had
  hard-coded developer paths); VTU output is emitted through `FrameStaging`.

---

## 10. Apps and CLI

`apps/dem3d/main.cpp`:
- parses `--backend serial|amrex`, `--mode
  nogrid|regular|adaptive|reluctant` (serial: `nogrid` uniform-cell,
  `regular`/`adaptive`/`reluctant` GridHierarchy), `--collision-model
  sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid|hybrid2d|hybridbatches`,
  `--dt-source fixed|grid`, `--scenario auto|diagonal|two-particles-crash-diagonal`,
  `--apply-scenario-contact`, `-h/--help`; unknown/missing flags exit 2.
- loads `input/dim3/hopper.mbfcp` if present, else 10³ sphere pile; diagonal
  scenario builds the thesis 7.3 two-body setup with zero gravity.
- `apps/dem3d/backend.h` adapts serial `Engine` and `DemAmrexEngine` (init
  `amrex::Initialize` in app, seed AMReX container from serial state, gravity
  gating, `--dt-source grid` restriction).
- prints diagnostics per step and can write VTU frames (`plotScheme`).

`apps/dem2d/main.cpp`: 2D CLI and demo writer.

Tools:
- `tools/bench/run_all.sh`: master benchmark runner; old `bench.py`/`verify.sh`
  were removed.
- `tools/scenarios/run_all.sh` + `granulate_scenarios`: five triangulated
  granulate scenarios (floor/hopper, 1/100 particles, two-body diagonal) run
  over the adaptive grid with the hybrid solver, dumping CSV frames and
  `grid.csv` cell snapshots (`GridHierarchy::occupiedCells()`) that
  `tools/scenarios/render_scenarios.py` encodes to mp4 with the refinement
  cells drawn per frame.
- `tools/report/*`: regenerate bug-report figures/videos; `hf_big`,
  `hf_video` drivers; `make_penalty_boundary_pdf.py` builds the math PDF.

---

## 11. Tests (current serial ctest: 16; 18 with AMReX)

| ctest | source | covers |
|---|---|---|
| `viz_write` | `tests/viz_write_test.cpp` | frame staging / VTU/PVD writer |
| `dem_phase0` | `tests/dem_phase0_test.cpp` | forces direction, friction/Coulomb, walls, inertia edge cases, SO(3), energy, Convex/Sphere models, wall rest/impact |
| `dem2d` | `tests/dem2d_test.cpp` | 2D circles/triangles, SAT, broadphase equivalence, energy |
| `dem2d_viz` | `tests/dem2d_viz_test.cpp` | 2D VTU/PVD content (CHECKs active in Release) |
| `narrowphase` | `tests/narrowphase_test.cpp` | bf/penalty/hybrid analytic cases, unequal triangle counts, degeneracy/scale sweep, bit-exact fallback, stats |
| `broadphase` | `tests/broadphase_test.cpp` | Verlet cache superset/reuse/rebuild/invalidation, obstacle pairing, counts |
| `bvh` | `tests/bvh_test.cpp` | triangle AABB BVH, pair traversal, obstacle index vs brute force |
| `convex_narrowphase` | `tests/convex_narrowphase_test.cpp` | convexity classification, GJK/EPA oracle, touching/degenerate, near-floor scaling, split-face witnesses |
| `convex_engine` | `tests/convex_engine_test.cpp` | Engine Convex dispatch, cache refresh, TriBvh nonconvex, ObstacleBvh filtering/order, mixed pairs |
| `penalty_boundary_aware` | `tests/penalty_boundary_aware_test.cpp` | penalty boundary-aware solver, coplanar/parallel 2D path, hybrid2d agreement |
| `regression` | `tests/regression_test.cpp` | latent mesh/bounds/scenario/force regressions |
| `stl_read` | `tests/stl_read_test.cpp` | native STL ASCII/binary parsing/truncation |
| `hopper` | `tests/hopper_test.cpp` | mbfcp/hopper short run |
| `hopper_fall` | `tests/hopper_fall_test.cpp` | spheres into meshed hopper + floor |
| `parallel` | `tests/parallel_test.cpp` | OpenMP 1 vs N thread bit-identical contacts/state/kernels |
| `frame_staging` | `tests/frame_staging_test.cpp` | FrameStaging validation/ASCII round-trip |

AMReX-only tests (when `DELTA_USE_AMREX=ON`): `grid_modes`,
`dt_controller`, `dem_phase1_amrex` (MPI gated). Opt-in thesis reference:
`thesis_grid`, `thesis_physics`.

---

## 12. Conventions, invariants, and gotchas

1. **Normal convention**: 3D contactpoint normal is from B to A (master A);
   `addCollision` negates for B; 2D `Contact2D.normal` is A→B.
2. **Canonical pair order**: broadphase/candidate pairs are `i < j`, sorted.
3. **Contact acceptance**: narrowphase accepts `d <= epsilonA + epsilonB`; sphere
   forces use real overlap depth, triangle-soup uses zero depth (contact-only;
   dashpot pushes approaching bodies), convex uses EPA depth.
4. **Determinism with OpenMP**: driver `evaluateCandidates` uses per-candidate
   slots then serial replay; broadphase uses deterministic cell ordering/counting
   sort; `parallel_test` requires bit-identical 1 vs N threads. Nested kernel
   parallel regions are suppressed by `omp_set_max_active_levels(1)`.
5. **Global ContactParams**: `params()` is process-wide; reset/change via
   `forces::setParams`. Scenario contact values are opt-in CLI.
6. **Mass/obstacles**: obstacles store mass 0 (infinite); force path uses
   inverse mass 0 not `1/0`. Mesh obstacle inverse inertia is zeroed.
7. **Halo/epsilon units**: `getHaloDiameter` returns a diameter; sphere overlay
   checks in Engine pass halo diameters as radius arguments in some legacy
   paths — check units when changing broadphase reach.
8. **Mesh ownership**: `Object::setMesh(Mesh&)` stores a raw pointer without
   copying; `Object` destructor does not delete. Configuration lattice mesh
   allocations are intentionally not deleted by callers; `BodySpec::mesh` wraps
   fresh reads in `unique_ptr` until handed to `Object`.
9. **Cache invalidation**: `Engine::getParticleRecords()` returns mutable
   records; after editing obstacle vertices call `invalidateObstacleBvh()`.
   The adaptive `GridCandidateCache` rebuilds on particle/free-list or obstacle
   count changes and relative-reference motion beyond `skin/2`; external flag
   or halo edits outside those checks require recreating the engine.
   Convex cache detects geometry hashes/pose changes but not all external
   metadata changes.
10. **TBB/ISPC removed**: OpenMP + scalar fallback are the only shared-memory
    paths; dead `.ispc` prototypes were deleted (git history keeps them).
11. **Known approximations**: one contact per pair (no manifolds), triangle
    contact zero-depth policy, scalar sphere inertia approximation remains on
    some sphere paths. Dead legacy helpers (HumanInterface, OctTree, filter,
    box/point/gjk/tune detection, blender, MultiBodyObject) were removed.

---

## 13. Where to change things

- **New narrowphase model**: add enum in `core/data/Meta.h`, implement kernel
  under `dim3/contact/detection/`, dispatch in `Engine::evaluateCandidates`
  (and AMReX if applicable), add tests, CLI mapping in `apps/dem3d/main.cpp`
  and the CLI.
- **New broadphase**: replace `rebuildCandidateCache`/`binnedCandidates` in
  `Engine.cpp`; keep canonical order, superset contract, and rebuild count;
  update `tests/broadphase_test.cpp`.
- **New contact law**: edit `ContactParams.h` + `forces/forces.cpp`; update
  `SPEC.md` and physics tests.
- **New geometry/scenario**: `geometry/mesh|hull`, `world/scenario`; validate
  mass/radius/spacing in `configuration.cpp`.
- **New IO format**: `core/io/read.*` or `FrameStaging.*`; keep validation and
  failure throwing.
- **Performance work**: profile first; see `docs/ROADMAP.md` (SIMD batching, manifolds,
  persistent contacts, dynamic dt subcycling, GPU, AMReX multi-rank hierarchy).
  Keep benchmarks off dev containers; run on a benchmark machine.

See also `docs/SPEC.md` (contract), `docs/THESIS-MAPPING.md` (thesis coverage),
`docs/HISTORY.md` (historical OpenMP baseline), `docs/ROADMAP.md` (open work).
