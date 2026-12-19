# Roadmap

See `docs/THESIS-MATCH-PLAN.md` for the ordered correctness + performance plan
after the P0 review fixes (narrowphase, physics, grid/dt, data/IO/CLI).

Goal: someone who has never seen this repo can build it, run a scenario they care
about, trust the numbers, and read a frame in ParaView — without reading `docs/`.
Everything below is ordered by that test, not by thesis chapters.

Evidence links are to the current tree; when an item is done, delete the row.

## P0 — makes the repo usable at all

| # | Goal | Why it blocks use today | Evidence |
|---|---|---|---|
| 1 | **`delta` runs a scenario from the CLI** | Partly done: `--help`, `--scenario auto|diagonal` and unknown-flag rejection exist. Still missing `--steps`, `--dt`, `--out`, `--save-every`; `steps` is a literal 10. | `apps/dem3d/main.cpp` (`const int steps = 10`, `--scenario`, `printUsage`) |
| 2 | **Contact force direction is verified** | Direction sign test now lives in `tests/dem_phase0_test.cpp` (A left moves -x, B right moves +x; wall repulsion) and current normals are repulsive. Keep the regression assertion in CI. | `tests/dem_phase0_test.cpp`; `src/dim3/contact/forces/forces.cpp`; `src/dim3/contact/detection/sphere.cpp` |
| 3 | **One-command demo** | Build → run → view is split across README, `apps/dem3d/viz/state.pvsm` and `tools/`. A `make demo`-equivalent (`delta` + a ParaView session on the output) is what a new user actually needs first. | `README.md`, `apps/dem3d/viz/` |
| 4 | **`docs/RESULTS.md` is regenerable or deleted** | Now banner-marked STALE; still needs regeneration or deletion once `tools/bench/verify.sh` is fixed (`tools/bench/verify.sh` exists but is stale; `tools/verify.sh` is missing). | `docs/RESULTS.md`; `tools/bench/verify.sh` |
| 5 | **Narrowphase has a test** | Direct suite added: `tests/narrowphase_test.cpp` (wired as `delta_narrowphase_test`); still needs a build/run in CI and an unequal-shape parallel check. | `tests/narrowphase_test.cpp`; `CMakeLists.txt` |

## P1 — short term (usable by others)

| # | Goal | Notes |
|---|---|---|
| 6 | 2D and 3D take the same input format | `dem2d` is a flag set, `demo3d` reads `.mbfcp`. Writing a scenario twice kills the 2D app as a teaching/demo path. |
| 7 | `adaptive`/`reluctant` work on >1 rank | Currently single-rank only, so the thesis' headline parallel result is not reproducible. Needs AMReX's multi-level pair list; `GridHierarchy` stays as the cell-set builder. |
| 8 | VTU output on the default path | Frames are opt-in/absent in `dem3d` (`plotScheme = Never`); viz needs the writer to be a CLI flag with a stride, and one scenario that produces a viewable pile. |
| 9 | Benchmark table in CI | `tools/bench/` exists but nothing gates on it: no ms/step table, no contact-count regression, so speed and physics both drift unnoticed. |
| 10 | `--dt-source grid` becomes the default where it is safe | The controller exists and only tightens the stability limit; leaving it as a hidden flag invites users to pick an unstable `dt`. |

## P2 — long term (the project's actual thesis)

| # | Goal | Notes |
|---|---|---|
| 11 | Multi-point contact manifolds | One contact per pair makes flat-face stacking unstable. Needed for anything shaped like a real particle. |
| 12 | Triangulated wall geometry (hopper study) | Triangulated funnel/floor meshes and `input/dim3/hopper.mbfcp` already exist; the remaining gap is the thesis ch. 3 study: 1000 particles, 10–40 triangles, and symmetry metrics `IEx/IEmass/Mx/Mm/Varx/Varm`. |
| 13 | Cross-rank ghost exchange for the hierarchy | The other half of item 7: asynchronous exchange, ghosts overlapping several subdomains. |
| 14 | SIMD narrowphase (thesis 5.8) | Figures in `docs/RESULTS.md` show the penalty solver is *slower* than 15-primitive brute force here; batching/SoA is the only way that flips. Do it with a measured target, not speculatively. |
| 15 | GPU/partitioned contact (8.3 producer–consumer) | Only after 7 and 13 give a correct parallel baseline to compare against. |

## Explicitly not planned

- More geometry formats. STL covers the shipped input; assimp already handles the rest when present.
- A GUI. ParaView sessions in `apps/dem3d/viz/` are the visualisation layer.
- Reproducing every thesis chapter. `docs/THESIS-MAPPING.md` already marks the out-of-scope rows with the reason; keep that as the source of truth.

## Ordering rule

One item per PR, and no item starts before the one above it in the same block
unless it is orthogonal (5, 8, 9 are independent of 1–4). Items 1–3 are the whole
of "short term usability": everything else is a nice number in a table.
