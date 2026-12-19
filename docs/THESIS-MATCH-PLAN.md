# Faster + thesis-aligned plan

Input: the four review fan-out passes over the current working tree
(broadphase/dt, narrowphase/contact, physics/integration, scenario/IO/app/docs).
Goal: make `delta` **correct against the thesis contract first**, then **faster
on the paths the thesis actually measures** (chapters 5–8). Correctness fixes
come first because several current defects also destroy performance claims
(hybrid never falls back, dt controller never grows, no-grid/regular skip the
hierarchy).

Work top to bottom. Each item is done only when its acceptance check passes.

---

## P0 — make the measured path trustworthy

### 1. Truthful baseline (docs + reproducibility)
- Rewrite `docs/THESIS-MAPPING.md` against the current tree: it still points at
  deleted files (`include/contact/*`, `src/scenario/*`, `tests/test_scenario.cpp`),
  misdescribes the hopper geometry (the tree has `mesh/hopper.cpp`,
  `hopper.mbfcp`, `tests/hopper_fall_test.cpp`), and its reproduce commands fail.
- Make `docs/SPEC.md` self-consistent before using it as an oracle:
  - `v_BA` formula sign vs "negative = approaching";
  - normal direction `normalized(p - q)` vs "from a to b";
  - `margin` default vs engine epsilon skin; tri-contact `depth = margin - d` vs
    real penetration;
  - halo radius vs diameter units (`1.1*r` vs `(diameter+2ε)*1.1` passed as radius);
  - `dt_min` (1e-4 in SPEC/controller reference vs 1e-5 default vs `meta.dt/100`).
- Delete or mark stale `docs/RESULTS.md`; fix `README.md` (thesis-suite CMake
  default, nonexistent `geometry/loaders/`); correct `ROADMAP.md` evidence links
  and stale hopper/verify claims.
- Acceptance: every path, command and claim in `THESIS-MAPPING.md` resolves on
  the current tree; `ctest` command in README works.

### 2. Narrowphase match (thesis 5.4–5.6)
Files: `src/dim3/contact/detection/{bf,penalty,hybrid,contactpoint}.cpp`.
- Fix hybrid loop bounds: A must be walked/slotted with `numberOfTrianglesA`,
  never `numberOfTrianglesB` (current OOB read when `|B|>|A|`, missed contacts
  when `|A|>|B|`, OOB write in the TBB branch).
- Repair Algorithm 5 penalty solver to the SPEC: `rho ~ 1e10*s^2`,
  `delta ~ 1e-6*s^2` fixed (remove the per-iteration `1e4` growth), cap 8,
  certify on **feasibility + residual**, not on damped `|dx|`; never report a
  converged step while barycentric `x` is outside the simplex.
- Hybrid must fall back **per failing triangle pair** to brute force and be
  bit-identical to `bf`; wire `TriDist::fallback`/`NarrowphaseStats::fallbacks`.
  Remove the dead `failed` bookkeeping in `penalty()` and keep one boundary
  comparison (`<=`) across bf/penalty/hybrid.
- Fix `hardenNormal`: it currently reads SoA x-values as vertices (garbage
  normal + OOB). Use body centroids or real vertex triples, consistent `B->A`
  orientation; make `penalty()` emit a valid normal at `d == 0`.
- Set tri-tri contact `depth` from real overlap, not acceptance skin
  (`εA+εB - d` gives a permanent pre-load and non-monotonic force); align with
  the already-fixed sphere path.
- Acceptance: new direct tri-tri suite with unequal triangle counts, vertex-
  face/edge-edge/parallel/coplanar/touching/degenerate cases; bf vs hybrid
  distances bit-identical (`d<=ε` accepted), expected fallback rate recorded;
  no sanitizer OOB.

### 3. Contact physics and integration match (thesis 2.3, 5.1)
Files: `src/dim3/contact/forces/forces.{h,cpp}`, `src/dim3/dynamics/*`,
`src/core/BodySpec.h`, both backends.
- Friction: use **relative** contact velocity `vij`, actual
  `params().friction` (not `SFRICTIONGOLD` for spheres), Coulomb clamp to
  `±mu*fn`, and include friction in torque `arm x (f + ft)`.
- Normal force: clamp `fn >= 0`; separate `Penalty` (`fn = kn*depth`) from
  `SpringDashpot` (`kn*depth - gamma_n*v_n`) instead of always applying the
  damped law; fix negative normal force inside the epsilon shell.
- Obstacles: represent infinite mass (`invMass = 0`), do not compute
  `1/(1/mA + 1/0)` (currently kills wall damping); make sphere and mesh
  obstacles agree; fix uninitialized inverse inertia when `det == 0`; stop
  truncating density to `int`; reject/flag reversed-volume meshes.
- Boundaries: implement AABB wall/floor response (or remove `_boundary` and
  document floors as meshes). Make serial and AMReX agree on `meta.gravity`
  and `gravityVector`. Fix `getKineticEnergy` operator precedence and full
  inertia in rotational energy.
- Resolve the `SPEC` quaternion claim vs the engine's expmap: either add
  quaternion state + renormalisation or amend the spec/mapping to the actual
  integrator; add a long-run SO(3) drift check.
- Add the missing sign assertion: `dem_phase0_test` must require A at `x=0.47`
  move `-x` and B at `x=0.50` move `+x`; add wall-repulsion direction test.
- Acceptance: direction tests fail if the normal is inverted; no attractive
  contact in separation; friction cap/torque unit tests; serial vs AMReX parity
  with gravity off and on.

### 4. Broadphase and dynamic dt match (thesis 6.3–6.4, 7.1–7.2)
Files: `src/dim3/backends/amrex/{GridHierarchy,DtController,DemAmrexEngine}.*`,
`tests/{grid_modes_test,dt_controller_test}.cpp`.
- `GridHierarchy`:
  - expose the actual deepest created level / `minCellEdge`; `_hMin` is
    currently `cellEdge(stats().levels - 1)`, wrong when level 0 or an
    intermediate level is empty;
  - replace the ordered 27-cell loop with the forward 13-offset half-stencil;
    add the SPEC stats (`virtual_links`, `cells_total`, `cells_occupied`,
    `refinements`, `coarsenings`, `cells_refused`) and count `refused` only for
    refinable cells that fail the approach test;
  - document `maxReach` as pair reach (or derive `2*max body reach` inside);
  - implement NoGrid as a true mono-cell oracle and Regular as full levels
    `0..L_max` with downward virtual inheritance, instead of routing them to a
    single AMReX uniform neighbour grid; or explicitly change the contract and
    docs if the approximation is accepted.
- `DtController`:
  - do not call `setState(_config.dtState)` every force pass — it resets dt
    growth and probes with the wrong step;
  - seed once, let `dt *= inc` compound, compute decisions from the same step
    the engine will apply;
  - default `dtMin = 1e-4`; align backend overrides with SPEC;
  - use the documented halo radius (or amend D4/SPEC) consistently in gap and
    critical probe; confirm rest-vs-separation tolerance in SPEC/source;
  - wire the controller for **all** modes (NoGrid/Regular currently never
    update dt) or make `--dt-source grid` reject modes it cannot drive.
- Acceptance: direct hierarchy tests for candidate superset vs brute force,
  canonical order/dedup, stats, virtual inheritance, Reluctant separating vs
  approaching; engine multi-step `dynamicDt` growth/critical test; defaults
  asserted (`dtMin`, `dtMax`, `inc`).

### 5. Data, scenarios, IO, CLI blockers
- `Mesh`: initialise `_minBoundary/_maxBoundary` in every constructor/flatten
  path; `getBoundaryMin/MaxVertex()` currently returns uninitialised memory.
- Scenarios: fix zero mass/radius in `configuration.cpp`, duplicate global IDs
  (`index+1` for all bodies), and missing `setRad`/`setMass`; validate spacing/
  overlap or delete the unused path. Apply `BodySpec::mesh(size)` scaling or
  remove the false contract; make runtime mesh mass match `BodySpec` methods.
- CLI: `delta --help` must print usage and exit; reject unknown/missing-value
  flags (loop currently `a+1<argc` and ignores them); wire the thesis 7.3
  two-body diagonal scenario or point docs at the actual variant.
- IO: fix multi-component VTK `InsertNextTuple1` grouping; propagate failed
  writes; add VTK round-trip test or correct the claim; fix ASCII STL comment vs
  coalescing and reject partial trailing triangles.
- Acceptance: `delta --help`, bad-flag and missing-value checks; scene with
  spheres/meshes has unique IDs, nonzero mass, valid bbox; IO round-trip tests.

---

## P1 — performance work that matches the thesis

Start only after P0.2 and P0.4: optimizing a solver that silently returns wrong
answers or a dt controller that cannot advance measures nothing. The OpenMP
driver layer already exists and is measured in `docs/PARALLEL-PLAN.md` (hopper
~1.95x at 8 threads; triangle models 5–5.7x); keep that as the baseline.

### 6. Narrowphase Algorithm 7 batching + SIMD (thesis 5.6, 5.8)
- Implement batching in the hybrid so the penalty solve runs over SoA batches
  and falls back per failing lane (not per row/batch). Remove per-triangle heap
  allocations (`std::vector` scratch inside loops, `new contactpoint`).
- Optimize loop footprint / data layout (5.8): contiguous SoA, fixed-size
  scratch, no branch divergence in the hot triangle-pair loop.
- Add a portable SIMD path on the batched scalar kernels (or rebuild an
  optional ISPC target from scratch, since the old `.ispc` prototypes were
  removed): add a CMake opt-in build, verify bit-identical results against
  scalar `bf`/`penalty`/`hybrid`, then enable where available.
- Target: penalty/hybrid strictly faster than 15-primitive brute force on
  measured scenes, matching the thesis robustness claim (same answer, fallback
  rate reported).
- Acceptance: scalar vs SIMD/OpenMP contact sets and positions identical;
  benchmark ms/step by model with fallback ratio.

### 7. Broadphase speed and parallel scaling (thesis 6.3, 6.4, 8.2–8.3)
- Make hierarchy construction O(N) per level: currently every level re-scans all
  bodies and uses `std::map<Cell, vector>`; bin once, inherit only needed
  coarse bodies, and iterate occupied cells with a hash/sorted array.
- Avoid duplicate work across levels: emit coarse–coarse pairs once and use the
  virtual-link table (6.4.2); half-stencil cuts cell-pair checks ~2x.
- Cross-rank adaptive/reluctant: use AMReX multi-level pair lists / ghost
  exchange (ROADMAP 7 and 13) so the thesis' headline parallel result is
  runnable. Keep single-rank hierarchy as the cell-set builder.
- Remove serial bottlenecks identified in `PARALLEL-PLAN.md`: binned broadphase,
  serial collision-map merge, `addCollision`, force accumulation; use
  deterministic per-thread reductions/slots.
- Acceptance: candidate-pair superset equality at 1 vs N ranks; per-mode
  candidate/cell-pair/unique-pair counts and ms/step table; parallel speedup
  recorded.

### 8. Adaptive dt actually saves steps (thesis 7.1–7.2, Figure 7.3)
- After P0.4, make `--dt-source grid` the default where safe (ROADMAP 10).
- Report `dt` / `candidate_pairs` / `wall_time` over time in `tools/bench.py`
  on the two-body 7.3 and hopper setups so the controller is judged by steps and
  wall time, not just analytic unit tests.
- Acceptance: benchmark shows larger dt / fewer steps on separated scenes with
  no missed contacts, and critical-approach steps respect the local bound.

### 9. Benchmark gate in CI (ROADMAP 9)
- Repair `tools/bench/verify.sh` (it references deleted `build/contact_dem` and
  `tools/bench.py`), regenerate a small reproducible table (ms/step per model,
  contact counts, fallback counts), and gate PRs on tolerance bands.
- Keep `docs/PARALLEL-PLAN.md` and the new plan's results in sync with measured
  numbers; never reintroduce unreproducible `RESULTS.md` claims.

---

## P2 — close remaining thesis-completeness gaps

These are real thesis features, not just cleanup; schedule after P0/P1 so they
build on a correct, fast contact stack.

10. **Multi-point contact manifolds** (thesis 2.3.1): one deepest contact per
    pair makes flat-face stacking unstable; implement per-pair manifolds with
    contact-point de-duplication distance `min(h_A, h_B)` and accumulate over
    the contact set.
11. **Full inertia tensor** (thesis 5.1): replace scalar `0.4 m r^2` in
    `BodySpec`/sphere path with inertia from the triangulated geometry; add
    tests for non-spherical torque response.
12. **Hopper chapter 3 study**: wire the existing hopper meshes/`hopper.mbfcp`
    into a reproducible scenario with 10–40 triangle particles, mass variation,
    and symmetry metrics `IEx/IEmass/Mx/Mm/Varx/Varm` (Table 3.1); add overlap
    validation to the `scenarios::hopper` lattice path.
13. **Manycore pipeline** (thesis 8.1–8.4, Algorithms 13/15/16): triangle-mesh
    parallelisation, particle-pair parallelisation, producer–consumer grid
    exchange, grain-size study, asynchronous exchange; only after cross-rank
    broadphase is correct.
14. **Optional GJK path** (Appendix A.4 / Algorithm 14): out of scope for the
    Algorithm 5 replication; add only if the hybrid fallback data shows a need.
    Fix the existing `gjk.cpp` `delete` vs `new[]` UB or delete the dead file.

---

## Ordering summary

1. P0.1 docs contract (so tests assert the right thing)
2. P0.2 narrowphase (correctness + hybrid fallback)
3. P0.3 physics/integration
4. P0.4 broadphase + dt
5. P0.5 data/scenario/IO/CLI
6. P1.6 narrowphase SIMD/batching
7. P1.7 broadphase scaling + cross-rank
8. P1.8 adaptive dt benchmark
9. P1.9 CI benchmark gate
10. P2.10–14 thesis feature gaps
