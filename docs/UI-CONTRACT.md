# UI workbench contract (Phase 0–4 implementation)

This file is the single integration contract between the C++ CLI/IO lane and
the Python/Vue UI lane on branch `ui-workbench`.

## 1. `delta` CLI additions (3D app)

Existing flags stay unchanged. New flags:

| Flag | Meaning |
|---|---|
| `--input FILE` | Scenario file path. `.json` uses the new JSON scenario loader; `.mbfcp` uses the legacy reader. Resolves asset paths relative to the scenario file. Mutually exclusive with `--scenario diagonal` (input wins). |
| `--scenario-file FILE` | Alias of `--input`. |
| `--steps N` | Positive integer step count (overrides scenario / legacy hardcoded 10). |
| `--dt S` | Positive step size (overrides scenario). |
| `--seed N` | Non-negative integer; seeds the built-in sphere pile / lattice jitter and is recorded in the summary. |
| `--out DIR` | Output directory, created recursively. Frames, PVD, summary and contact logs go here. |
| `--save-every N` | N > 0 writes frame 0, every Nth completed step, and the final step. 0 disables frames. Default 0 when `--out` is omitted; if `--out` is given and flag omitted use 0 unless scenario sets `output.saveEvery`. |
| `--summary FILE` | Summary JSON path. If omitted and `--out` is set, write `<out>/summary.json`. |
| `--contact-log-every N` | N > 0 writes `<out>/contacts_<step>.json` at the matching frames/steps. 0 disables (default). Serial engine only; AMReX/GPU record `contactLogSupported:false`. |
| `--convert-mbfcp IN` | Read legacy `.mbfcp` and write JSON scenario to `--scenario-out FILE` (no simulation). |
| `--scenario-out FILE` | Output path for `--convert-mbfcp`. |

Unknown flags/values still exit 2 with a message. Both `delta` and `delta2d`
wrap main in `try/catch`, print `error: <what>` to stderr and exit 1 (no abort
core dump).

Frames are written through `delta::core::io::writeParticleGeometryToVTK`:
`<out>/geometry_<step>.vtu` and `<out>/geometry.pvd`. The PVD `timestep` for
frame `k` is physical time `k * dt` (or the cumulative time passed by the app).
The writer must create missing parent directories.

## 2. Scenario JSON schema (version 1)

```json
{
  "version": 1,
  "name": "hopper_100",
  "description": "optional",
  "units": "SI",
  "domain": { "lo": [0.0, 0.0, 0.0], "hi": [1.0, 1.0, 1.0] },
  "gravity": { "enabled": true, "vector": [0.0, -9.8, 0.0] },
  "solver": {
    "backend": "serial",
    "mode": "nogrid",
    "collisionModel": "sphere",
    "dtSource": "fixed",
    "dt": 1e-5,
    "steps": 100,
    "seed": 42
  },
  "contact": {
    "spring": 200000.0,
    "dashpot": 0.5,
    "friction": 0.5,
    "frictionLaw": "persistent",
    "staticFriction": -1.0,
    "dynamicFriction": -1.0,
    "restitution": -1.0,
    "rollingFriction": 0.0,
    "youngModulus": 0.0,
    "characteristicSize": 0.0,
    "tangentialStiffness": 0.0,
    "stabilityFraction": 0.2
  },
  "materials": [
    { "id": "wood", "density": 20000.0 }
  ],
  "bodies": [
    { "type": "sphere", "id": 0, "radius": 0.02, "center": [0.3, 0.5, 0.5],
      "velocity": [0.0, 0.0, 0.0], "angularVelocity": [0.0, 0.0, 0.0],
      "material": "wood", "friction": true, "epsilon": 0.01, "mass": 0.0 },
    { "type": "mesh", "id": 1, "file": "assets/floor.stl", "scale": 1.0,
      "center": [0.5, 0.0, 0.5], "orientation": [1.0, 0.0, 0.0, 0.0],
      "kinematics": "static", "material": "wood", "friction": true,
      "epsilon": 0.01 },
    // Alternative inline mesh (used by the .mbfcp converter for CONVEXES):
    // { "type": "mesh", "id": 2, "vertices": [[x,y,z], ...],
    //   "triangles": [[a,b,c], ...], "kinematics": "static", ... }
    { "type": "lattice", "shape": "grid", "idStart": 100,
      "count": [10, 10, 10], "origin": [0.2, 0.2, 0.2],
      "spacing": [0.04, 0.04, 0.04], "radius": 0.02, "jitter": 0.004,
      "velocity": [0.0, 0.0, 0.0], "angularVelocity": [0.0, 0.0, 0.0],
      "material": "wood", "friction": true, "epsilon": 0.002 }
  ],
  "output": { "dir": "output/ui_run", "saveEvery": 10,
              "contactLogEvery": 0, "summary": true }
}
```

Notes:

- `orientation` is a unit quaternion `[w, x, y, z]`; default identity if
  omitted. `mass <= 0` / omitted derives mass from the material density
  (`material.density` or `contact`/default 20000 when no material ref).
- `materials` entries support only `id` and `density`; contact parameters are
  global under `contact` (unknown material keys are rejected).
- `mesh.kinematics`: `"static"` (obstacle, zero inverse mass) or `"free"`.
  `file` is STL (ASCII/binary), resolved relative to the scenario directory;
  alternatively `vertices` + `triangles` define the mesh inline (the `.mbfcp`
  converter uses this for `CONVEXES` bodies).
- `lattice` is a grid of spheres: `count[i]` bodies per axis at
  `origin + index*spacing` plus deterministic uniform jitter in
  `[-jitter, +jitter]`; IDs start at `idStart`. `jitter` defaults 0.
- `contact` fields map 1:1 to `core::ContactParams`; `frictionLaw` is
  `"persistent"` or `"legacy"` (default persistent). Sentinels (`-1`) keep
  defaults.
- Unknown keys are a validation error (except a top-level `"description"` and
  optional UI metadata under `"ui"`, which C++ ignores). Finite numbers,
  positive radii/dt/steps, valid material references, non-empty domain, and
  loadable mesh files are validated with clear messages.
- Duplicate body ids: accepted by serial/GPU (shared-ID seam pieces), but
  validation rejects them when `solver.backend == "amrex"` (HTTP 400 / CLI
  error), matching the backend's unique-id requirement.

## 3. Run summary JSON (`<out>/summary.json`)

```json
{
  "version": 1,
  "status": "ok",
  "name": "hopper_100",
  "scenarioFile": "/abs/path/scenario.json",
  "backend": "serial",
  "mode": "nogrid",
  "collisionModel": "sphere",
  "dt": 1e-5,
  "dtSource": "fixed",
  "steps": 100,
  "seed": 42,
  "particles": 1027,
  "obstacles": 2,
  "contacts": 562,
  "maxForce": 1234.5,
  "maxVelocity": 2.3,
  "finite": true,
  "wallTimeSeconds": 0.42,
  "frameCount": 11,
  "frames": ["geometry_0.vtu", "geometry_10.vtu"],
  "pvd": "geometry.pvd",
  "contactLogSupported": true,
  "contactLogs": ["contacts_0.json"],
  "binary": "delta",
  "buildVersion": "dev",
  "gitCommit": "unknown",
  "error": ""
}
```

`gitCommit`/`buildVersion` come from optional CMake compile definitions
(`DELTA_GIT_COMMIT`, `DELTA_BUILD_VERSION`) or fall back to `"unknown"`/`"dev"`.
On a finite-state failure the app exits non-zero and still writes the summary
(if `--summary`/`--out` given) with `status:"failed"` and `error`.

## 4. Contact log JSON (`<out>/contacts_<step>.json`)

```json
{
  "step": 10,
  "time": 0.0001,
  "supported": true,
  "contacts": [
    { "a": 0, "b": 1, "position": [0.5, 0.49, 0.5],
      "normal": [0.0, 1.0, 0.0], "depth": 0.001,
      "triangleA": 3, "triangleB": -1, "featureA": 7, "featureB": -1,
      "manifoldId": 0, "manifoldCount": 4, "master": 0, "slave": 1 }
  ]
}
```

Serial engine snapshot after each logged step (canonical endpoint copy is
acceptable; UI dedupes by unordered `(a,b)` only for display and keeps all
manifold points). `supported:false` with empty contacts is written for
backends/models that cannot expose contacts (AMReX/GPU) so the UI can explain
the limitation. Never log duplicates from both endpoints if easy; if both
endpoint copies are logged, include fields as-is and let UI group.

## 5. Python server + Vue frontend layout

```
ui/
  delta_ui/
    __init__.py  __main__.py  server.py  jobs.py  scenarios.py
    calibration.py  report.py  security.py
  web/
    package.json  vite.config.js  index.html
    src/ (Vue 3 SFCs, Bootstrap 5, three.js viewer + ASCII VTU/PVD parser)
    dist/ (built static bundle committed so UI runs without npm)
  tests/
    test_server.py  fake_delta.py
```

Server: Python 3 standard library only (`http.server.ThreadingHTTPServer`,
`urllib`, `subprocess`, `json`, `zipfile` unused). CLI:

```sh
python3 -m ui.delta_ui --binary builds/build_main/delta --workspace . --port 8765
```

(or `PYTHONPATH=ui python3 -m delta_ui ...`); serve `ui/web/dist` at `/`,
API under `/api/`. Full API surface per plan:

- `GET /api/health`, `/api/templates`, `/api/scenarios`, `/api/runs`
- `GET/PUT/DELETE /api/scenarios/<name>`
- `POST /api/runs` `{scenario|scenarioName, overrides?}` → run id
- `GET /api/runs/<id>` status (`queued|running|succeeded|failed|cancelled`),
  progress (parsed from summary/contact logs or stdout), log tail, summary
- `POST /api/runs/<id>/cancel`
- `GET /api/runs/<id>/files/<path>` safe workspace-constrained file serving
  (frames, PVD, summary, contact logs, report)
- `GET /api/runs/<id>/report` generated HTML report
- `GET /api/templates/<name>`; template files live under
  `examples/<name>/scenario.json` (and assets relative to that dir)
- `POST /api/calibration/fit` `{template, metric, bounds?}` → black-box
  parameter sweep; returns `runs` (sample value/metric/runId/error), `best`
  (value/metric/error/contact), and echoed `metric`/`vary`/`target`; `examples/calibration/` templates: restitution drop,
  inclined plane, angle of repose.
- `POST /api/validation/run` runs `examples/validation/*/case.json` +
  `expected.json` and returns pass/fail table.

Security: bind `127.0.0.1` by default; `--host 0.0.0.0` requires
`--allow-remote`; canonical-path check every served/read/written file under the
workspace; reject `..`/absolute escapes/symlinks outside; upload filenames
sanitized and size-limited (e.g. 50 MB); `subprocess` arg list, never shell;
per-workspace single-worker run queue with cancel (terminate then kill).

Run directory: `<workspace>/output/ui/runs/<run-id>/` containing
`scenario.json`, `run.json` (server metadata/provenance/server log),
`summary.json` (CLI), `frames/geometry_*.vtu`, `frames/geometry.pvd`,
`frames/contacts_*.json`, `report.html`.

### API response shapes (binding)

- `GET /api/health` → `{"ok":true,"binary":"/abs/delta","binaryExists":true,"workspace":"/abs/ws","uiDist":true,"version":"1"}`.
- `GET /api/templates` → `{"templates":[{"name":"spheres","title":"Sphere pile","description":"...","scenario":{...},"calibration":{...}|omitted}]}` (calibration flows include their `calibration.json` metadata).
- `GET /api/scenarios` → `{"scenarios":[{"name":"...","description":"...","scenario":{...}}]}` (saved JSON under `<workspace>/scenarios/<name>.json`).
- `GET/PUT /api/scenarios/<name>`: GET returns `{"name":"...","scenario":{...}}`; PUT body `{"scenario":{...}}` validates JSON shape (version 1, objects/arrays) and atomically saves; returns same shape. `DELETE` → `{"ok":true}`.
- `POST /api/runs` body `{"scenario":{...}}` OR `{"scenarioName":"..."}` OR `{"template":"..."}`, optional `"overrides":{"contact":{...},"solver":{...}}` (shallow-merged into scenario sections) → 202 `{"runId":"...","status":"queued"}`. The server resolves relative mesh `file` paths against the workspace root (or a trusted template/case directory, preferring it for template/calibration/validation runs, and allowing absolute paths under the configured examples root) and rejects escapes before writing the per-run scenario.
- `GET /api/runs` → `{"runs":[{"runId":"...","status":"...","scenarioName":"...","createdAt":"ISO","summary":{...}|null}]}` newest first.
- `GET /api/runs/<id>` → `{"runId":"...","status":"queued|running|succeeded|failed|cancelled","progress":0.0,"scenarioName":"...","createdAt":"...","startedAt":"...|null","finishedAt":"...|null","exitCode":0|null,"error":"","logTail":["line",...],"summary":{...}|null,"files":{"frames":["geometry_0.vtu",...],"pvd":"geometry.pvd|null","contactLogs":["contacts_0.json",...],"report":"report.html"}}` (`progress` is an additive 0–100 estimate parsed from the run log/frames).
- `POST /api/runs/<id>/cancel` → `{"ok":true,"status":"cancelled"}` (no-op ok if already finished).
- `GET /api/runs/<id>/files/<path>` serves files inside the run directory only (path-sandboxed); 404 for missing.
- `GET /api/runs/<id>/report` returns generated HTML report.
- `POST /api/uploads?name=<safe-filename>` raw request body (max 50 MB) writes `<workspace>/assets/<filename>` and returns `{"ok":true,"path":"assets/<filename>"}`. Filenames restricted to `[A-Za-z0-9._-]+`, extension `.stl` preferred; overwrite allowed; no path components.
- `POST /api/calibration/fit` body `{"template":"restitution_drop","metric":"summary.maxForce","vary":"dashpot","bounds":[0.1,0.9],"samples":5,"target":800,"bodyId":0}` → `{"runs":[{"value":0.1,"metric":...,"runId":"...","error":null}],"best":{"value":...,"metric":...,"error":...,"contact":{...}}}`. Server reads `examples/calibration/<template>/calibration.json` when fields omitted; varies `contact.<vary>` across `samples` evenly spaced values, runs the CLI with scenario overrides, extracts metric: named metrics `restitution` (frame velocities of `bodyId`: max upward speed after bounce / initial downward speed), `finalSpeed` (last-frame speed of `bodyId`), `meanX` (last-frame x of `bodyId`), `maxY`; fallback `summary.<dotpath>` supported via `"metric":"summary.maxForce"`. Black-box only (no physics duplicated).
- `POST /api/validation/run` body optional `{"cases":["name",...]}` → `{"cases":[{"name":"...","passed":true,"checks":[{"path":"...","op":"...","expected":...,"actual":...,"passed":true,"message":""}],"runId":"..."}]}`. Cases live in `examples/validation/<case-name>/case.json` + `expected.json` where `expected.json` is `{"checks":[{"path":"summary.contacts","op":"ge|gt|le|lt|eq|approx","value":1,"tolerance":0.0}]}`. `tools/ui/run_validation_cases.py` uses the same evaluator module and exits 0/1.
- Any API error: HTTP 4xx/5xx with `{"error":"message"}`.

Frontend: **Vue 3 + Bootstrap 5 + Three.js** (vendored in built `dist/`;
Vite build; no runtime CDN). Views: Scenario editor (templates, material
cards, sphere/mesh/lattice bodies, STL drag-drop/upload, solver/contact/output
controls, JSON view/save/import/export), Run monitor (start/cancel/progress/log
tail/metrics), Results (3D points/triangles, timeline playback, scalar
coloring by speed/radius, click/inspect contacts from contact logs with
normal/position/depth/feature/manifold display and backend-limitation notice),
Calibration wizard (test selection, runs, fitted params, residual chart, apply
to scenario), Validation page (case pass/fail table), Report page (HTML report
download/open + provenance + frame/PVD links). Use Bootstrap layout/components
(navbar, tabs/nav pills, cards, forms, tables, modals/toasts, buttons, badges).

## 6. Examples, tests, packaging

- `examples/hopper/`: vertical template with scenario JSON and mesh assets (STL
  generated/checked in); small enough for UI demo.
- `examples/spheres/`: quick 5x5x5 (125) sphere pile demo.
- `examples/calibration/`: restitution_drop, inclined_plane, angle_of_repose
  scenario JSON + calibration metadata.
- `examples/validation/`: `sphere_pile` and `two_spheres` cases with
  `expected.json` checks; runner reused by ctest `ui_validation`.
- Python unit tests under `ui/tests/` (fake-binary HTTP/API and process tests)
  run via ctest `ui_api`; ctest `ui_validation` runs `tools/ui/run_validation_cases.py`
  against the built `delta` binary; frontend pure unit tests live in
  `ui/web/tests/` (`cd ui/web && npm test`) and are invoked from `ui_api` when
  node + `ui/web/node_modules` are present (skipped otherwise).
- `cmake --install` rules install `delta`, `delta2d`, public headers/lib, UI
  package + `delta-ui` launcher; `Dockerfile` runs the UI server; `CMakePresets.json`
  for Release/AMReX/GPU.
- Docs: `docs/UI-GUIDE.md` (workflow + schema reference + backend matrix +
  security/troubleshooting), README UI-first Quick Start + `make demo` /
  `tools/demo.sh`, ARCHITECTURE §app/IO/UI, TODO/ROADMAP updates, README
  Major updates entry dated 2026-12-28; `docs/VERSIONS.md` is generated by
  `tools/docs/update_changelog.py` when commits enter `master`.
