# Delta UI workbench guide

The UI workbench is a **local, zero-install, browser-based workflow** for running
Delta DEM simulations and inspecting results. It is served by a Python 3
standard-library server (`ui/delta_ui/`) with a Vue 3 + Bootstrap 5 + Three.js
frontend (`ui/web/`, prebuilt into `ui/web/dist/`). The solver remains the C++
`delta` binary — the server launches it as a subprocess per run.

The UI is not an optional viewer bolted onto a CLI: it is the primary product
surface, built around **git-native JSON scenarios**, **trust-first calibration
and validation**, **contact explainability**, and **shareable reports**.

## Quick start

```sh
# 1. Build the C++ binaries (AMReX auto-enabled if installed; GPU optional)
cmake -S . -B builds/build_main -DCMAKE_BUILD_TYPE=Release
cmake --build builds/build_main -j
(cd builds/build_main && ctest)

# 2. Start the UI workbench (serves http://127.0.0.1:8765/)
tools/demo.sh
# or explicitly:
PYTHONPATH=ui python3 -m delta_ui \
    --binary builds/build_main/delta --workspace . --port 8765

# 3. Open the browser, load a template (Sphere pile / Hopper), press Run.
```

The frontend bundle is committed in `ui/web/dist/`, so `npm` is only needed when
changing the frontend (`cd ui/web && npm install && npm run build`); frontend
unit tests run with `cd ui/web && npm test` (8 tests, also invoked from `ui_api`
when Node + `node_modules` are present). There are no Python third-party
dependencies.

`tools/demo.sh` accepts extra server flags through the environment:
`DELTA_BINARY=/path/to/delta DELTA_UI_PORT=8765 tools/demo.sh`.

## Workflow

1. **Scenario** — pick a template or edit a scenario JSON: solver backend/mode/
   collision model, contact law and calibration fields, materials, bodies
   (sphere, mesh/STL or inline mesh, sphere lattice), output stride, STL upload.
   Every UI action writes a human-readable JSON scenario; the CLI and API use
   the same file. Save under `scenarios/<name>.json`, import/export JSON, or
   inspect the JSON tab.
2. **Run** — press Run; the server queues one job at a time, launches
   `delta --input <run>/scenario.json --out <run>/frames --summary
   <run>/summary.json ...`, streams the log, reports status/metrics and supports
   Cancel. Runs live in `output/ui/runs/<run-id>/`.
3. **Results** — timeline of VTU frames rendered with Three.js: point-only
   sphere bodies as instanced sphere glyphs (radius field), mesh bodies as
   triangles, colouring by speed or radius. Pick a frame step with contact logs
   to overlay contact points/normals and inspect position, normal, depth,
   triangle/feature IDs, manifold group and body IDs. Download individual
   frames or the `.pvd` collection for ParaView.
4. **Calibration** — pick a calibration template (`restitution_drop`,
   `inclined_plane`, `angle_of_repose`), choose the varied contact parameter
   and metric, run the sampled black-box sweep, compare residuals and apply the
   best parameter back to the scenario.
5. **Validation** — run `examples/validation/<case>` against the real binary;
   each case has `case.json` + `expected.json` checks and returns PASS/FAIL with
   actual values.
6. **Report** — every run exposes a self-contained HTML report with scenario
   JSON, summary metrics, provenance (binary/commit), frame/PVD/contact links,
   run log and validation-ready JSON; open/print/download it from the UI.

## Scenario JSON (version 1)

The binding schema and exact field names are in `docs/UI-CONTRACT.md`. Summary:

```json
{
  "version": 1, "name": "hopper_demo", "units": "SI",
  "domain": {"lo": [0, 0, 0], "hi": [1, 1, 1]},
  "gravity": {"enabled": true, "vector": [0, -9.8, 0]},
  "solver": {"backend": "serial", "mode": "nogrid",
             "collisionModel": "sphere", "dtSource": "fixed",
             "dt": 1e-5, "steps": 100, "seed": 42},
  "contact": {"spring": 200000, "dashpot": 0.5, "friction": 0.5,
              "frictionLaw": "persistent", "staticFriction": -1,
              "dynamicFriction": -1, "restitution": -1,
              "rollingFriction": 0, "youngModulus": 0,
              "characteristicSize": 0, "tangentialStiffness": 0,
              "stabilityFraction": 0.2},
  "materials": [{"id": "wood", "density": 20000}],
  "bodies": [
    {"type": "sphere", "id": 0, "radius": 0.02,
     "center": [0.3, 0.5, 0.5], "velocity": [0, 0, 0],
     "angularVelocity": [0, 0, 0], "material": "wood",
     "friction": true, "epsilon": 0.01},
    {"type": "mesh", "id": 1, "file": "assets/floor.stl", "scale": 1.0,
     "center": [0.5, 0, 0.5], "orientation": [1, 0, 0, 0],
     "kinematics": "static", "material": "wood", "friction": true,
     "epsilon": 0.01},
    {"type": "lattice", "shape": "grid", "idStart": 100,
     "count": [5, 5, 5], "origin": [0.36, 0.2, 0.36],
     "spacing": [0.036, 0.036, 0.036], "radius": 0.02,
     "jitter": 0.002, "material": "wood", "friction": true,
     "epsilon": 0.01}
  ],
  "output": {"saveEvery": 5, "contactLogEvery": 5, "summary": true}
}
```

Notes:

- Mesh bodies accept an STL `file` (ASCII/binary, resolved relative to the
  scenario; UI runs absolutize workspace-relative paths) or inline
  `vertices` + `triangles`. `kinematics` is `static` (obstacle) or `free`.
- Materials support only `id` and `density` (contact parameters are global
  under `contact`); unknown material keys are rejected.
- `orientation` is a quaternion `[w, x, y, z]` (default identity).
- `frictionLaw` is `persistent` (tangential spring/static friction, serial
  Engine default) or `legacy` (instantaneous Coulomb damping).
- Unknown keys are rejected with an actionable message. Duplicate body IDs are
  accepted by serial/GPU but rejected when `solver.backend == "amrex"` (the
  AMReX backend requires unique global IDs).
- `.mbfcp` legacy files still load through `--input file.mbfcp`; convert one to
  JSON with `delta --convert-mbfcp in.mbfcp --scenario-out out.json`.

## CLI (`delta`) UI-related flags

`--input FILE`, `--steps N`, `--dt S`, `--seed N`, `--out DIR`,
`--save-every N`, `--summary FILE`, `--contact-log-every N`,
`--convert-mbfcp IN --scenario-out FILE`. Existing flags
(`--backend`, `--mode`, `--collision-model`, `--dt-source`, `--scenario`,
`--apply-scenario-contact`) remain valid. Frames are `geometry_<step>.vtu`
plus `geometry.pvd`; summary is `<out>/summary.json`; contact snapshots are
`<out>/contacts_<step>.json`.

## Server API

Start: `PYTHONPATH=ui python3 -m delta_ui --binary <delta> --workspace <root>
--port 8765 [--host 127.0.0.1] [--allow-remote]`.

| Endpoint | Purpose |
|---|---|
| `GET /api/health` | server/binary/workspace/frontend status |
| `GET /api/templates` | examples templates (`examples/**/scenario.json`) |
| `GET/PUT/DELETE /api/scenarios[/<name>]` | saved scenarios under `scenarios/` |
| `POST /api/runs` | start run from `scenario`, `template` or `scenarioName` (+ `overrides`) |
| `GET /api/runs`, `GET /api/runs/<id>` | run list / status, log tail, summary, files |
| `POST /api/runs/<id>/cancel` | terminate the active run |
| `GET /api/runs/<id>/files/<path>` | workspace-sandboxed run artefacts |
| `GET /api/runs/<id>/report` | generated HTML report |
| `POST /api/uploads?name=floor.stl` | raw STL/asset upload to `assets/` (≤50 MB) |
| `POST /api/calibration/fit` | black-box parameter sweep/fit |
| `POST /api/validation/run` | run validation cases, PASS/FAIL checks |

Exact request/response shapes and the calibration/validation metadata formats
are in `docs/UI-CONTRACT.md` §5.

## Backend capability matrix

| Capability | Serial | AMReX | GPU |
|---|---|---|---|
| Sphere models | yes | yes | yes (`--backend gpu`, compile-time switch) |
| Convex/mesh/non-convex models | yes | rejected by app | rejected by app |
| MPI multi-rank | n/a | yes (np1/np2/np4 tested) | n/a |
| Frames/PVD/summary | yes | yes | yes |
| Contact logs (UI explainer) | **yes** | `supported:false` | `supported:false` |
| Persistent friction law | yes (default) | legacy law only | persistent sphere support |
| Duplicate body IDs | yes | rejected (aborts fail-fast) | yes |

## Calibration and validation cases

- `examples/calibration/<name>/scenario.json` + `calibration.json` define the
  metric (`restitution`, `finalSpeed`, `meanX`, `maxY` or `summary.<path>`),
  varied `contact` field, bounds, sample count, target and body index. The
  server only drives the real binary (black box), no duplicated physics.
- `examples/validation/<name>/case.json` is a scenario; `expected.json` holds
  `checks` against summary fields (`summary.contacts`, `summary.finite`,
  `summary.particles`, `summary.frameCount`, ...). The same evaluator powers
  `tools/ui/run_validation_cases.py --binary builds/build_main/delta`; the
  Python server/API tests run with
  `PYTHONPATH=ui python3 -m unittest discover -s ui/tests`.

## Security and limits

- Server binds `127.0.0.1` by default; remote binding requires `--allow-remote`.
- All file reads/writes resolve canonical paths inside the workspace; path
  traversal and symlink escapes are rejected; upload names are restricted to
  `[A-Za-z0-9._-]+` and bodies capped at 50 MB.
- Subprocesses use argument lists (no shell), one run at a time; Cancel sends
  SIGTERM to the child process group, then SIGKILL after a bounded grace period.
- UI/GPU limitations: the GPU backend validates only through the OpenMP host
  fallback in this container (no physical GPU); AMReX/GPU do not produce contact
  logs; the viewer renders points as sphere glyphs (no built-in obstacle meshes
  unless the backend wrote triangle cells); very large frame sets are served
  frame-by-frame (use the `.pvd` link for ParaView).

## Troubleshooting

- **Frontend not found** — build `cd ui/web && npm install && npm run build`
  (the committed `dist/` is already present in normal checkouts).
- **Binary not found** — pass `--binary` or build `builds/build_main/delta`;
  `GET /api/health` shows `binaryExists`.
- **Run fails immediately** — check `GET /api/runs/<id>` `logTail`, the scenario
  validation message in the UI toast, and `scenario.json` in the run directory.
- **Calibration shows empty metrics** — ensure the calibration scenario writes
  frames (`output.saveEvery > 0`) and the body at `bodyId` has frame velocities.
- **Port in use** — set `DELTA_UI_PORT=8766` or pass `--port`.
