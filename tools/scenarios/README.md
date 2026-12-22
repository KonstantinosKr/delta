# Granulate scenario videos

Five triangulated-granulate scenarios run with `--collision-model hybrid` on
the adaptive grid (the `reluctant`/`nogrid`/`regular` modes remain available via
`GRIDS`):

| scenario | setup |
|---|---|
| `floor100` | 5×4×5 lattice of 100 same-size granulates falling onto a flat floor (reduced from 1000 for runtime) |
| `hopper100` | 5×4×5 lattice of 100 same-size granulates dropped through a lifted open funnel hopper onto a flat floor |
| `floor1` | one granulate falling onto a flat floor |
| `hopper1` | one granulate passing through a lifted funnel hopper onto a flat floor |
| `diagonal2` | small (WOOD) + big (GRAPHITE, near-equal mass) granulate starting on opposite sides of the domain box, colliding and moving apart diagonally (zero friction: mesh-triangle contacts are dashpot-only) |

Large hopper videos: `hopper_sph10000` (10 000 analytic spheres, 20×25×20
lattice, default 2 200 steps at `dt=2e-4`) and `hopper_gran1000` (1 000
granulates, 10×10×10 lattice, default 4 400 steps at `dt=1e-4`, `spring=5e3`).
Both run the full 0.44 s on the adaptive grid and render to
`output/videos/<scenario>.mp4`; `--no-dump` skips CSV output for timing runs:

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
tools/scenarios/run_all.sh                 # 5 scenarios × adaptive
RENDER_ONLY=1 tools/scenarios/run_all.sh   # only re-encode existing CSV runs
```

The scenario timeline defaults are now longer: `floor100` 20 000 steps,
`hopper100` 22 000 (hopper lifted to topY=0.50/bottomY=0.28), `floor1` 20 000,
`hopper1` 20 000 (topY=0.42/bottomY=0.28), `diagonal2` 24 000. Adaptive runs also
write `grid.csv` (`frame,level,x,y,z,edge`), which the
renderer draws as level-coloured wireframe cells with a per-level count legend.

Or one run by hand:

```sh
OMP_NUM_THREADS=1 builds/build_main/granulate_scenarios \
  --scenario floor100 --grid adaptive --out output/scenarios/floor100/adaptive
python3 tools/scenarios/render_scenarios.py \
  --dir output/scenarios/floor100/adaptive \
  --out output/scenarios/floor100/floor100_adaptive.mp4
```

Outputs:

- `output/scenarios/<scenario>/<grid>/{walls,shapes,particles,grid}.csv` + `meta.txt`
- `output/videos/<scenario>.mp4` (one adaptive-grid video per scenario; includes `hopper_sph10000` and `hopper_gran1000`)

Runner flags: `--scenario`, `--grid`, `--out`, `--steps N`, `--frame-every N`,
`--dt S`, `--spring K`. Defaults for the videos: `dt=2e-5`,
`spring=1e4`, `dashpot=0.5`, `friction=0.5` — the default `spring=2e5` was
too stiff for 100-particle explicit-Euler piles at this step.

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
