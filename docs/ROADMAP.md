# Roadmap

Goal: someone who has never seen this repo can build it, run a scenario they care
about, trust the numbers, and read a frame in ParaView — without reading `docs/`.
Completed rows are removed; see `docs/ARCHITECTURE.md` for the detailed open list and
`docs/ARCHITECTURE.md` for how the code fits together.

## P0 — usability

| # | Goal | Why it blocks use today |
|---|---|---|
| 1 | **`delta` runs a scenario from the CLI** | `--help`, `--scenario auto|diagonal`, `--collision-model`, `--mode`, `--dt-source` exist. Still missing `--steps`, `--dt`, `--out`, `--save-every`; `steps` is a literal 10. |
| 3 | **One-command demo** | Build → run → view is split across README and `tools/report/`; the stale `state.pvsm` session was removed and a regenerated CLI-driven ParaView session + `make demo` equivalent is still missing. |
| 4 | **Regenerate benchmark/CI table** | Current campaign tables live in `docs/SOLVER-FINDINGS.md`; `tools/bench/run_all.sh` runs tests + benchmarks, but no CI gates speed/physics yet. |

## P1 — short term (usable by others)

| # | Goal | Notes |
|---|---|---|
| 6 | 2D and 3D take the same input format | `dem2d` is a flag set, `dem3d` reads `.mbfcp`; no shared scenario format. |
| 7 | `adaptive`/`reluctant` work on >1 rank | Single-rank only; needs AMReX multi-level pair list and cross-rank ghost exchange. |
| 8 | VTU output on the default path | `dem3d` still defaults to no frames; writer is not a CLI stride flag. |
| 10 | `--dt-source grid` becomes the default where safe | Controller is wired for adaptive/reluctant and rejected for nogrid/regular; still opt-in. |

## P2 — long term (thesis / performance)

| # | Goal | Notes |
|---|---|---|
| 11 | Multi-point contact manifolds | One contact per pair makes flat-face stacking unstable. |
| 12 | Chapter 3 hopper study | Hopper meshes exist; 1000-particle / 10–40-triangle symmetry metrics (`IEx/IEmass/Mx/Mm/Varx/Varm`) do not. |
| 13 | Cross-rank ghost exchange for the hierarchy | Other half of item 7. |
| 14 | SIMD batching (thesis 5.8 / Algorithm 7) | Compiler `omp simd` only; explicit AVX2/AVX-512 batch path and benchmarks still open. |
| 15 | GPU / partitioned contact (8.3) | Only after 7/13 give a correct parallel baseline. |

Additional open items (persistent contacts, offline convex decomposition,
dynamic-dt subcycling, threading/NUMA) are tracked in `docs/ARCHITECTURE.md`.

## Explicitly not planned

- More geometry formats. STL covers the shipped input; assimp handles the rest when present.
- A GUI. VTU/PVD output + ParaView can be the visualisation layer once a
  regenerated session/CLI frame flag exists.
- Reimplementing every thesis chapter; `docs/THESIS-MAPPING.md` is the source of truth.
