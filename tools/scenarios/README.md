# Granulate scenario videos

The scenario set runs with `--collision-model hybrid` on
the adaptive grid (the `reluctant`/`nogrid`/`regular` modes remain available via
`GRIDS`). The hopper benchmark runs are `hopper_sph10000` (10 000 spheres) and
`hopper_gran1000` (1 000 granulates):

| scenario | setup |
|---|---|
| `floor100` | 5×4×5 lattice of 100 same-size granulates falling onto a flat floor (reduced from 1000 for runtime) |
| `floor1` | one granulate falling onto a flat floor |
| `diagonal2` | small (WOOD) + big (GRAPHITE, near-equal mass) granulate starting on opposite sides of the domain box, colliding and moving apart diagonally (zero friction: mesh-triangle contacts are dashpot-only) |
| `hopper_sph10000` | 10 000 spheres through the lifted compact-mouth hopper onto the floor (adaptive) |
| `hopper_gran1000` | 1 000 granulates through the lifted compact-mouth hopper onto the floor (adaptive) |
| `s_pipe` | 1 000 granulates dropped into a funnel that feeds an S-shaped vertical pipe (centreline `x = 0.10*sin(2*pi*t)`, y 0.95→0.24) and exit onto the floor |
| `s_pipe_10000` | 10 000 granulates through a larger S-shaped funnel/pipe onto the floor (GJK/EPA and hybrid comparison runs; heavy, not in `run_all.sh`) |
| `s_pipe_sph10000` | 10 000 analytic spheres on the same large S-shaped funnel/pipe (sphere/GJK/hybrid side-by-side comparison; heavy, not in `run_all.sh`) |

Large hopper videos: `hopper_sph10000` (10 000 analytic spheres, 20×25×20
lattice) and `hopper_gran1000` (1 000 granulates, 10×10×10 lattice) run the
full 0.6–0.72 s on the adaptive grid and render to
`output/videos/<scenario>.mp4` with a 1.20× camera zoom. Their exits are
narrowed below the lattice footprint so outer grains contact the funnel:
sphere hopper top 0.38×0.35 → exit 0.26×0.27; granulate hopper top 0.44×0.42
→ exit 0.32×0.34. Each has an outer safety shell (+0.02 m offset) so grains
cannot tunnel through a thin wall, the domain floor boundary matches the floor
plate (±0.30 within the ±0.32 plate), and particle IDs start at 10000 so they
cannot collide with obstacle IDs 0/1/2. `--no-dump` skips CSV output for timing:

```sh
OMP_NUM_THREADS=1 builds/build_main/granulate_scenarios \
  --scenario hopper_sph10000 --grid adaptive --out /tmp/t --no-dump
```

Build with:

```sh
cmake -S . -B builds/build_main -DCMAKE_BUILD_TYPE=Release -DDELTA_ENABLE_AVX2=ON
cmake --build builds/build_main -j
```

Run everything and render all videos (adaptive only, with the
`GridHierarchy` cell refinement drawn per frame and longer runs):

```sh
tools/scenarios/run_all.sh                 # 6 scenarios × adaptive
RENDER_ONLY=1 tools/scenarios/run_all.sh   # only re-encode existing CSV runs
```

Hopper solver comparison video (sphere vs GJK/EPA vs hybrid, three panels):
```sh
tools/scenarios/run_all_hopper.sh          # builds granulate_scenarios, then -> output/videos/hopper_all.mp4
```
`--collision-model` selects `sphere`, `convex`, or `hybrid` for each run.

Timeline defaults: `floor100` 20 000 steps, `floor1` 20 000, `diagonal2`
24 000, `hopper_sph10000` 3 600 at `dt=2e-4`, `hopper_gran1000` 6 000 at
`dt=1e-4`, `spring=2e3`, `s_pipe` 24 000 at `dt=5e-5`, `spring=2e3`,
`s_pipe_10000` and `s_pipe_sph10000` 6 000 at `dt=1e-4`. The hopper benchmark and `s_pipe` runs render ~500 frames
(~33 s at 15 fps) and clamp the domain floor boundary at y=0 so the pile stays
on the floor. Adaptive runs write `grid.csv`
(`frame,level,x,y,z,edge`), drawn as level-coloured wireframe cells with a
per-level count legend; the renderer zooms tighter (smaller floor/mouth and
padding).

Or one run by hand:

```sh
OMP_NUM_THREADS=1 builds/build_main/granulate_scenarios \
  --scenario floor100 --grid adaptive --out output/scenarios/floor100/adaptive
python3 tools/scenarios/render_scenarios.py \
  --dir output/scenarios/floor100/adaptive \
  --out output/videos/floor100.mp4
```

Outputs:

- `output/scenarios/<scenario>/<grid>/{walls,shapes,particles,grid}.csv` + `meta.txt`
- `output/videos/<scenario>.mp4` (one adaptive-grid video per scenario; the two hopper benchmark videos are `hopper_sph10000.mp4` and `hopper_gran1000.mp4`)
- `output/` and `*.mp4` are git-ignored

Latest 12-thread hopper timings on the contact-heavy narrow-exit scene
(`--no-dump`): `hopper_sph10000` **178.6 s → 89.1 s** and `hopper_gran1000`
**74.3 s → 67.4 s** after flattening collision storage/reusing buffers.

S pipe 10k three-way comparison (`s_pipe_sph10000` sphere, `s_pipe_10000`
convex/GJK and hybrid): 6 000 steps at `dt=1e-4` on 16 threads took 94.0 s
(sphere), 312.4 s (GJK/EPA) and 522.6 s (hybrid); the side-by-side video is
`output/videos/s_pipe_10000_gjk_hybrid_sphere.mp4` with times in
`output/videos/s_pipe_10000_wall_times.csv`.

Runner flags: `--scenario`, `--grid`, `--out`, `--collision-model sphere|convex|hybrid`,
`--steps N`, `--frame-every N`, `--dt S`, `--spring K`, `--friction MU`, `--no-dump`. The runner prints
`runtime:` and a `sections:` line (setup, engine build, broadphase, narrowphase,
forces, position, state); `plot_hopper_sections.py` renders the hopper section
charts from `docs/benchmarks/hopper_sections.csv`, and `plot_improvements.py`
renders the improvement explainer visuals. Defaults for the videos: `dt=2e-5`,
`spring=1e4`, `dashpot=0.5`, `friction=0.5` (per-scenario overrides above;
`spring=2e5` was too stiff for explicit-Euler piles).

Notes:

- The granulates are convex meshes from
  `delta::geometry::primitive::granulate::generateParticle` (fixed compact 8-point hull,
  same size per scenario, deterministic per-particle rotation).
- `nogrid` uses the serial uniform-cell grid; `regular`/`adaptive`/`reluctant`
  use `GridHierarchy` (obstacles paired separately), and all modes produce
  bit-identical CSV trajectories. Adaptive videos also overlay the occupied
  grid cells coloured by level (`L0` coarsest).
- Videos are rendered orthographically from the CSV: walls as shaded
  polygons, each granulate as its projected convex silhouette coloured by
  speed, plus title, grid, time and speed bar.
