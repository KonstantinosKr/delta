"""HTTP-level tests for the Delta UI server using a fake delta binary."""

from __future__ import annotations

import copy
import json
import os
import shutil
import subprocess
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

from delta_ui import calibration
from delta_ui.jobs import JobManager
from delta_ui.security import SecurityError
from delta_ui.server import UIApp, create_server

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
FAKE_BINARY = HERE / "fake_delta.py"


def http_request(port, method, path, body=None, raw=None, headers=None):
    url = f"http://127.0.0.1:{port}{path}"
    data = raw
    hdrs = dict(headers or {})
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json")
    req = urllib.request.Request(url, data=data, method=method, headers=hdrs)
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            return resp.status, resp.headers.get("Content-Type", ""), resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.headers.get("Content-Type", ""), exc.read()


def json_request(port, method, path, body=None, raw=None, headers=None):
    code, ctype, data = http_request(port, method, path, body, raw, headers)
    try:
        parsed = json.loads(data.decode("utf-8"))
    except Exception:
        parsed = data.decode("utf-8", errors="replace")
    return code, parsed


def write_test_vtu(path, vy, x=0.5):
    path.write_text(f'''<?xml version="1.0"?>
<VTKFile type="UnstructuredGrid" version="1.0" byte_order="LittleEndian">
  <UnstructuredGrid>
    <Piece NumberOfPoints="1" NumberOfCells="0">
      <Points>
        <DataArray type="Float64" NumberOfComponents="3" format="ascii">
          {x} 0.5 0.5
        </DataArray>
      </Points>
      <PointData Scalars="radius">
        <DataArray type="Float64" Name="velocity" NumberOfComponents="3" format="ascii">
          0 {vy} 0
        </DataArray>
      </PointData>
    </Piece>
  </UnstructuredGrid>
</VTKFile>
''', encoding="utf-8")


class UIServerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="delta_ui_test_"))
        cls.workspace = cls.tmp / "workspace"
        cls.workspace.mkdir()
        if (ROOT / "examples").is_dir():
            shutil.copytree(ROOT / "examples", cls.workspace / "examples")
        else:
            cls.workspace.joinpath("examples").mkdir()
        dist = cls.tmp / "dist"
        dist.mkdir()
        (dist / "index.html").write_text("<html><body><div id=app>ok</div></body></html>", encoding="utf-8")
        (dist / "assets").mkdir()
        (dist / "assets" / "app.js").write_text("console.log('ok')", encoding="utf-8")
        cls.app = UIApp(cls.workspace, str(FAKE_BINARY),
                        examples_dir=cls.workspace / "examples", dist_dir=dist)
        cls.server = create_server(cls.app, "127.0.0.1", 0)
        cls.port = cls.server.server_address[1]
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        try:
            cls.app.jobs.shutdown()
        except Exception:
            pass
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def request(self, method, path, body=None, raw=None, headers=None):
        return http_request(self.port, method, path, body, raw, headers)

    def jsonreq(self, method, path, body=None, raw=None, headers=None):
        return json_request(self.port, method, path, body, raw, headers)

    def wait_run(self, run_id, timeout=15):
        deadline = time.time() + timeout
        while time.time() < deadline:
            code, info = self.jsonreq("GET", f"/api/runs/{run_id}")
            self.assertEqual(code, 200)
            if info["status"] in ("succeeded", "failed", "cancelled"):
                return info
            time.sleep(0.05)
        self.fail(f"run {run_id} did not finish")

    def test_health_templates_static(self):
        code, health = self.jsonreq("GET", "/api/health")
        self.assertEqual(code, 200)
        self.assertTrue(health["ok"])
        self.assertTrue(health["binaryExists"])
        self.assertTrue(health["uiDist"])
        code, templates = self.jsonreq("GET", "/api/templates")
        self.assertEqual(code, 200)
        by_name = {t["name"]: t for t in templates["templates"]}
        self.assertIn("spheres", by_name)
        self.assertIn("calibration/restitution_drop", by_name)
        cal = by_name["calibration/restitution_drop"].get("calibration")
        self.assertIsInstance(cal, dict)
        self.assertEqual(cal.get("vary"), "dashpot")
        code, one = self.jsonreq("GET", "/api/templates/spheres")
        self.assertEqual(code, 200)
        self.assertEqual(one["name"], "spheres")
        self.assertEqual(one["scenario"]["name"], by_name["spheres"]["scenario"]["name"])
        code, one = self.jsonreq("GET", "/api/templates/calibration/restitution_drop")
        self.assertEqual(code, 200)
        self.assertEqual(one["name"], "calibration/restitution_drop")
        code, err = self.jsonreq("GET", "/api/templates/does-not-exist")
        self.assertEqual(code, 404)
        code, _, data = self.request("GET", "/")
        self.assertEqual(code, 200)
        self.assertIn(b"id=app", data)
        code, _, data = self.request("GET", "/assets/app.js")
        self.assertEqual(code, 200)
        self.assertIn(b"console.log", data)

    def test_scenarios_crud_and_validation(self):
        scenario = json.loads((self.workspace / "examples" / "spheres" / "scenario.json").read_text())
        code, saved = self.jsonreq("PUT", "/api/scenarios/my_scene", {"scenario": scenario})
        self.assertEqual(code, 200)
        self.assertTrue(saved["ok"])
        code, fetched = self.jsonreq("GET", "/api/scenarios/my_scene")
        self.assertEqual(code, 200)
        self.assertEqual(fetched["scenario"]["name"], scenario["name"])
        code, listed = self.jsonreq("GET", "/api/scenarios")
        self.assertIn("my_scene", {s["name"] for s in listed["scenarios"]})
        bad = dict(scenario)
        bad["unknownKey"] = 1
        code, err = self.jsonreq("PUT", "/api/scenarios/bad", {"scenario": bad})
        self.assertEqual(code, 400)
        self.assertIn("unknown scenario key", err["error"])
        code, deleted = self.jsonreq("DELETE", "/api/scenarios/my_scene")
        self.assertEqual(code, 200)
        code, _ = self.jsonreq("GET", "/api/scenarios/my_scene")
        self.assertEqual(code, 404)

        invalid_cases = []
        c = copy.deepcopy(scenario)
        c["solver"]["steps"] = 0
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["contact"]["bogus"] = 1
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["gravity"]["bogus"] = 1
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["materials"][0]["bogus"] = 1
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["bodies"][0]["bogus"] = 1
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["output"]["bogus"] = 1
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["materials"] = []
        invalid_cases.append(c)  # body still references material "wood"
        c = copy.deepcopy(scenario)
        del c["version"]
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["solver"]["backend"] = "amrex"
        c["bodies"] = [
            {"type": "lattice", "idStart": 0, "count": [2, 1, 1],
             "origin": [0.2, 0.2, 0.2], "spacing": [0.1, 0.1, 0.1],
             "radius": 0.02},
            {"type": "sphere", "id": 1, "radius": 0.02, "center": [0.5, 0.5, 0.5]},
        ]
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["solver"]["backend"] = "amrex"
        c["bodies"] = [
            {"type": "sphere", "radius": 0.02, "center": [0.4, 0.5, 0.5]},
            {"type": "sphere", "id": 0, "radius": 0.02, "center": [0.6, 0.5, 0.5]},
        ]
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["bodies"][0]["radius"] = 10 ** 400
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["gravity"] = None
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["solver"]["steps"] = 2 ** 31
        invalid_cases.append(c)
        c = copy.deepcopy(scenario)
        c["materials"][0]["young"] = 1e9
        invalid_cases.append(c)  # unsupported material contact field
        for i, c in enumerate(invalid_cases):
            code, err = self.jsonreq("PUT", f"/api/scenarios/bad_{i}", {"scenario": c})
            self.assertEqual(code, 400, f"invalid case {i} accepted: {err}")
            self.assertIn("error", err)
        ok_empty = copy.deepcopy(scenario)
        ok_empty["materials"] = []
        ok_empty["bodies"] = [{"type": "sphere", "id": 0, "radius": 0.02,
                               "center": [0.5, 0.5, 0.5], "material": ""}]
        code, saved_empty = self.jsonreq("PUT", "/api/scenarios/empty_mat", {"scenario": ok_empty})
        self.assertEqual(code, 200, saved_empty)
        self.jsonreq("DELETE", "/api/scenarios/empty_mat")

    def test_upload_and_traversal(self):
        payload = b"solid test\nendsolid test\n"
        code, upload = self.jsonreq("POST", "/api/uploads?name=floor.stl", raw=payload,
                                    headers={"Content-Type": "application/octet-stream"})
        self.assertEqual(code, 200)
        self.assertEqual(upload["path"], "assets/floor.stl")
        self.assertTrue((self.workspace / "assets" / "floor.stl").is_file())
        code, err = self.jsonreq("POST", "/api/uploads?name=../evil.stl", raw=payload,
                                 headers={"Content-Type": "application/octet-stream"})
        self.assertEqual(code, 400)
        self.assertFalse((self.tmp / "evil.stl").exists())

    def test_run_lifecycle_files_report(self):
        scenario = json.loads((self.workspace / "examples" / "spheres" / "scenario.json").read_text())
        scenario["ui"] = {"fakeSleep": 0}
        scenario["solver"]["steps"] = 3
        scenario["output"] = {"dir": "output/ui_run", "saveEvery": 1, "contactLogEvery": 1, "summary": True}
        code, started = self.jsonreq("POST", "/api/runs", {"scenario": scenario})
        self.assertEqual(code, 202)
        run_id = started["runId"]
        info = self.wait_run(run_id)
        self.assertEqual(info["status"], "succeeded")
        self.assertEqual(info["summary"]["status"], "ok")
        self.assertTrue(info["summary"]["finite"])
        self.assertIn("geometry_0.vtu", info["files"]["frames"])
        self.assertIn("contacts_0.json", info["files"]["contactLogs"])
        self.assertEqual(info["files"]["pvd"], "geometry.pvd")
        self.assertEqual(info["progress"], 100.0)
        code, _, data = self.request("GET", f"/api/runs/{run_id}/files/frames/geometry_0.vtu")
        self.assertEqual(code, 200)
        self.assertIn(b"VTKFile", data)
        code, _, html = self.request("GET", f"/api/runs/{run_id}/report")
        self.assertEqual(code, 200)
        self.assertIn(b"Delta DEM run report", html)
        self.assertIn(run_id.encode(), html)
        self.assertTrue((self.app.jobs.run_dir(run_id) / "report.html").is_file())
        code, _, file_html = self.request("GET", f"/api/runs/{run_id}/files/report.html")
        self.assertEqual(code, 200)
        self.assertIn(b"Delta DEM run report", file_html)
        code, err = self.jsonreq("GET", f"/api/runs/{run_id}/files/../../etc/passwd")
        self.assertIn(code, (400, 404))
        self.assertNotIn(b"root:", err if isinstance(err, bytes) else json.dumps(err).encode())
        code, runs = self.jsonreq("GET", "/api/runs")
        self.assertIn(run_id, {r["runId"] for r in runs["runs"]})

    def test_run_cancel(self):
        scenario = json.loads((self.workspace / "examples" / "spheres" / "scenario.json").read_text())
        scenario["ui"] = {"fakeSleep": 10}
        code, started = self.jsonreq("POST", "/api/runs", {"scenario": scenario})
        self.assertEqual(code, 202)
        run_id = started["runId"]
        deadline = time.time() + 5
        while time.time() < deadline:
            code, info = self.jsonreq("GET", f"/api/runs/{run_id}")
            if info["status"] in ("running", "succeeded", "failed", "cancelled"):
                break
            time.sleep(0.05)
        code, cancelled = self.jsonreq("POST", f"/api/runs/{run_id}/cancel")
        self.assertEqual(code, 200)
        self.assertEqual(cancelled["status"], "cancelled")
        deadline = time.time() + 5
        while time.time() < deadline:
            code, info = self.jsonreq("GET", f"/api/runs/{run_id}")
            if info["status"] == "cancelled" and info.get("finishedAt"):
                break
            time.sleep(0.05)
        self.assertEqual(info["status"], "cancelled")

    def test_cancel_escalates_and_unblocks_queue(self):
        old_grace = self.app.jobs.cancel_grace
        self.app.jobs.cancel_grace = 0.2
        try:
            scenario = json.loads((self.workspace / "examples" / "spheres" / "scenario.json").read_text())
            stuck = copy.deepcopy(scenario)
            stuck["ui"] = {"fakeSleep": 10, "fakeIgnoreSigterm": True}
            code, started = self.jsonreq("POST", "/api/runs", {"scenario": stuck})
            self.assertEqual(code, 202)
            stuck_id = started["runId"]
            deadline = time.time() + 5
            while time.time() < deadline:
                with self.app.jobs._lock:
                    running = self.app.jobs._procs.get(stuck_id) is not None
                if running:
                    break
                time.sleep(0.02)
            self.assertTrue(running, "stuck run never got a process")

            follow = copy.deepcopy(scenario)
            follow["ui"] = {"fakeSleep": 0}
            follow["solver"]["steps"] = 1
            code, started = self.jsonreq("POST", "/api/runs", {"scenario": follow})
            self.assertEqual(code, 202)
            follow_id = started["runId"]

            code, cancelled = self.jsonreq("POST", f"/api/runs/{stuck_id}/cancel")
            self.assertEqual(code, 200)
            self.assertEqual(cancelled["status"], "cancelled")

            info = self.wait_run(stuck_id, timeout=8)
            self.assertEqual(info["status"], "cancelled")
            self.assertIsNotNone(info["finishedAt"])
            info2 = self.wait_run(follow_id, timeout=8)
            self.assertEqual(info2["status"], "succeeded")
        finally:
            self.app.jobs.cancel_grace = old_grace

    def test_cancel_race_immediately_after_start(self):
        old_grace = self.app.jobs.cancel_grace
        self.app.jobs.cancel_grace = 0.2
        try:
            scenario = json.loads((self.workspace / "examples" / "spheres" / "scenario.json").read_text())
            scenario["ui"] = {"fakeSleep": 10, "fakeIgnoreSigterm": True}
            code, started = self.jsonreq("POST", "/api/runs", {"scenario": scenario})
            self.assertEqual(code, 202)
            run_id = started["runId"]
            code, cancelled = self.jsonreq("POST", f"/api/runs/{run_id}/cancel")
            self.assertEqual(code, 200)
            self.assertEqual(cancelled["status"], "cancelled")
            info = self.wait_run(run_id, timeout=8)
            self.assertEqual(info["status"], "cancelled")
            deadline = time.time() + 2
            while time.time() < deadline:
                with self.app.jobs._lock:
                    if run_id not in self.app.jobs._procs:
                        break
                time.sleep(0.02)
            with self.app.jobs._lock:
                self.assertNotIn(run_id, self.app.jobs._procs)
        finally:
            self.app.jobs.cancel_grace = old_grace

    def test_workspace_symlink_dirs_rejected(self):
        tmp = Path(tempfile.mkdtemp(prefix="delta_ui_symlink_"))
        ws = tmp / "workspace"
        ws.mkdir()
        (ws / "examples").mkdir()
        outside = tmp / "outside"
        outside.mkdir()
        dist = tmp / "dist"
        dist.mkdir()
        (dist / "index.html").write_text("<html>ok</html>", encoding="utf-8")
        os.symlink(outside, ws / "assets")
        os.symlink(outside, ws / "scenarios")
        app = UIApp(ws, str(FAKE_BINARY), dist_dir=dist)
        server = create_server(app, "127.0.0.1", 0)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            port = server.server_address[1]
            code, _ = json_request(port, "POST", "/api/uploads?name=floor.stl",
                                   raw=b"solid test\nendsolid test\n",
                                   headers={"Content-Type": "application/octet-stream"})
            self.assertEqual(code, 400)
            self.assertFalse((outside / "floor.stl").exists())
            scenario = {"version": 1, "solver": {"steps": 1},
                        "bodies": [{"type": "sphere", "id": 0, "radius": 0.01,
                                    "center": [0.5, 0.5, 0.5]}]}
            code, err = json_request(port, "PUT", "/api/scenarios/escaped", {"scenario": scenario})
            self.assertEqual(code, 400)
            self.assertFalse((outside / "escaped.json").exists())
        finally:
            server.shutdown()
            server.server_close()
            shutil.rmtree(tmp, ignore_errors=True)

        # A symlinked runs_root (or output dir) must also be rejected.
        tmp2 = Path(tempfile.mkdtemp(prefix="delta_ui_runs_"))
        ws2 = tmp2 / "workspace"
        ws2.mkdir()
        outside2 = tmp2 / "outside"
        outside2.mkdir()
        os.symlink(outside2, ws2 / "output")
        try:
            with self.assertRaises(SecurityError):
                JobManager(ws2, str(FAKE_BINARY))
        finally:
            shutil.rmtree(tmp2, ignore_errors=True)

    def test_restitution_metric_uses_peak_upward_speed(self):
        tmp = Path(tempfile.mkdtemp(prefix="delta_ui_metric_"))
        try:
            for step, vy in ((0, -1.0), (1, 0.2), (2, 0.1), (3, 0.8), (4, 0.3)):
                write_test_vtu(tmp / f"geometry_{step}.vtu", vy)
            value = calibration.extract_metric("restitution", {}, tmp, body_id=0)
            self.assertAlmostEqual(value, 0.8, places=6)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_calibration_fit(self):
        code, result = self.jsonreq("POST", "/api/calibration/fit", {
            "template": "calibration/restitution_drop",
            "metric": "restitution", "vary": "dashpot",
            "bounds": [0.1, 0.9], "samples": 3, "target": 0.5, "bodyId": 0,
        })
        self.assertEqual(code, 200)
        self.assertEqual(len(result["runs"]), 3)
        self.assertIsNotNone(result["best"])
        self.assertEqual(result["best"]["contact"]["dashpot"], 0.1)
        self.assertAlmostEqual(result["best"]["metric"], 0.2, places=4)

    def test_frontend_unit_tests(self):
        node = shutil.which("node")
        web = ROOT / "ui" / "web"
        if not node or not (web / "node_modules").is_dir():
            self.skipTest("node or ui/web/node_modules not present")
        result = subprocess.run(
            [node, "--test", "tests/ui-utils.test.mjs"], cwd=str(web),
            capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0,
                         result.stdout + "\n" + result.stderr)

    def test_calibration_metric_resolves_body_id(self):
        tmp = Path(tempfile.mkdtemp(prefix="ui_cal_"))
        try:
            def frame(step, xs):
                pts = " ".join("%s %s %s" % (x, y, z) for _, x, y, z, _, _, _ in xs)
                vel = " ".join("%s %s %s" % (vx, vy, vz) for _, _, _, _, vx, vy, vz in xs)
                ids = " ".join(str(b) for b, *_ in xs)
                n = len(xs)
                text = ('<?xml version="1.0"?>'
                        '<VTKFile type="UnstructuredGrid"><UnstructuredGrid>'
                        '<Piece NumberOfPoints="' + str(n) + '" NumberOfCells="0">'
                        '<Points><DataArray type="Float64" Name="Points" NumberOfComponents="3" format="ascii">' + pts + '</DataArray></Points>'
                        '<Cells><DataArray type="Int64" Name="connectivity" format="ascii"></DataArray>'
                        '<DataArray type="Int64" Name="offsets" format="ascii"></DataArray>'
                        '<DataArray type="UInt8" Name="types" format="ascii"></DataArray></Cells>'
                        '<PointData><DataArray type="Float64" Name="velocity" NumberOfComponents="3" format="ascii">' + vel + '</DataArray>'
                        '<DataArray type="Int32" Name="body_id" format="ascii">' + ids + '</DataArray></PointData>'
                        '<CellData></CellData></Piece></UnstructuredGrid></VTKFile>')
                (tmp / ("geometry_" + str(step) + ".vtu")).write_text(text, encoding="utf-8")
            frame(0, [(10, 0.0, -1.0, 0.0, 0.0, -3.0, 0.0), (0, 1.0, 2.0, 3.0, 0.0, -2.0, 0.0)])
            frame(1, [(10, 0.1, 0.0, 0.0, 0.0, 0.0, 0.0), (0, 4.0, 5.0, 6.0, 0.0, 1.0, 0.0)])
            self.assertAlmostEqual(calibration.extract_metric("restitution", {}, tmp, body_id=0), 0.5, places=6)
            self.assertAlmostEqual(calibration.extract_metric("meanX", {}, tmp, body_id=0), 4.0)
            self.assertAlmostEqual(calibration.extract_metric("finalSpeed", {}, tmp, body_id=0), 1.0)
            self.assertAlmostEqual(calibration.extract_metric("maxY", {}, tmp, body_id=0), 5.0)
            self.assertAlmostEqual(
                calibration.extract_metric("summary.maxForce", {"maxForce": 123.5}, tmp, body_id=0), 123.5)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_symlink_escapes_skipped_in_templates_and_validation(self):
        outside = Path(tempfile.mkdtemp(prefix="ui_outside_"))
        try:
            secret = outside / "secret.json"
            secret.write_text(json.dumps({"version": 1, "bogus": str(outside)}), encoding="utf-8")
            # Symlinked template scenario.json pointing outside examples root.
            evil_tpl = self.workspace / "examples" / "_symlink_evil"
            evil_tpl.mkdir(parents=True, exist_ok=True)
            (evil_tpl / "scenario.json").symlink_to(secret)
            code, templates = self.jsonreq("GET", "/api/templates")
            self.assertEqual(code, 200)
            names = {t["name"] for t in templates["templates"]}
            self.assertNotIn("_symlink_evil", names)
            shutil.rmtree(evil_tpl, ignore_errors=True)

            # Symlinked validation directory pointing outside cases root.
            case_src = outside / "escape_case"
            case_src.mkdir()
            (case_src / "case.json").write_text(json.dumps({"version": 1, "bodies": []}), encoding="utf-8")
            (case_src / "expected.json").write_text(json.dumps({"checks": []}), encoding="utf-8")
            link_dir = self.workspace / "examples" / "validation" / "_symlink_case"
            link_dir.symlink_to(case_src, target_is_directory=True)
            code, res = self.jsonreq("POST", "/api/validation/run", {"cases": ["_symlink_case"]})
            self.assertEqual(code, 200)
            self.assertEqual(res["cases"], [])
            link_dir.unlink()

            # Symlinked case.json inside a real case directory.
            bad_dir = self.workspace / "examples" / "validation" / "_symlink_file_case"
            bad_dir.mkdir()
            (bad_dir / "case.json").symlink_to(secret)
            (bad_dir / "expected.json").write_text(json.dumps({"checks": []}), encoding="utf-8")
            code, res = self.jsonreq("POST", "/api/validation/run", {"cases": ["_symlink_file_case"]})
            self.assertEqual(code, 200)
            self.assertEqual(res["cases"], [])
            shutil.rmtree(bad_dir, ignore_errors=True)
        finally:
            shutil.rmtree(outside, ignore_errors=True)

    def test_external_examples_dir(self):
        ext = Path(tempfile.mkdtemp(prefix="ui_ext_examples_"))
        ws2 = Path(tempfile.mkdtemp(prefix="ui_ext_ws_"))
        srv2 = None
        try:
            shutil.copytree(ROOT / "examples", ext / "examples")
            app2 = UIApp(ws2, str(FAKE_BINARY), runs_root=ws2 / "output" / "ui" / "runs",
                         examples_dir=ext / "examples",
                         dist_dir=self.tmp / "dist")
            srv2 = create_server(app2, "127.0.0.1", 0)
            port2 = srv2.server_address[1]
            threading.Thread(target=srv2.serve_forever, daemon=True).start()
            code, _, data = http_request(port2, "GET", "/api/templates")
            self.assertEqual(code, 200)
            templates = json.loads(data)["templates"]
            by_name = {t["name"]: t for t in templates}
            self.assertIn("hopper", by_name)
            hopper_scenario = by_name["hopper"]["scenario"]
            # A conflicting workspace asset must not shadow the template asset.
            (ws2 / "assets").mkdir(parents=True, exist_ok=True)
            (ws2 / "assets" / "floor.stl").write_text("workspace conflict", encoding="utf-8")
            ext_root = (ext / "examples").resolve()
            for body_payload in ({"template": "hopper"},
                                 {"scenario": hopper_scenario}):
                code, _, data = http_request(port2, "POST", "/api/runs", body_payload)
                self.assertEqual(code, 202)
                run_id = json.loads(data)["runId"]
                deadline = time.time() + 10
                info = None
                while time.time() < deadline:
                    code, _, info_raw = http_request(port2, "GET", f"/api/runs/{run_id}")
                    info = json.loads(info_raw)
                    if info["status"] in ("succeeded", "failed", "cancelled"):
                        break
                    time.sleep(0.05)
                self.assertEqual(info["status"], "succeeded", info)
                run_scenario = json.loads((app2.jobs.run_dir(run_id) / "scenario.json").read_text())
                mesh_paths = [Path(b["file"]).resolve() for b in run_scenario["bodies"] if b.get("type") == "mesh"]
                self.assertTrue(mesh_paths)
                for mp in mesh_paths:
                    self.assertTrue(mp.is_relative_to(ext_root), f"{mp} not under {ext_root}")
                    self.assertFalse(mp.is_relative_to(ws2.resolve()), f"{mp} shadowed workspace asset")
            code, _, data = http_request(port2, "POST", "/api/calibration/fit",
                                         {"template": "calibration/restitution_drop", "samples": 2})
            self.assertEqual(code, 200)
            self.assertEqual(len(json.loads(data)["runs"]), 2)
        finally:
            if srv2 is not None:
                srv2.shutdown()
                srv2.server_close()
            shutil.rmtree(ext, ignore_errors=True)
            shutil.rmtree(ws2, ignore_errors=True)

    def test_internal_symlink_reads_rejected(self):
        scenario = json.loads((self.workspace / "examples" / "spheres" / "scenario.json").read_text())
        scenario["solver"]["steps"] = 1
        scenario["output"] = {"saveEvery": 1, "contactLogEvery": 1, "summary": True}
        code, started = self.jsonreq("POST", "/api/runs", {"scenario": scenario})
        self.assertEqual(code, 202)
        run_id = started["runId"]
        self.wait_run(run_id)
        rdir = self.app.jobs.run_dir(run_id)
        secret = self.tmp / "secret.json"
        secret.write_text(json.dumps({"secret": "LEAK"}), encoding="utf-8")
        (rdir / "summary.json").unlink(missing_ok=True)
        (rdir / "summary.json").symlink_to(secret)
        (rdir / "run.log").unlink(missing_ok=True)
        (rdir / "run.log").symlink_to(secret)
        code, info = self.jsonreq("GET", f"/api/runs/{run_id}")
        self.assertEqual(code, 200)
        self.assertNotIn("secret", json.dumps(info))
        self.assertIsNone(info["summary"])
        self.assertEqual(info["logTail"], [])
        outside_frames = self.tmp / "outside_frames"
        outside_frames.mkdir(exist_ok=True)
        (outside_frames / "geometry_0.vtu").write_text("SECRET", encoding="utf-8")
        frames_dir = rdir / "frames"
        shutil.rmtree(frames_dir, ignore_errors=True)
        frames_dir.symlink_to(outside_frames, target_is_directory=True)
        code, info = self.jsonreq("GET", f"/api/runs/{run_id}")
        self.assertEqual(code, 200)
        self.assertEqual(info["files"]["frames"], [])
        code, err = self.jsonreq("GET", f"/api/runs/{run_id}/files/frames/geometry_0.vtu")
        self.assertIn(code, (400, 404))

    def test_calibration_input_validation(self):
        for body in (
            {"template": "calibration/restitution_drop", "bodyId": {}},
            {"template": "calibration/restitution_drop", "samples": "many"},
            {"template": "calibration/restitution_drop", "bounds": [float("inf"), 1.0]},
            {"template": "calibration/restitution_drop", "bounds": [1.0, 0.5]},
            {"template": "calibration/restitution_drop", "vary": "not_a_param"},
        ):
            code, err = self.jsonreq("POST", "/api/calibration/fit", body)
            self.assertEqual(code, 400, f"{body}: {err}")

    def test_timeout_cancels_and_shutdown(self):
        from delta_ui.jobs import JobManager
        tmp = Path(tempfile.mkdtemp(prefix="ui_jobs_"))
        try:
            jobs = JobManager(tmp, str(FAKE_BINARY), runs_root=tmp / "runs")
            scenario = json.loads((ROOT / "examples" / "spheres" / "scenario.json").read_text())
            scenario["ui"] = {"fakeSleep": 10}
            scenario["solver"]["steps"] = 2
            rid = jobs.create_run(scenario, scenario_name="sleep_timeout")
            with self.assertRaises(TimeoutError):
                jobs.wait_for_run(rid, timeout=0.2)
            info = jobs.get_run_info(rid)
            self.assertEqual(info["status"], "cancelled")
            # Queue is unblocked: a second normal run succeeds after timeout.
            rid2 = jobs.create_run(json.loads((ROOT / "examples" / "spheres" / "scenario.json").read_text()))
            info2 = jobs.wait_for_run(rid2, timeout=10)
            self.assertEqual(info2["status"], "succeeded")
            # Shutdown terminates active children and stops the worker.
            rid3 = jobs.create_run(scenario, scenario_name="sleep_shutdown")
            deadline = time.time() + 5
            while time.time() < deadline:
                if jobs.get_run_info(rid3)["status"] == "running":
                    break
                time.sleep(0.05)
            jobs.shutdown()
            self.assertEqual(jobs.get_run_info(rid3)["status"], "cancelled")
            self.assertFalse(jobs._worker.is_alive())
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def test_validation_run(self):
        code, result = self.jsonreq("POST", "/api/validation/run", {})
        self.assertEqual(code, 200)
        self.assertGreaterEqual(len(result["cases"]), 2)
        for case in result["cases"]:
            self.assertTrue(case["passed"], f"case failed: {case}")

        case_dir = self.workspace / "examples" / "validation" / "_asset_case"
        try:
            (case_dir / "assets").mkdir(parents=True)
            shutil.copy(self.workspace / "examples" / "hopper" / "assets" / "floor.stl",
                        case_dir / "assets" / "floor.stl")
            case = {
                "version": 1, "name": "asset_case",
                "solver": {"steps": 1},
                "bodies": [{"type": "mesh", "id": 0, "file": "assets/floor.stl",
                            "kinematics": "static", "epsilon": 0.002}],
            }
            expected = {"checks": [{"path": "summary.status", "op": "eq", "value": "ok"}]}
            (case_dir / "case.json").write_text(json.dumps(case), encoding="utf-8")
            (case_dir / "expected.json").write_text(json.dumps(expected), encoding="utf-8")
            code, result = self.jsonreq("POST", "/api/validation/run", {"cases": ["_asset_case"]})
            self.assertEqual(code, 200)
            self.assertEqual(len(result["cases"]), 1)
            self.assertTrue(result["cases"][0]["passed"], result["cases"][0])
            run_id = result["cases"][0]["runId"]
            run_scenario = json.loads((self.app.jobs.run_dir(run_id) / "scenario.json").read_text())
            expected_file = str((case_dir / "assets" / "floor.stl").resolve())
            self.assertEqual(run_scenario["bodies"][0]["file"], expected_file)
        finally:
            shutil.rmtree(case_dir, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
