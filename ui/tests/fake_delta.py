#!/usr/bin/env python3
"""Tiny contract-conforming fake `delta` binary used by UI server unit tests."""
import json
import os
import signal
import sys
import time
from pathlib import Path


def parse_args(argv):
    opts = {}
    i = 0
    while i < len(argv):
        a = argv[i]
        if a.startswith("--") and i + 1 < len(argv):
            opts[a[2:]] = argv[i + 1]
            i += 2
        else:
            i += 1
    return opts


def write_vtu(path, step, vy, x=0.5):
    text = f'''<?xml version="1.0"?>
<VTKFile type="UnstructuredGrid" version="1.0" byte_order="LittleEndian">
  <UnstructuredGrid>
    <Piece NumberOfPoints="1" NumberOfCells="0">
      <Points>
        <DataArray type="Float64" NumberOfComponents="3" format="ascii">
          {x} 0.5 0.5
        </DataArray>
      </Points>
      <Cells>
        <DataArray type="Int64" Name="connectivity" format="ascii"></DataArray>
        <DataArray type="Int64" Name="offsets" format="ascii"></DataArray>
        <DataArray type="UInt8" Name="types" format="ascii"></DataArray>
      </Cells>
      <PointData Scalars="radius">
        <DataArray type="Float64" Name="velocity" NumberOfComponents="3" format="ascii">
          0 {vy} 0
        </DataArray>
        <DataArray type="Float64" Name="radius" format="ascii">0.02</DataArray>
      </PointData>
      <CellData></CellData>
    </Piece>
  </UnstructuredGrid>
</VTKFile>
'''
    path.write_text(text, encoding="utf-8")


def main(argv):
    opts = parse_args(argv)
    input_file = opts.get("input")
    if not input_file:
        sys.stderr.write("fake_delta: --input required\n")
        return 2
    scenario = json.loads(Path(input_file).read_text(encoding="utf-8"))
    ui = scenario.get("ui") if isinstance(scenario.get("ui"), dict) else {}
    if ui.get("fakeIgnoreSigterm"):
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
    if ui.get("fakeSleep"):
        time.sleep(float(ui["fakeSleep"]))
    if os.environ.get("UI_FAKE_FAIL") == "1" or ui.get("fakeFail"):
        sys.stderr.write("fake_delta: forced failure\n")
        return 1
    out = Path(opts.get("out", "frames"))
    out.mkdir(parents=True, exist_ok=True)
    summary_path = Path(opts["summary"]) if opts.get("summary") else None
    steps = int(opts.get("steps", scenario.get("solver", {}).get("steps", 3)))
    save_every = int(opts.get("save-every", scenario.get("output", {}).get("saveEvery", 0)))
    contact_every = int(opts.get("contact-log-every", scenario.get("output", {}).get("contactLogEvery", 0)))
    dashpot = float(scenario.get("contact", {}).get("dashpot", 0.5))
    # deterministic rebound metric for calibration (restitution = 2*dashpot)
    rebound = max(0.05, 2.0 * dashpot)
    frame_steps = set()
    if save_every > 0:
        frame_steps.add(0)
        for s in range(1, steps + 1):
            if s % save_every == 0 or s == steps:
                frame_steps.add(s)
    elif ui.get("fakeFrames"):
        frame_steps = {0, max(steps, 1)}
    frames = []
    for s in sorted(frame_steps):
        name = f"geometry_{s}.vtu"
        write_vtu(out / name, s, -1.0 if s == 0 else rebound)
        frames.append(name)
        if contact_every > 0 and (s % contact_every == 0 or s == steps):
            contacts = {
                "step": s, "time": s * float(scenario.get("solver", {}).get("dt", 1e-5)),
                "supported": True,
                "contacts": [{"a": 0, "b": 1, "position": [0.5, 0.49, 0.5],
                              "normal": [0.0, 1.0, 0.0], "depth": 0.001,
                              "triangleA": -1, "triangleB": -1, "featureA": -1,
                              "featureB": -1, "manifoldId": 0, "manifoldCount": 1,
                              "master": 0, "slave": 1}],
            }
            (out / f"contacts_{s}.json").write_text(json.dumps(contacts, indent=2), encoding="utf-8")
    if frames:
        pvd = '<?xml version="1.0"?>\n<VTKFile type="Collection" version="0.1" byte_order="LittleEndian">\n  <Collection>\n'
        for name in frames:
            step = name[len("geometry_"):-len(".vtu")]
            pvd += f'    <DataSet timestep="{step}" group="" part="0" file="{name}"/>\n'
        pvd += "  </Collection>\n</VTKFile>\n"
        (out / "geometry.pvd").write_text(pvd, encoding="utf-8")
    n_bodies = 0
    for b in scenario.get("bodies", []):
        if b.get("type") == "lattice":
            c = b.get("count", [1, 1, 1])
            n_bodies += int(c[0]) * int(c[1]) * int(c[2])
        else:
            n_bodies += 1
    summary = {
        "version": 1, "status": "ok", "name": scenario.get("name", "fake"),
        "scenarioFile": str(Path(input_file).resolve()),
        "backend": scenario.get("solver", {}).get("backend", "serial"),
        "mode": scenario.get("solver", {}).get("mode", "nogrid"),
        "collisionModel": scenario.get("solver", {}).get("collisionModel", "sphere"),
        "dt": float(scenario.get("solver", {}).get("dt", 1e-5)),
        "dtSource": scenario.get("solver", {}).get("dtSource", "fixed"),
        "steps": steps, "seed": int(scenario.get("solver", {}).get("seed", 0)),
        "particles": n_bodies, "obstacles": 0, "contacts": 3,
        "maxForce": 1234.5, "maxVelocity": abs(rebound), "finite": True,
        "wallTimeSeconds": 0.01, "frameCount": len(frames), "frames": frames,
        "pvd": "geometry.pvd" if frames else None,
        "contactLogSupported": True,
        "contactLogs": sorted(p.name for p in out.glob("contacts_*.json")),
        "binary": "delta", "buildVersion": "fake", "gitCommit": "fake", "error": "",
    }
    if summary_path:
        summary_path.parent.mkdir(parents=True, exist_ok=True)
        summary_path.write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(f"fake_delta: wrote {len(frames)} frames, {steps} steps")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
