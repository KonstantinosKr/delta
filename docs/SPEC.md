# Replication spec — thesis → AMReX

Source: K. Krestenitis, *Parallel Multiscale Contact Dynamics for Rigid Non-spherical
Bodies*, PhD thesis, Durham University, 2018 (184 pp.).
Local text: `/tmp/thesis.txt` (page markers `===== PAGE n =====`).

This file is the contract all modules implement. Keep the thesis vocabulary.

## 0. Common conventions

* Domain: unit cube `[0,1]^3`, AMReX `Geometry` with `BoxArray` covering it.
* A body's **real radius** is `rr = diameter / 2` (thesis 7.2). The engine stores
  `haloDiameter = (diameter + 2*epsilon) * 1.1` and `GridBody::reach =
  0.5*diameter + epsilon`; broadphase pre-checks use the halo radius/diameter
  consistently where noted, and the dt controller uses `GridBody::reach`.
* All geometry is in **world frame** when the narrowphase runs.
* Canonical pair ordering `i < j` everywhere.
* State is per simulation except the process-wide `ContactParams` store
  (`setParams`/`params`), which is the contact-law configuration.

## 1. Broadphase: four grid morphologies (thesis 6.3)

Level 0 cell edge is the domain edge (1.0); level `L` edge is
`h_L = h_0 / refine_factor^L` with `refine_factor = 3` (9 children in 2D,
27 in 3D). `max_level` is configurable (default 4).

**Body → level rule (thesis 6.1/6.3):** a body resides on the finest level `L`
such that `h_L >= size_slack * diameter`; if none qualifies, `L = max_level`.
This is the "drop" of 6.4.1. Bodies never sit in a cell smaller than themselves
(7.1, condition i).

### NoGrid
One mono-cell (thesis 6.3, "deteriorated space grid"): a single `Box` covering
the domain, all bodies binned there. Candidate pairs = all `N(N-1)/2` pairs.
This is the reference/oracle broadphase.

### Regular
Uniform refinement: every cell of every level `0..L_max` exists, where `L_max`
is the level of the *smallest* body (`size_min`). Bodies are binned on their own
level. Candidate pairs: within a level, a body is compared against bodies in the
same cell and the 13 forward half-stencil neighbour cells (26-neighbourhood,
each unordered cell pair visited once). Bodies on different levels are compared
via virtual inheritance (below). Cells with no bodies still exist and are still
traversed — that is the cost this variant pays.

### Adaptive
Only cells that matter exist. Build level by level:
1. Bin bodies on their natural level (rule above).
2. Mark a cell "active" when it holds >= 1 body (cell of the body's centre).
3. A coarse body must be visible to finer levels: every active cell at level
   `L+1` inherits as *virtual* every body from level `<= L` whose AABB (real
   radius) overlaps the cell's parent at level `L` (6.4.2, downward only).
4. Empty child cells are not created; if a level has no active cells it is not
   created at all (`refinements`/`coarsenings` count the deltas vs the previous
   build).

Candidate pairs per level: real-vs-real (same cell + half stencil) and
real-vs-virtual (the virtual body compared against occupants of the cell that
inherited it). Coarse-vs-coarse pairs are produced at the coarse level, never
duplicated at fine levels: a pair is emitted at the level of its *finest* member.

### Reluctant
Adaptive, with the refinement criterion of 6.3 replaced by:

> Refine the neighbourhood of a body only when the cell holds **at least two**
> bodies that are **approaching**, i.e. `v_BA < 0` with
> `v_BA = (v_B - v_A) · (c_B - c_A)` (closing pairs are negative).

Concretely, for each cell at each level: if it holds < 2 bodies, or all body
pairs in the cell+neighbourhood are separating (`v_BA >= 0`), the cell is *not*
refined (`cells_refused++` for refinable cells), and its bodies stay on the
coarser level — even if they are small enough to be dropped further. A cell is
refined when it holds a pair with `v_BA < 0` and `gap < approach_gap * h_L`
(gap = centre distance - radii sum). Rest (`|v_BA| <= 1e-12`) deliberately
counts as approaching so a static pile can refine; this is a documented
deviation from the strict sign test. This keeps the grid as coarse as possible
so `h_min` (and therefore `dt_max`, section 3) stays large.

### Candidate pair contract
`GridHierarchy::candidatePairs()` returns each unordered pair **at most once**,
sorted by `(i, j)`, and it must be a **superset of the true contact set**
(no false negatives) in every mode. Broadphase may be conservative (false
positives are fine, they are filtered by the halo-sphere test in the
narrowphase). `GridStats` reports `rawPairs`, `uniquePairs`, `cellPairs`
(`cell_pair_checks`), `virtualLinks`, `cellsTotal`, `cellsOccupied`, `cells`,
`levels`, `finestLevel`, `minCellEdge`, `refinements`, `coarsenings`,
`cellsRefused`/`refused`. The AMReX engine still uses its uniform neighbour list
for `NoGrid`/`Regular`; `GridHierarchy` provides the four morphologies for
direct/oracle tests and for `Adaptive`/`Reluctant`.

## 2. Narrowphase (thesis 5.4–5.6)

**Brute force (Algorithm 2).** For triangles `TA=(A,B,C)`, `TB=(D,E,F)`:
6 point-to-triangle distances (each vertex of one triangle against the other
triangle) + 9 segment-to-segment distances (each edge pair) = **15 geometric
evaluations**; the minimum is the answer; the pair `(P,Q)` of closest points is
returned. Robust by construction, cannot be vectorised (branching).

**Iterative / penalty solver (Algorithm 5, "An Iterative Method").** The
thesis solves the triangle distance as a constrained optimisation: barycentric
unknowns `x=(a,b,g,d)`, `x_pt = A + BA·a + CA·b`, `y_pt = D + ED·g + FD·d`,
minimise `f = |x_pt - y_pt|^2` subject to the six constraints
`{-a, -b, a+b-1, -g, -d, g+d-1} <= 0`. A penalty term
`P = f + rho·Σ max(0,h)^2` (eq. 5.1) is minimised by Newton iterations on the
perturbed Hessian `H = hf + rho·Dmax^T·Dmax + eps·I` (`hf` as in Algorithm 5,
`eps` regularises the singular/ill-conditioned Hessian), with a 4×4 Gaussian
elimination for the Newton direction, starting from `(1/3,1/3,1/3,1/3)`.
`certified == false` when the iteration cap (8) is hit or the solution leaves
the feasible region beyond penalty slack — that is the hybrid's fallback trigger.
`rho ≈ 1e10·s^2`, `eps ≈ 1e-6·s^2`, `tol ≈ 1e-14·s^2` with `s` the mean edge
length (thesis 5.5.2 tuning). Because the penalty allows a small excursion
outside the feasible set, the solver may return a slightly *shorter* distance
than the true one — this is expected and is why brute force remains the oracle.

**Hybrid (5.6).** Run the iterative solver first; if it does not certify, fall
back to brute force **for that pair** (`TriDist::fallback = true`,
`NarrowphaseStats::fallbacks++`). The hybrid must return bit-identical distances
to brute force in the unit tests (that is the robustness claim) while using the
iterative path for the majority of pairs.

**Contact decision.** Triangle pair `(a,b)` is in contact when the minimum
triangle-pair distance `d <= epsilonA + epsilonB` (touching counts). Normal is
`normalized(P - Q)`, oriented from B toward A (the master-A convention; the
second body's copy is negated). At `d == 0`, `hardenNormal` uses the triangle
winding/centroid direction, never the SoA coordinate slice. Contact point is
the midpoint of `(P,Q)`. Triangle contacts use a zero-depth/contact-only policy
(`depth = 0`; no constant epsilon pre-load), while sphere contacts use real
overlap `max(0, -gap)`. Signed penetration depth for triangle meshes is not yet
available at this layer.

Bounding-sphere filter before any triangle work (7.2: halos are an explicit
pre-check): reject when `|c_b - c_a| > halo_a + halo_b + margin`.

**Coplanar fast path and penalty boundary-aware (current).** The plain penalty
and hybrid wrappers pre-detect coplanar triangle pairs with a scale-relative
normal/plane-offset test; coplanar pairs are flagged before Newton and use
`bfSolver` (so coplanar walls avoid wasted penalty iterations and return exact
brute-force contacts). `CollisionModel::PenaltyBoundaryAware` is a separate
model: it uses interior penalty only when certified and strictly interior, and
otherwise solves exact vertex-face/edge-edge features plus a 2D coplanar/
parallel-face projection. See `docs/penalty-boundary-aware.pdf` for the full
mathematics and comparison.

**Convex / non-convex paths (current engine).** `CollisionModel::Convex`
classifies mesh bodies at load (`classifyConvexMesh`: closed connected manifold,
consistent half-edge winding, supporting face planes, `hullVertices`). Convex
mesh pairs use support-mapped GJK distance and EPA penetration
(`convex_narrowphase.*`), with `ConvexBody` restricted to welded hull corner
vertices; the reported normal is B→A and `depth` is EPA penetration. Non-convex
or mixed mesh pairs are pruned with `TriBvh` (raw triangle-AABB pairs plus
epsilon-expanded AABB queries) and tested with `bfSolver`, falling back to `bf`
when a tree is unavailable. Static obstacle meshes are indexed once in
`ObstacleBvh` (lazy build, rebuild on obstacle metadata/triangle-count changes
or `invalidateObstacleBvh()`) and queried for candidate wall triangles, with
triangle arrays filtered in ascending full-scan order. Sphere paths and the
wide-phase/contact rejection rules are unchanged.

## 3. Contact response and time integration

**Penalty model (2.3).** Normal force magnitude is the clamped linear spring–
dashpot law `fn = max(0, kn*depth + 2*dashpot*sqrt(kn*ma)*v_n)`; `dashpot = 0`
gives the pure linear penalty spring `fn = kn*depth` and `dashpot > 0` gives the
SpringDashpot response. Over a multi-point face manifold the per-point normal
stiffness and damping are divided by the active manifold point count
(`contactpoint::manifoldCount`), so a four-point face contact is not four times
stiffer than an edge contact. Tangential force follows the selected
`ContactParams::frictionLaw` (below) with magnitude clamped to the Coulomb cap
`mu*fn`, and is included in the torque `r x (f + ft)`. Obstacles have zero
inverse mass (`mass <= 0`), so reduced mass/dashpot uses the finite partner
mass. Apply equal-and-opposite forces at the contact point; under-relaxation
never changes the sign of `fn`.

**Friction laws (`ContactParams::frictionLaw`).**
* `PersistentTangentialSpring` (serial Engine default): a persistent
  per-pair contact cache (`contact_cache.*`) keyed by canonical `i<j` plus
  feature identity keeps tangential displacement `xi` in the contact tangent
  frame and normal-force history across steps. Each step integrates
  `dxi = vt*dt`, clamps `|xi| <= mu_s*fn/k_t`, and applies the stick force
  `-k_t*xi` while sticking, the slip force `mu_d*fn` along the slip direction
  when the cap is exceeded. `k_t = tangentialStiffness` (default `0.5*kn`).
* `LegacyVelocityDamping`: the historical instantaneous `-mu*fn*vt` damping;
  selectable for regression parity (AMReX/GPU parity tests pin this law; the
  AMReX and GPU paths have no persistent per-pair cache).

**Calibration (`ContactParams` Phase-3 inputs).** Sentinels (0 / negative) leave
the legacy numeric fields in charge, so an unconfigured run is bit-identical to
the historical law. Setting a physical field changes only that coefficient:
`youngModulus*characteristicSize -> kn` (`normalStiffnessFromYoung`),
`restitution <-> dampingRatio` (`dampingRatioFromRestitution`,
`restitutionFromDampingRatio`), `staticFriction`/`dynamicFriction` (fallback to
`friction`), and `rollingFriction` for spheres. The shared explicit stability
bound `dt <= stabilityFraction * sqrt(m_eff/kn)`
(`core::contactStabilityStep()`) is enforced by the serial Engine and seeded
into the chapter-7 `DtController` (`DtState::contactStiffness`,
`minEffectiveMass`, `stabilityFraction`).

**Integration (5.1).** Semi-implicit Euler:
`v += dt * f/m`, `x += dt * v`, `omega += dt * tau/I`.
The engine stores a rotation matrix with an exponential-map update and
re-orthonormalises it onto SO(3) after each update (the quaternion state form
in the reference tree is not the production representation).

**AABB walls (serial engine).** Position is clamped to `[lo+rr, hi-rr]` with
`rr = min(radius, 0.5*(hi-lo))`, obstacles skipped. Per axis, an approach speed
`<= max(1e-3, 2*|gravity[axis]|*dt)` is treated as resting: the normal velocity
is zeroed with no tangential damping or impulse. Faster impacts reflect normal
velocity with restitution `-0.5`, damp the other two velocity components by
`0.9` once, and record impulse `m * 1.5 * |v_n| / dt` into `_maxForceMagnitude`.

**Dynamic Δt (chapter 7, Algorithms 11–12).**
* `inc = 1.1`, `dt_min = 1e-4` (`DtState` default), `dt_max = h_min / (2 * inc * v_max)`. `_hMin` comes from the actual finest created hierarchy level (`GridHierarchy::minCellEdge()`).
* Pair state from the sign of `v_BA` (separation when `>= 0`).
* A **critical approach** is predicted by extrapolating both bodies by
  `pdt = dt * (1 + inc)`; if the halos then overlap, restrict
  `dt_local = 0.5 * gap / |v_BA|` (guard `|v_BA| > eps`).
* Global `dt` at the end of the step: if any critical pair, `dt = min(dt_local)`
  (never below `dt_min`); else `dt *= inc`; finally `dt = min(dt, dt_max)`.
  The controller is seeded once from the first step and self-advances; it is not
  reset every force pass. It is gated to `adaptive`/`reluctant` in the app.
* The dt must additionally respect the no-tunnelling rule of 7.1
  (iii): `v_max * dt <= 0.5 * h_min`.
* `NoGrid`/`Regular` currently use the AMReX uniform neighbour grid rather than
  the hierarchy controller; `--dt-source grid` is rejected for those modes. The
  hierarchy `NoGrid` oracle reports `minCellEdge = h0` for direct callers.

## 4. Validation protocol

1. **Narrowphase unit tests** (no AMReX): analytic configurations with known
   distances (vertex-face, edge-edge, parallel, coplanar, touching, penetrating,
   degenerate triangles) — brute force must match the analytic value to 1e-12,
   hybrid must match brute force exactly.
2. **Broadphase equivalence**: for every scenario/grid mode, the set of
   *contacts* (not just candidate pairs) after the narrowphase must equal the
   NoGrid+Brute reference set, `id_a,id_b` exact. Any missing contact is a hard
   failure; extra candidates are recorded as broadphase efficiency.
3. **Determinism**: same seed + same mode ⇒ identical diagnostics and contact
   counts, run twice.
4. **Performance**: report `unique_pairs`, `tri_pairs`, `contacts` per mode for
   the same scenario; the adaptive/reluctant modes must reduce candidate pairs
   versus NoGrid, and the reflected `dt` histogram must show the reluctant mode
   taking fewer, larger steps than the adaptive mode for the two-body test.
5. **Physics sanity**: two-body head-on collision conserves linear momentum to
   1e-10 and does not increase energy; resting contact does not sink through the
   floor beyond `depth ~ m*g/kn`.


## 5. Scenario JSON v1 and workbench outputs (current)

The CLI/UI integration contract is `docs/UI-CONTRACT.md`; the C++ side
implements:

* `delta` flags `--input/--scenario-file` (`.json` v1 or legacy `.mbfcp`),
  `--steps`, `--dt`, `--seed`, `--out` (recursively created),
  `--save-every`, `--summary`, `--contact-log-every`,
  `--convert-mbfcp`/`--scenario-out`, plus the existing solver/scenario flags.
  Unknown or malformed values exit 2; runtime/validation exceptions print
  `error: <what>` and exit 1 (both `delta` and `delta2d`).
* Version-1 scenario JSON: `domain`, `gravity`, `solver`, `contact` (mapped
  1:1 to `ContactParams`, `frictionLaw` `persistent|legacy`), `materials`,
  `bodies` (`sphere`; `mesh` from STL or inline `vertices`/`triangles` with
  `scale`/`center`/unit-quaternion `orientation`/`kinematics static|free`;
  `lattice` grid with deterministic seeded jitter), `output`. Unknown keys other
  than `ui`/`description`, non-finite numbers, invalid radii/dt/steps, bad
  material references, empty domains and unreadable meshes are rejected with
  the JSON path.
* `LoadedScenario` bodies use material density (default 20000) for derived
  mass; mesh mass/inertia are rescaled from the geometry to the material or
  explicit `mass`; static bodies have zero inverse mass/inertia.
* Frame output through `writeParticleGeometryToVTK` creates missing parent
  directories; `geometry.pvd` `timestep` for frame `k` is physical time
  `k*dt`. `saveEvery > 0` writes frame 0, every Nth completed step and the
  final step.
* `<out>/summary.json` (default when `--out`/`--summary` is set) records
  `status`, scenario/solver fields, counts, `contacts`, `maxForce`,
  `maxVelocity`, `finite`, wall time, frames/PVD, `contactLogSupported`,
  contact logs, binary/build provenance and `error`. A non-finite state exits
  non-zero and still writes `status:"failed"` + `error`.
* `<out>/contacts_<step>.json` snapshots the serial Engine's active collisions
  after each logged step (step 0, every Nth, final) as canonical endpoint pairs
  with position/normal/depth/feature/triangle/manifold/master/slave fields;
  AMReX and GPU emit `supported:false` with empty contacts.
* `--convert-mbfcp` writes the equivalent JSON scenario (inline mesh for
  CONVEXES); legacy `.mbfcp` input uses `readmbfcp` with epsilon 0.002.
