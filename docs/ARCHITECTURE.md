# Code architecture — how Delta works

Delta is a discrete-element (DEM) rigid-body code with two solvers:

- **3D** (`delta3d_core`): spheres and triangulated bodies, serial and AMReX
  backends plus an optional sphere-only OpenMP-target offloaded GPU backend
  (`DELTA_ENABLE_GPU=ON`, `DELTA_GPU_BACKEND=OPENMP`, `--backend gpu`). This is
  the main solver.
- **2D** (`delta2d_core`): circles and triangles with a scalar-angle/SAT core.

Contacts are soft: bodies are detected with tolerance `epsilon`, and overlap
depth drives a linear spring–dashpot normal law plus Coulomb-limited friction.
Multi-point face manifolds, a persistent tangential-spring contact cache,
physical calibration mappings (E/L normal stiffness, restitution/damping,
static/dynamic/rolling friction) and the explicit stability cap form the final
contact methodology described in §5 and §7. The current tree passes the full
ctest suite with the AMReX MPI backend (`DELTA_USE_AMREX=ON`, `AMReX_MPI=ON`,
OpenMP enabled), including the np1/np2/np4 multi-rank tests and the
duplicate-global-id guard; the optional GPU ON
build also passes under the OpenMP host fallback path in this container (no
physical GPU). Benchmarks are not published; see `docs/ROADMAP.md` for open
work.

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
./builds/build_main/delta --input examples/hopper/scenario.json --out output/ui_run \
      --steps 100 --save-every 10 --summary output/ui_run/summary.json --contact-log-every 10

# Optional sphere-only OpenMP-target offloaded GPU backend (separate tree).
# GNU builds add -fopenmp -foffload=nvptx-none automatically.
cmake -S . -B builds/build_gpu -DDELTA_USE_AMREX=OFF \
      -DDELTA_ENABLE_GPU=ON -DDELTA_GPU_BACKEND=OPENMP \
      -DCMAKE_BUILD_TYPE=Release
cmake --build builds/build_gpu -j
(cd builds/build_gpu && OMP_TARGET_OFFLOAD=disabled ctest --output-on-failure)
OMP_TARGET_OFFLOAD=disabled ./builds/build_gpu/delta --backend gpu --scenario diagonal

# 2D app
./builds/build_main/delta2d --help
```

CMake options:

| Option | Default | Meaning |
|---|---|---|
| `DELTA_ENABLE_OPENMP` | ON | OpenMP pair/particle/kernel loops and `omp simd` |
| `DELTA_USE_AMREX` | ON when AMReX is found | build AMReX backend + grid/DT tests |
| `DELTA_BUILD_AMREX_CONTACT` | OFF | opt-in `tests/thesis/` reference suites |
| `DELTA_ENABLE_GPU` | OFF | compile the sphere-only GPU offload backend and `--backend gpu` |
| `DELTA_GPU_BACKEND` | OPENMP | validated GPU backend; `OPENMP` target offload only |

When `DELTA_ENABLE_GPU=ON` the build uses C++17 and GNU builds add
`-foffload=nvptx-none` to compile options and `-fopenmp -foffload=nvptx-none` to
link options (`OpenMP::OpenMP_CXX` provides the compile `-fopenmp`). This container has
GCC 14 with `gcc-14-offload-nvptx` but no physical GPU: the ON build is the
nvptx-none compile check, while runtime tests explicitly set
`OMP_TARGET_OFFLOAD=disabled` and exercise the OpenMP host fallback path.

VTK and assimp are optional. Without VTK only the built-in ASCII `.vtu`
emitter is built; without assimp the native STL reader handles meshes.

`CMakePresets.json` provides `release`, `amrex` and `gpu` configure/build/test
presets. `cmake --install` installs `delta`, `delta2d`, the static core
libraries, public headers, `CMakePresets.json`, and (when present at configure
time) the `ui/` package and any `delta-ui` launcher under `bin/`.

---

## 2. Repository layout

```
src/core/                 shared types and IO plumbing
  algo.h                  iREAL, small math/macros (DOT, INVERT, ...)
  ContactParams.h         spring/dashpot/friction, calibration inputs and stability cap
  BodySpec.h              validated named body builder -> Object
  State.{h,cpp}           iteration counter, dt, comparison/collision stats
  Parallel.h              OpenMP/SIMD macros + fork/join grain thresholds
  data/ParticleRecord.*   runtime body (state, geometry SoA, mass, inertia)
  data/Structure.*        owns ParticleRecord vector
  data/Meta.h             CollisionModel, Plot enums, Simulation meta
  io/read.*               native STL + `.mbfcp` readers
  io/scenario.{h,cpp}     scenario JSON v1 loader/validator + .mbfcp -> JSON converter
  io/json.hpp             vendored nlohmann/json single header (MIT, license beside it)
  io/FrameStaging.*       validation + .vtu/.pvd ASCII and VTK emitters (physical PVD time)

src/dim2/                 plane DEM solver
  Vec2.h, Dem2D.{h,cpp}   particles, contact routines, Engine2D
  Dem2DWrite.{h,cpp}      VTU writer wrapper

src/dim3/
  contact/
    contactpoint.{h,cpp}  contact representation, manifold metadata, persistent state
    contact_cache.{h,cpp} persistent per-pair contact history (serial Engine)
    filter.{h,cpp}        legacy contact filter helpers
    forces/forces.*       calibrated spring/dashpot, persistent/static Coulomb friction, rolling resistance, contact torque
    detection/
      manifold.{h,cpp}    post-narrowphase 4-point face manifold clipping + metadata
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
  io/write.{h,cpp}         FrameStaging bridge for 3D frames (mkdir -p, physical PVD time)
  io/contact_log.{h,cpp}   serial contact snapshot JSON + supported:false fallback
  backends/
    serial/Engine.*        serial reference engine (OpenMP-driven)
    amrex/                 AMReX particle backend
      DemAmrexEngine.*     particle container, neighbor-list/hierarchy passes
      DemParticleContainer.h  SoA AMReX particle type
      GridHierarchy.*      thesis grid morphologies, candidate pairs, stats
      DtController.*       chapter-7 dynamic time step
    gpu/                   optional sphere-only OpenMP target offload backend
      GpuDemEngine.*       GPU-resident sphere state, step driver, host sync
      GpuDemKernels.h      device helpers/POD state in an omp declare target region

apps/dem3d/               `delta` CLI (serial / amrex / gpu via Backend adapter; scenario JSON)
apps/dem2d/               `delta2d` CLI
tests/                    ctest suites (see §11)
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
| `HybridOnBatches` | `hybridWithPerBatchFallBack()` | duplicate of `hybridWithPerTriangleFallBack()`: the two functions are identical apart from variable names (see “Hybrid duplicates” below) |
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

`hybridWithPerTriangleFallBack()` and `hybridWithPerBatchFallBack()` are the
same algorithm: both parallelize over triangles of A, run `penaltySolverBlock`
on all B triangles, and fall back to `bfSolver` per failing triangle pair. The
source diff shows only cosmetic differences, and the benchmarks agree:
identical contact counts (205 194 on the 4050-triangle-wall workload) and
timings within noise (wrapper 361.75 vs 364.68 ms/call on SSE2).

The “batch” name promises a different fallback or contact-granularity
(e.g. one nearest contact per batch) that was never implemented. Until it is,
keep `HybridOnTrianglePairs` and treat `HybridOnBatches` as a duplicate to
remove or actually implement — do not rely on it for different behaviour.

### `contactpoint` and normals

Fields: midpoint `x`, unit `normal`, `depth`, closest points `P` (on body A) and
`Q` (on body B), `friction`, `epsilonTotal`, `master`, `slave`, `penetration`,
manifold metadata (`localAnchorA/B`, `featureType/IndexA/B`, `triangleA/B`,
`manifoldId`, `manifoldCount`) and persistent state (`PersistentContactState`).

**Convention**: the contact-point normal is oriented from body B toward body A
(`(P−Q)/distance`, master-A convention). `addCollision()` stores the point once
for A and inserts a copy with negated normal for B. In `deriveForces`, each
particle uses its own stored copy so both sides receive equal-and-opposite
impulses without double counting.

At coincident points (`distance == 0`), `hardenNormal()` derives a normal from
real triangle vertices/centroids (A winding, then B, oriented B→A), or centroid
fallback for degenerate triangles.

### Multi-point contact manifolds (`detection/manifold.*`)

`Engine::evaluateCandidates()` expands every candidate's non-empty narrowphase
points through `buildContactManifolds()` before the serial replay:
- **mesh/mixed sources**: coplanar face clusters are grouped from the contact's
triangle and adjacent face triangles; edge/vertex/sphere contacts stay
single-point;
- **convex support source**: GJK/EPA's support direction selects each body's
support face (`extractSupportFeature`, outward normals oriented from signed
volume so consistently inward-wound hulls work), and a face-face pair becomes a
clipped polygon;
- **clipping**: Sutherland-Hodgman clips the incident convex face polygon to the
reference face in the plane perpendicular to the reference normal, then
`reduceManifold2D` keeps at most four well-spread points (duplicates removed);
- **reference face**: largest face area wins, ties break on the lower global
body id (body A on an exact id tie), keeping feature identity and face normals
continuous under small pose perturbations;
- **metadata**: each point carries body-local anchors (`P−COM` rotated to the
body frame), feature type/index (whole coplanar face identified by its smallest
triangle index), shared `manifoldId`, and `manifoldCount`; clipped points share
the face-plane signed gap depth (or the given convex EPA depth), while
sphere/edge single contacts keep their existing depth;
- **normalisation**: `normalForce()` divides per-point stiffness and damping by
`manifoldCount` so an N-point flat manifold is not N times stiffer than one
point; `updatePersistentContact()` divides `k_t` by the same count;
- **filtered obstacles**: compacted BVH triangle lists are remapped back to
original full-mesh triangle indices before manifold clustering, so feature
identity matches unfiltered scans.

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
  Newton steps (`s²` mean edge squared length);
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
  EPA on overlap for penetration normal/depth; the seed `contactpoint` (midpoint,
  B→A normal, EPA depth if intersecting else zero inside the epsilon margin) is
  then expanded by `buildContactManifolds(ConvexSupport)` into a face-face
  manifold of up to four support-plane points.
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
- **collision partner identity**: `CollisionPartner` stores both the partner's
  global body ID and its local particle index, and `Engine::addCollision()`
  matches existing entries on both, so distinct partners sharing a global ID
  (default-ID bodies or decomposition pieces sharing their body ID) get
  separate collision entries; missing endpoint entries are created per side.
- **seam double-contact guard**: in `Engine::evaluateCandidates()`, a candidate
  pair where both bodies are meshes with the same assigned nonzero global body
  ID is skipped before narrowphase. Convex-decomposition pieces that belong to
  one rigid body use the same global ID, so their internal seam cannot produce
  self-contact or double-count a contact in any model (Convex, BruteForce,
  hybrid, ...). Global ID 0 is the unassigned default and does not trigger the
  guard, so distinct default-ID mesh bodies keep colliding normally.

### Optional load-time convex decomposition (blocked)

Concave STL bodies currently stay on the non-convex triangle-soup path: a whole
mesh that `classifyConvexMesh()` rejects uses the per-body `TriBvh` candidate
triangle pairs plus `bfSolver()`/EPA-free triangle contact policy, or the
`BruteForce`/`Hybrid*` triangle kernels. No built-in decomposition runs.

**Exact blocker in this environment:** no reliable convex-decomposition
library or header is installed or vendored (VHACD/CoACD/HACD/Qhull/Bullet
absent, no CMake package), so a decomposer cannot be linked without adding an
unverified dependency. A heuristic approximator (voxel/plane splitting) would
emit wrong hulls and change mass/inertia, so it is intentionally not shipped.
Even with an external decomposer, the runtime cannot yet consume pieces as one
rigid body: `ParticleRecord` is integrated independently per particle, there is
no body-level pose/COM/aggregate-inertia coupling for pieces sharing a global
ID, and broadphase contact storage/`ContactCache` keys use the global body ID
for partner matching, which is ambiguous when several pieces of one body touch
the same external body.

**Contract for a future optional hook:** the hook belongs at load time on the
path that turns a loaded `Mesh`/`readPartGeometry` result into `Object`s (and
`BodySpec::mesh`), only when the mesh is classified concave under the convex
collision model. A caller-supplied callback
`bool decompose(const Mesh&, std::vector<ConvexPiece>&)` (each `ConvexPiece`
is interleaved xyz vertices plus 3-index triangles forming a closed,
consistently wound convex solid) must be optional, default-unset, and free of
undeclared dependencies or geometric heuristics. Before pieces are accepted,
the loader must validate that every piece passes `classifyConvexMesh()` with
`convex && !degenerate`, that pieces cover the original surface without
overlapping volumes, and that their volume-weighted mass and full inertia
tensors sum to the original body's values within tolerance. Enabling the hook
also requires a body assemblage that rigidly drives all pieces from one
body pose/COM (single aggregate inverse inertia) and contact feature/cache keys
that distinguish piece local indices as well as global IDs; the existing seam
guard then suppresses intra-body contacts. If the hook is unset, returns false,
or fails validation, the loader must fall back to the current non-convex
triangle-soup/BVH path without emitting partial pieces.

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
   - `Adaptive`/`Reluctant`: snapshot local real particles and AMReX ghost
     copies, reduce a zero-padded global body array (position/velocity/diameter/
     reach) so every rank gets the identical global list, call
     `_hierarchy.build(...)` on that list, and run the pair loop over
     `candidatePairs()`. Each rank evaluates only its own real endpoints (the
     B endpoint comes from the local real or ghost copy); both endpoints are
     still evaluated matching serial engine's double storage. The pair is
     reported once by the rank owning the smaller global id, then forces go
     through `applyForceCache(dt)`.
   - `dynamicDt` for `Adaptive`/`Reluctant` uses the same global bodies, global
     candidate pairs and `hMin` on every rank, so the chapter-7 controller
     decision is identical across ranks (including at different rank counts).
3. `syncTo()` gathers state over ranks via reductions; `contactPairCount`,
   `contactPairs` (global unique sorted pair set) and `maxForceMagnitude`
   return identical global results on every rank.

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

`DtController` implements chapter-7 step control (always built and exercised by
`dt_controller`; `DemAmrexEngine::seedDtController()` fills the optional
contact-stability fields from `ContactParams` when `dynamicDt` is on):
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

Adaptive/reluctant now supports multi-rank MPI runs (`np1`/`np2`/`np4`
tested by `dem_phase1_amrex_np*`): the global body snapshot makes candidate
pairs and diagnostics partition-independent, while AMReX's ghost-filled
neighbour exchange supplies the cross-rank partner views. Limits:
`--collision-model` non-sphere is rejected for `--backend amrex`; the hierarchy
build itself is replicated on every rank (correctness path, not yet a
distributed-hierarchy optimisation). The AMReX backend additionally requires
**unique delta global ids** across all free particles and obstacles: every
lookup and the global body snapshot key by gid, so `initFrom` fails fast
(abort) on a duplicate — shared-ID body pieces are a serial/GPU feature only
(`dem_phase1_amrex_dupgid` pins the guard; see `DemAmrexEngine.h`).

### GPU / OpenMP target offload backend

`DELTA_ENABLE_GPU=ON` compiles `src/dim3/backends/gpu/` and exposes
`delta --backend gpu` (default `DELTA_GPU_BACKEND=OPENMP`; unsupported backend
names fail configure). With the option OFF the GPU sources are filtered out of
`delta3d_core` and the serial/AMReX CPU code is unchanged.

`GpuDemEngine` is a self-contained sphere-only backend:

- Particle state (`GpuParticle`: centres, COM, linear/angular/reference angular
  velocities, orientation, sphere properties) is uploaded once with
  `#pragma omp target enter data map(tofrom: ...)` and kept GPU-resident across
  steps; `getParticleRecords()` performs an explicit `target update from` only
  when the host requests records.
- Each step runs OpenMP target regions for `device` kernels: all-pairs halo
  broadphase + sphere-sphere narrowphase acceptance (`sphere()` geometry),
  persistent per-contact tangential friction history (sphere-sphere cache keyed
  by pair order, matched with the same separation threshold/normal check),
  normal spring-dashpot + Coulomb static/dynamic/rolling friction force/torque
  accumulation in ascending partner order, explicit stability dt cap, and
  position/orientation update including the serial boundary-wall response.
- Contact compaction preserves deterministic pair order through a host prefix
  scan of the per-pair flag (shortcut: host scan, replace with a device scan
  when pair count reaches many millions; contact capacity is `n*64`, and
  overflow raises rather than truncating). `contactPairCount()` mirrors serial
  `Engine::getContactPairs()` (unique resolved global-id pairs, so bodies sharing
  a global ID collapse); `contactCount()` exposes the raw sphere-contact count.
- Limitations: only sphere-sphere bodies are supported (mesh/obstacle triangle
  bodies and non-sphere collision models are rejected); broadphase is
  brute-force `O(N^2)` on device; it does not implement the AMReX grid modes or
  `--dt-source grid`. The runtime has been validated only on the OpenMP host
  fallback path (`OMP_TARGET_OFFLOAD=disabled`) in this no-GPU container; the
  ON build compiles target regions for `nvptx-none`, but no hardware GPU timing
  or device execution has been performed. `docs/ARCHITECTURE.md` §11
  `gpu_offload`, `gpu_cli_diagonal` / `gpu_cli_disabled` cover the switch,
  serial-equivalence, repeated-run determinism and multi-step stability checks.

---

## 7. Contact forces and integration

### Final contact methodology

Phases 0–5 compose into the contact path used by the serial Engine:

1. **Phase 0 baseline / inertia** — `contact_law_baseline` pins the default
   spring/dashpot/friction law, `contactpoint` conventions and full triangulated
   inertia-tensor wiring on every body-creation path.
2. **Phase 1 manifolds** — shared post-narrowphase `buildContactManifolds()`
   (§5) turns flat face contacts into up to four points with local anchors,
   feature identities and normal-load normalisation (`manifold_*` ctests).
3. **Phase 2 persistent contacts** — `ContactCache` stores per-pair tangential
   displacement and normal-force history across steps and drives a tangential
   spring with Coulomb `mu_s` stick / `mu_d` slip; the legacy instantaneous
   damping law remains selectable (`persistent_*` ctests).
4. **Phase 3 calibration / stability** — physical E/L, restitution,
   static/dynamic/rolling friction and the explicit dt cap map onto the same
   linear law without changing legacy defaults when unset (`calibration_*`
   ctests).
5. **Phase 4 completeness** — seam double-contact guard for mesh pieces sharing
   a nonzero global body ID; convex decomposition remains blocked and its
   validation/assemblage contract is documented in §5.
6. **Phase 5 validation** — consolidated ctest coverage: analytical restitution
   (`calibration_restitution_drop`), friction/inclined plane
   (`calibration_inclined_plane`), cube-stack settling (`manifold_cube_stack`),
   manifold continuity (`manifold_normal_continuity`), 1-vs-N thread
   determinism (`persistent_parallel_determinism`, `parallel`), cache pair
   identity under shared global IDs (`persistent_shared_global_ids`), the
   chapter-7 stability controller in dynamic/fixed/disabled modes
   (`dt_controller`) and an integrated mixed-scene smoke test
   (`integrated_scene`, combining calibrated params, persistent friction,
   convex manifolds, a cube stack and a falling sphere with 1-vs-N
   determinism). The AMReX backend keeps the legacy instantaneous friction law
   and has no persistent cache.

`ContactParams` (global process-wide store via `forces::setParams/params`, also
configurable from scenario mBFCp with `--apply-scenario-contact`):
- `spring`, `dashpot`, `friction`, `tangentialStiffness` (default 0 derives
  `0.5·resolvedKn`), `frictionLaw` (`PersistentTangentialSpring` default,
  `LegacyVelocityDamping` selectable for old-behavior regression).
- Phase 3 calibration inputs (sentinels leave the legacy fields in charge):
  - `youngModulus × characteristicSize` derives `k_n` (`normalStiffnessFromYoung`);
  - `restitution` (linear 1-DOF `e = exp(-ζπ/sqrt(1-ζ²))` and inverse
    `dampingRatioFromRestitution`) overrides `dashpot`;
  - `staticFriction`/`dynamicFriction` split the Coulomb cone (`mu_s` sticks,
    `mu_d` caps sliding; either falls back to `friction` when unset);
  - `rollingFriction` (`μ_r`) adds a sphere rolling-resistance torque
    `-μ_r·R·f_n·unit(ω_A − ω_B)` in the `isSphere` force path;
  - `stabilityFraction` (default 0.2) enforces
    `dt <= fraction·sqrt(m_eff/k_n)` via shared
    `core::contactStabilityStep()` from `Engine::applyContactStabilityLimit()`
    and the optional `DtState::contactStiffness`/`minEffectiveMass` fields
    (populated in `DemAmrexEngine::seedDtController()` from
    `ContactParams::resolvedNormalStiffness()`, `stabilityFraction` and half the
    minimum free-particle mass as a lower bound on pair reduced mass).
- mBFCp `SURFACE_MATERIALS` accepts optional `STATIC_FRICTION` / `MU_S`,
  `DYNAMIC_FRICTION` / `MU_D`, `ROLLING_FRICTION` / `ROLLING`, and
  `RESTITUTION` keys; `apps/dem3d` maps them (and `YOUNG` when `SPRING <= 0`
  using the smallest body diameter) under `--apply-scenario-contact`.
- `normalForce(depth, reducedMass, closingVelocity)`:
  `fn = max(0, kn·depth + 2·ζ·sqrt(kn·m_red)·v_n)` with `kn`/`ζ` resolved from
  the calibration fields; `dashpot <= 0` gives pure penalty spring. Normal is
  clamped non-negative so separating contacts do not pull.
- `reducedMass = 1/(1/mA + 1/mB)`, with `mass <= 0` treated as infinite mass
  (inverse mass 0) so sphere/mesh obstacles damp against the free body.
- Persistent contact cache (`src/dim3/contact/contact_cache.*`):
  - per-body-pair history keyed by canonical global ids `i<j`, canonical local
    particle indices (disambiguating duplicate global IDs) plus the canonical
    feature identity on each body (`type/index/triangle`), with a
    separation threshold (scale + per-step surface motion) and normal-agreement
    check; entries that do not survive the next detection pass are pruned so
    history cannot leak across separation, recontact or rebuilds;
  - per contact stores tangential displacement `xi` (two components in the
    deterministic contact tangent frame `(t1,t2)`), normal-force history
    (`normalForce`, `previousNormalForce`), a canonical endpoint sign so the
    two active-collision copies share one physical state, and a `slipping` flag
    for the calibrated `mu_s` -> `mu_d` transition;
  - `updatePersistentContact()` integrates `xi` from tangential relative
    surface velocity, caps stick at `mu_s·fn/k_t` (or `mu_d·fn/k_t` while
    slipping) and records `fn`; the stick force is `-k_t·xi` (opposed on the
    partner endpoint) capped at the active Coulomb limit;
  - cache matching (`preparePair`) runs serially in deterministic candidate
    order during the detection replay; history integration runs serially before
    the parallel force pass and copies the updated state onto immutable contact
    point copies, so the OpenMP force loop reads only its own data and 1-vs-N
    threads remain bit-identical;
  - direct `getContactsForces()` calls without cache state, and the selectable
    `LegacyVelocityDamping` law, use the old instantaneous `-μ·fn·vt` damping.
- Torque `arm × (fn + ft)` is accumulated for both force trajectories
  (`getContactsForces`, `getContactForce`).
- **AMReX gap:** `DemAmrexEngine` reuses `getContactsForces()` on sphere contacts
  but has no persistent per-pair cache/static-friction state (pairs span MPI
  ranks/tiles and redistribute every step). It therefore evaluates the legacy
  instantaneous Coulomb law via contact points with no persistent state; only
  the serial Engine implements Phase 2 stick/slip. The AMReX/serial parity
  test pins `ContactParams::frictionLaw = LegacyVelocityDamping` and
  `stabilityFraction = 0` so the two backends are compared with matching
  friction/dt semantics. `DemAmrexEngine` seeds the chapter-7 controller's
  contact-stability cap from `ContactParams` when `dynamicDt` is enabled.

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
- `dim3/io/write.*` builds a `FrameStaging` from `ParticleRecord`/grid data;
  `writeParticleGeometryToVTK` creates missing parent directories recursively
  and passes the app's `dt` to the PVD so frame `k` records physical time `k*dt`.
- `core/io/scenario.*` loads and strictly validates version-1 JSON scenarios
  (sphere / STL or inline mesh / lattice bodies, materials, contact params
  including `frictionLaw`, solver, domain, gravity, output); unknown keys and
  invalid numbers/references fail with the JSON path. `convertMbfcpToScenarioJson`
  converts legacy `.mbfcp` files with inline `vertices`/`triangles` for CONVEXES.
- `dim3/io/contact_log.*` writes `<out>/contacts_<step>.json` from the serial
  Engine's read-only active-collision list (one canonical endpoint copy per
  pair); `apps/dem3d/backend.h` exposes an optional contact-log hook and emits
  `supported:false`/empty contacts for AMReX/GPU.
- `core/io/FrameStaging.*`:
  - `validate()` checks point/cell counts, components (`≥1`), finite sizes;
  - `writeVTU` through VTK when compiled (`DELTA_HAVE_VTK`), multi-component
    `InsertNextTuple` arrays, Int64/UInt8 handling, throws on write failure;
  - `writeVTUAscii` always available, same validation, emits Int64 via `%lld`,
    throws on open/close failure;
  - both call `writePVD()` which scans existing frames via `glob`, sorts frames,
    writes/replaces `.pvd` with `timestep = frame_step * timeScale` (default
    1.0 keeps the historical frame-index timesteps), throws on failure.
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
  `--input FILE`/`--scenario-file FILE` (`.json` v1 or legacy `.mbfcp`, wins
  over `--scenario`), `--steps N`, `--dt S`, `--seed N`, `--out DIR`
  (recursive), `--save-every N`, `--summary FILE`, `--contact-log-every N`,
  `--convert-mbfcp IN --scenario-out FILE`, `--apply-scenario-contact`,
  `-h/--help`; unknown/missing/invalid values exit 2, load/run exceptions are
  caught and print `error: <what>` with exit 1.
- loads `input/dim3/hopper.mbfcp` if present, else 10³ sphere pile; diagonal
  scenario builds the thesis 7.3 two-body setup with zero gravity. The scenario
  loader resolves mesh paths relative to the scenario file and owns mesh
  storage for the run.
- writes frames via `writeParticleGeometryToVTK` at frame 0, every Nth
  completed step and the final step; `<out>/summary.json` (default when `--out`
  is set) records status/metrics/provenance and is also written on a
  non-finite failure; contact logs go through the backend hook (serial only,
  `supported:false` for AMReX/GPU).
- `apps/dem3d/backend.h` adapts serial `Engine`, `DemAmrexEngine` and (when
  `DELTA_ENABLE_GPU=ON`) `GpuDemEngine` (init `amrex::Initialize` in app, seed
  AMReX container from serial state, gravity gating, `--dt-source grid`
  restriction; GPU rejects mesh/non-sphere scenes and uses the sphere pile for
  its auto scenario; optional contact-log hook).
- prints diagnostics per step and can write VTU frames (`plotScheme`).

`apps/dem2d/main.cpp`: 2D CLI and demo writer; strict numeric flag parsing,
recursive `--out` creation, and a top-level try/catch (`error: <what>`, exit 1).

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

## 11. Tests (current serial ctest: 42, or 47 with AMReX MPI; UI tests included when ui/ is present)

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
| `convex_engine` | `tests/convex_engine_test.cpp` | Engine Convex dispatch, cache refresh, TriBvh nonconvex, ObstacleBvh filtering/order, mixed pairs, same-ID mesh-piece seam guard |
| `penalty_boundary_aware` | `tests/penalty_boundary_aware_test.cpp` | certified interior-penalty oracle vs brute-force exact contacts (depth/margin behavior) |
| `regression` | `tests/regression_test.cpp` | latent mesh/bounds/scenario/force regressions |
| `contact_law_baseline` | `tests/contact_law_baseline_test.cpp` | pinned spring/dashpot/friction law, contactpoint baseline, full inertia tensor wiring (Object ctor/setMesh/vector overload, BodySpec withMesh/mesh(STL)/sphere, mBFCp convex/sphere, ParticleRecord) |
| `manifold_cube_floor` | `tests/manifold_test.cpp` | cube-on-floor 4-point Sutherland-Hodgman manifold, normal-force normalisation |
| `manifold_cube_stack` | `tests/manifold_test.cpp` | two-cube stack settles on a floor without sinking/tipping |
| `manifold_convex_cube_pair` | `tests/manifold_test.cpp` | convex GJK/EPA cube pair support-face manifold and total force |
| `manifold_normal_continuity` | `tests/manifold_test.cpp` | face normal continuity and stable reference-face selection under pose perturbations |
| `manifold_filtered_obstacle` | `tests/manifold_test.cpp` | BVH-filtered obstacle triangle-index remap and 4-point face manifold |
| `manifold_convex_inward_winding` | `tests/manifold_test.cpp` | inward-wound convex support face orientation and unequal-cube manifold plane |
| `manifold_sphere_mesh_anchors` | `tests/manifold_test.cpp` | sphere-vs-mesh BA P/Q roles and body-local anchor reconstruction |
| `persistent_slope_stick_slip` | `tests/persistent_contact_test.cpp` | block on slope sticks below static mu and slides above |
| `persistent_no_history_leak` | `tests/persistent_contact_test.cpp` | cache pruning across separation/broadphase rebuild and recontact |
| `persistent_parallel_determinism` | `tests/persistent_contact_test.cpp` | 1-vs-N OpenMP bit-identical results with persistent history |
| `persistent_shared_global_ids` | `tests/persistent_contact_test.cpp` | distinct local pairs sharing global ID 0 keep separate cache keys/entries |
| `persistent_legacy_law` | `tests/persistent_contact_test.cpp` | selectable legacy velocity-damping law reproduces old Coulomb damping |
| `calibration_restitution_drop` | `tests/calibration_test.cpp` | E/L→k_n, restitution↔damping mapping, calibrated drop ball rebound, scenario calibration keys |
| `calibration_inclined_plane` | `tests/calibration_test.cpp` | calibrated mu_s/mu_d static stick vs disturbed dynamic slip and deceleration |
| `calibration_angle_of_repose` | `tests/calibration_test.cpp` | deterministic rolling-friction surrogate: spin-down torque/simulation at mu_r vs 0 |
| `calibration_dt_stability` | `tests/calibration_test.cpp` | shared stability helper and Engine dt <= fraction·sqrt(m_eff/k_n) cap |
| `integrated_scene` | `tests/integrated_scene_test.cpp` | mixed calibrated/persistent/convex scene: floor + 2-cube stack + falling sphere, 4-point manifold/cache assertions and 1-vs-N thread determinism |
| `dt_controller` | `tests/dt_controller_test.cpp` | chapter-7 step bounds, contact-stability cap in dynamic/fixed/disabled modes |
| `stl_read` | `tests/stl_read_test.cpp` | native STL ASCII/binary parsing/truncation |
| `hopper` | `tests/hopper_test.cpp` | mbfcp/hopper short run |
| `hopper_fall` | `tests/hopper_fall_test.cpp` | spheres into meshed hopper + floor |
| `parallel` | `tests/parallel_test.cpp` | OpenMP 1 vs N thread bit-identical contacts/state/kernels |
| `gpu_offload` | `tests/gpu_offload_test.cpp` | compile-time switch OFF vs ON; ON GPU-vs-serial equivalence (contacts, boundary walls, shared global IDs, legacy friction law, dt cap), repeated-run determinism, multi-step stability, non-sphere/mesh rejection, host-fallback path |
| `gpu_cli_diagonal` / `gpu_cli_disabled` | `delta` + `tests/gpu_offload_test.cpp` | `delta --backend gpu --scenario diagonal` works when ON, rejects cleanly when OFF |
| `frame_staging` | `tests/frame_staging_test.cpp` | FrameStaging validation/ASCII round-trip |
| `scenario_io` | `tests/scenario_io_test.cpp` | scenario JSON loader/validation, lattice/jitter determinism, `.mbfcp` conversion, physical PVD timestep and writer directory creation |
| `contact_log` | `tests/contact_log_test.cpp` | serial active-collision snapshot, canonical endpoint copy, contact-log schema and `supported:false` output |
| `cli` | `tests/cli_test.cpp` | end-to-end `delta`/`delta2d` CLI contract: overrides, recursive output dirs, frames/PVD/summary/contact logs, converter, failure summary, strict flags |
| `ui_api` | `ui/tests/test_server.py` (+ `fake_delta.py`; node tests when installed) | HTTP API shapes, scenarios/templates CRUD, uploads/path sandboxing, job queue/cancel/progress, calibration/validation/report, frontend pure unit tests |
| `ui_validation` | `tools/ui/run_validation_cases.py` + `examples/validation` | real-binary validation cases: sphere pile and two-sphere contact checks |

AMReX-only tests (when `DELTA_USE_AMREX=ON`): `grid_modes`,
`dem_phase1_amrex` (MPI gated). Opt-in thesis reference:
`thesis_grid`, `thesis_physics`. Optional UI tests (`ui_api`, `ui_validation`)
are registered by CMake only when `ui/tests` and
`tools/ui/run_validation_cases.py` + `examples/validation` exist at configure
time (FindPython3 interpreter, project-root working directory, `DELTA_BINARY`
pointing at `delta`).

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
   sort; persistent-cache matching/history integration runs serially around the
   parallel force pass; `parallel_test`, `persistent_parallel_determinism` and
   `integrated_scene` require bit-identical 1 vs N threads. Nested kernel
   parallel regions are suppressed by `omp_set_max_active_levels(1)`.
5. **Global ContactParams**: `params()` is process-wide; reset/change via
   `forces::setParams`. JSON scenarios always apply their `contact` block;
   legacy `.mbfcp` contact values remain opt-in via `--apply-scenario-contact`.
6. **Mass/obstacles**: obstacles store mass 0 (infinite); force path uses
   inverse mass 0 not `1/0`. Mesh obstacle inverse inertia is zeroed.
7. **Halo/epsilon units**: `getHaloDiameter` returns a diameter; sphere overlay
   checks in Engine pass halo diameters as radius arguments in some legacy
   paths — check units when changing broadphase reach.
8. **Mesh ownership**: `Object::setMesh(Mesh&)` stores a raw pointer without
   copying; `Object` destructor does not delete. Configuration lattice mesh
   allocations are intentionally not deleted by callers; `BodySpec::mesh` wraps
   fresh reads in `unique_ptr` until handed to `Object`; `LoadedScenario`
   keeps its `ownedMeshes` alive for the whole CLI run.
9. **Cache invalidation**: `Engine::getParticleRecords()` returns mutable
   records; after editing obstacle vertices call `invalidateObstacleBvh()`.
   The adaptive `GridCandidateCache` rebuilds on particle/free-list or obstacle
   count changes and relative-reference motion beyond `skin/2`; external flag
   or halo edits outside those checks require recreating the engine.
   Convex cache detects geometry hashes/pose changes but not all external
   metadata changes. Mesh pieces sharing a global body ID are never paired
   against each other (seam guard); decomposition itself is documented as
   blocked above.
10. **TBB/ISPC removed**: OpenMP + scalar fallback are the only shared-memory
    paths; dead `.ispc` prototypes were deleted (git history keeps them).
11. **Known approximations**: contact manifolds clip flat face-face pairs to at
    most four points (edge/vertex/sphere contacts remain single-point), mesh
    triangle contacts keep the zero-depth acceptance policy (manifold points
    derive depth from the clipped face-plane gap or convex EPA depth), and
    sphere inertia uses the exact analytic solid-sphere tensor. Flat manifold
    points share one face-plane depth (no normal-pressure redistribution), so
    robust static-friction tests pin translation with a zero inverse inertia;
    persistent history lives only in the serial Engine (the AMReX backend keeps
    the legacy instantaneous friction law). Rolling resistance uses the contact
    arm length as the sphere radius and the `isSphere` model flag. Dead legacy helpers
    (HumanInterface, OctTree, filter, box/point/gjk/tune detection, blender,
    MultiBodyObject) were removed.
12. **GPU offload switch**: `DELTA_ENABLE_GPU=OFF` must keep `src/dim3/backends/gpu/*.cpp`
    out of `delta3d_core`; `DELTA_ENABLE_GPU=ON` requires OpenMP and validates
    `DELTA_GPU_BACKEND=OPENMP`. `GpuDemEngine` is sphere-sphere only; it mirrors
    serial sphere contact/friction history and integration including walls, but
    host fallback (no device) is the only runtime path validated in this
    environment.

---

## 13. Where to change things

- **New narrowphase model**: add enum in `core/data/Meta.h`, implement kernel
  under `dim3/contact/detection/`, dispatch in `Engine::evaluateCandidates`
  (and AMReX if applicable), add tests, CLI mapping in `apps/dem3d/main.cpp`
  and the CLI.
- **New broadphase**: replace `rebuildCandidateCache`/`binnedCandidates` in
  `Engine.cpp`; keep canonical order, superset contract, and rebuild count;
  update `tests/broadphase_test.cpp`. GPU device kernels live under
  `src/dim3/backends/gpu/` and are gated by `DELTA_ENABLE_GPU`; extend
  `GpuDemEngine`/`GpuDemKernels.h` for sphere-only work and keep hardware/fallback
  tests in `tests/gpu_offload_test.cpp`.
- **New contact law**: edit `ContactParams.h` + `forces/forces.cpp`; update
  `SPEC.md` and physics tests.
- **New geometry/scenario**: `geometry/mesh|hull`, `world/scenario`; validate
  mass/radius/spacing in `configuration.cpp`.
- **New IO format**: `core/io/read.*`, `scenario.*` or `FrameStaging.*`; keep
  validation and failure throwing. Scenario JSON schema additions belong in
  `core/io/scenario.cpp` and `docs/UI-CONTRACT.md`.
- **Performance work**: profile first; see `docs/ROADMAP.md` (SIMD batching,
  dynamic dt subcycling, GPU cell-list broadphase/device scan and hardware
  benchmarking, AMReX multi-rank hierarchy). Keep benchmarks off dev
  containers; run on a benchmark machine.

See also `docs/SPEC.md` (contract), `docs/THESIS-MAPPING.md` (thesis coverage),
`docs/HISTORY.md` (historical OpenMP baseline), `docs/ROADMAP.md` (open work).
