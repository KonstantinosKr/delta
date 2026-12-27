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
| 8 | VTU output on the default path | `dem3d` still defaults to no frames; writer is not a CLI stride flag. |
| 10 | `--dt-source grid` becomes the default where safe | Controller is wired for adaptive/reluctant and rejected for nogrid/regular; still opt-in. Subcycling of chapter 7 also remains open. |

## P2 — long term (thesis / performance)

| # | Goal | Notes |
|---|---|---|
| 12 | Chapter 3 hopper study | Hopper meshes exist; 1000-particle / 10–40-triangle symmetry metrics (`IEx/IEmass/Mx/Mm/Varx/Varm`) do not. |
| 14 | SIMD batching (thesis 5.8 / Algorithm 7) | `penaltySolverBlock` and `hybrid2d` are vectorised; general batch lanes over SoA pairs (AVX2/AVX-512 or optional xsimd), bit-identical to scalar, remain open. |
| 15 | GPU hardware validation and scale | OpenMP-target backend supports sphere, convex (device GJK/EPA + face manifolds) and triangle-soup BruteForce contacts and passes host-fallback tests; physical-GPU timing/validation, device BVH/AABB pruning, serial-equivalent mesh manifold clustering for triangle-soup contacts, mesh-obstacle/mixed parity, device-side contact compaction, cell-list/sort broadphase and larger-scale tuning remain open. |
| 17 | Offline convex decomposition for concave STL | Blocked: no reliable decomposition dependency and pieces sharing a body ID are not rigidly coupled; triangle-soup/BVH path remains. |
| 19 | AMReX contact-methodology parity | AMReX still runs the legacy instantaneous friction law; persistent contact cache, calibratable friction laws and scenario keys for `frictionLaw`/contact parameters are serial-engine only. |
| 20 | Broader performance and CI | SoA geometry, Morton/spatial sort, sweep-and-prune, AMReX `forcePassByPairs`/hierarchy improvements, threading/NUMA; benchmark-machine measurement and CI gate. |

## Explicitly not planned

- More geometry formats. STL covers the shipped input; assimp handles the rest when present.
- A GUI. VTU/PVD output + ParaView can be the visualisation layer once a
  regenerated session/CLI frame flag exists.
- Reimplementing every thesis chapter; `docs/THESIS-MAPPING.md` is the source of truth.
