# Roadmap

Goal: someone who has never seen this repo can build it, run a scenario they care
about, trust the numbers, and read a frame in ParaView — without reading `docs/`.
Completed rows are removed; see `docs/ARCHITECTURE.md` for the detailed open list and
`docs/ARCHITECTURE.md` for how the code fits together.

## P0 — usability

| # | Goal | Why it blocks use today |
|---|---|---|
| 1 | **`delta` runs a scenario from the CLI** | Delivered: `--input/--steps/--dt/--seed/--out/--save-every/--summary/--contact-log-every` and the UI workbench scenario workflow. |
| 3 | **One-command demo** | Delivered: `tools/demo.sh` starts the browser UI workbench, template scenarios and built VTU/PVD viewer. |
| 4 | **Regenerate benchmark/CI table** | Current campaign tables live in `docs/SOLVER-FINDINGS.md`; `tools/bench/run_all.sh` runs tests + benchmarks; CI gates speed/physics remain open. |

## P1 — short term (usable by others)

| # | Goal | Notes |
|---|---|---|
| 6 | 2D and 3D take the same input format | JSON scenario format + CLI flags shipped for 3D/UI; `dem2d` still uses its flag set. |
| 8 | VTU output on the default path | Delivered: `--out DIR --save-every N` writes VTU/PVD + summary/contact logs; dem2d defaults remain. |
| 10 | `--dt-source grid` becomes the default where safe | Controller is wired for adaptive/reluctant and rejected for nogrid/regular; still opt-in. |

## P2 — long term (thesis / performance)

| # | Goal | Notes |
|---|---|---|
| 12 | Chapter 3 hopper study | Hopper meshes exist; 1000-particle / 10–40-triangle symmetry metrics (`IEx/IEmass/Mx/Mm/Varx/Varm`) do not. |
| 14 | SIMD batching (thesis 5.8 / Algorithm 7) | Compiler `omp simd` only; explicit AVX2/AVX-512 batch path and benchmarks still open. |
| 15 | GPU / partitioned contact (8.3) | Correct multi-rank hierarchy baseline now exists; GPU/partitioned contact remains open. |

Additional open items (offline convex decomposition, AMReX persistent-contact/
calibration parity, dynamic-dt subcycling, threading/NUMA) are tracked in
`docs/ARCHITECTURE.md`.

## Explicitly not planned

- More geometry formats. STL covers the shipped input; assimp handles the rest when present.
- A desktop CAD/CFD GUI suite. The browser UI workbench (`tools/demo.sh`, Vue 3
  + Bootstrap 5 + Three.js, VTU/PVD + ParaView export) is the visualisation and
  workflow layer; full CAD responsivity/CFD coupling is not planned here.
- Reimplementing every thesis chapter; `docs/THESIS-MAPPING.md` is the source of truth.
