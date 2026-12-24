# Roadmap

Goal: someone who has never seen this repo can build it, run a scenario they care
about, trust the numbers, and read a frame in ParaView — without reading `docs/`.
Completed rows are removed; see `docs/ARCHITECTURE.md` for how the code fits
together and `docs/SOLVER-FINDINGS.md` for the current benchmark picture.

## P0 — usability

| # | Goal | Why it blocks use today |
|---|---|---|
| 1 | **`delta` runs a scenario from the CLI** | `--help`, `--scenario auto|diagonal`, `--collision-model`, `--mode`, `--dt-source` exist. Still missing `--steps`, `--dt`, `--out`, `--save-every`; `steps` is a literal 10. |
| 3 | **One-command demo** | Build → run → view is split across README and `tools/report/`; the stale `state.pvsm` session was removed and a regenerated CLI-driven ParaView session + `make demo` equivalent is still missing. |
| 4 | **Regenerate benchmark/CI table** | Campaign numbers live in `docs/SOLVER-FINDINGS.md` and `tools/bench/run_all.sh` reproduces them; no CI gate on speed/physics yet. |

## P1 — short term (usable by others)

| # | Goal | Notes |
|---|---|---|
| 6 | 2D and 3D take the same input format | `dem2d` is a flag set, `dem3d` reads `.mbfcp`; no shared scenario format. |
| 7 | `adaptive`/`reluctant` work on >1 rank | Single-rank only; needs AMReX multi-level pair list and cross-rank ghost exchange. |
| 8 | VTU output on the default path | `dem3d` still defaults to no frames; writer is not a CLI stride flag. |
| 10 | `--dt-source grid` becomes the default where safe | Controller is wired for adaptive/reluctant and rejected for nogrid/regular; still opt-in. Subcycling of chapter 7 also remains open. |

## P2 — long term (thesis / performance)

| # | Goal | Notes |
|---|---|---|
| 11 | Multi-point contact manifolds | One contact per pair makes flat-face stacking unstable. |
| 12 | Chapter 3 hopper study | Hopper meshes exist; 1000-particle / 10–40-triangle symmetry metrics (`IEx/IEmass/Mx/Mm/Varx/Varm`) do not. |
| 13 | Cross-rank ghost exchange for the hierarchy | Other half of item 7. |
| 14 | Algorithm 7 batching beyond the penalty-block | SSE2/AVX2 `penaltySolverBlock` and `hybrid2d` are implemented and benchmarked; remaining work is general batch lanes over SoA pairs (optional xsimd/AVX-512), verified bit-identical to scalar. |
| 15 | GPU / partitioned contact (8.3) | Only after 7/13 give a correct parallel baseline. |
| 16 | Persistent contacts / warm-started Newton | Seed iteration *t* from the previous step's barycentric coordinates; per-pair cache keyed by triangle pair. |
| 17 | Offline convex decomposition for concave STL | Keep the triangle-soup/BVH path for non-convex assets and guard seam double contacts. |
| 18 | Full inertia tensor on every path | Mesh inertia is computed from simplex integration; some BodySpec/sphere paths still carry a scalar approximation. |
| 19 | Broader performance work | SoA particle geometry and fused pair-eval + force accumulation; Morton/spatial sort, AABB sweep-and-prune for polydisperse bodies, ellipsoidal stencil; collision-map merge/`addCollision`, AMReX `forcePassByPairs`/hierarchy build and reductions; threading plumbing (affinity/pinning, NUMA first-touch, persistent thread pool, tuned grains). |
| 20 | Benchmark-machine measurement and CI | Run `tools/bench/run_all.sh` on a dedicated benchmark machine, record results, add a CI gate. |

## Explicitly not planned

- More geometry formats. STL covers the shipped input; assimp handles the rest when present.
- A GUI. VTU/PVD output + ParaView can be the visualisation layer once a
  regenerated session/CLI frame flag exists.
- Reimplementing every thesis chapter; `docs/THESIS-MAPPING.md` is the source of truth.
