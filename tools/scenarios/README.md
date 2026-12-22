# Granulate scenario videos

Five triangulated-granulate scenarios run with `--collision-model hybrid` on
every broadphase grid (`nogrid`, `regular`, `adaptive`, `reluctant`):

| scenario | setup |
|---|---|
| `floor1000` | 10×10×10 lattice of same-size granulates falling onto a flat floor (1000) |
| `hopper1000` | 1000 same-size granulates dropped through an open funnel hopper onto a flat floor |
| `floor1` | one granulate falling onto a flat floor |
| `hopper1` | one granulate passing through a funnel hopper onto a flat floor |
| `diagonal2` | small (WOOD) + big (GRAPHITE, near-equal mass) granulate starting on opposite sides of the domain box, colliding and moving apart diagonally (zero friction: mesh-triangle contacts are dashpot-only) |

Build with:

```sh
cmake -S . -B builds/build_main -DCMAKE_BUILD_TYPE=Release -DDELTA_ENABLE_AVX2=ON
cmake --build builds/build_main -j
```

Run everything and render all videos:

```sh
tools/scenarios/run_all.sh                 # 5 scenarios × 4 grids
RENDER_ONLY=1 tools/scenarios/run_all.sh   # only re-encode existing CSV runs
```

Or one run by hand:

```sh
OMP_NUM_THREADS=1 builds/build_main/granulate_scenarios \
  --scenario floor1000 --grid adaptive --out output/scenarios/floor1000/adaptive
python3 tools/scenarios/render_scenarios.py \
  --dir output/scenarios/floor1000/adaptive \
  --out output/scenarios/floor1000/floor1000_adaptive.mp4
```

Outputs:

- `output/scenarios/<scenario>/<grid>/{walls,shapes,particles}.csv` + `meta.txt`
- `output/scenarios/<scenario>/<scenario>_<grid>.mp4`
- `output/videos/<scenario>.mp4` (canonical `nogrid` copies)

Runner flags: `--scenario`, `--grid`, `--out`, `--steps N`, `--frame-every N`,
`--dt S`, `--spring K`. Defaults for the videos: `dt=2e-5`,
`spring=1e4`, `dashpot=0.5`, `friction=0.5` — the default `spring=2e5` was
too stiff for 1000-particle explicit-Euler piles at this step.

Notes:

- The granulates are convex meshes from
  `delta::geometry::primitive::granulate::generateParticle` (fixed compact 8-point hull,
  same size per scenario, deterministic per-particle rotation).
- `nogrid` uses the serial uniform-cell grid; `regular`/`adaptive`/`reluctant`
  use `GridHierarchy` (obstacles paired separately), and the four modes
  produce bit-identical CSV trajectories.
- Videos are rendered orthographically from the CSV: walls as shaded
  polygons, each granulate as its projected convex silhouette coloured by
  speed, plus title, grid, time and speed bar.
