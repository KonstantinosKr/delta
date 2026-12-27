"""HTTP-level tests for the Delta UI server using a fake delta binary."""

from __future__ import annotations

import json
import shutil
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

from delta_ui.server import UIApp, create_server

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
FAKE_BINARY = HERE / "fake_delta.py"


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
        cls.app = UIApp(cls.workspace, str(FAKE_BINARY), runs_root=cls.tmp / "runs",
                        examples_dir=cls.workspace / "examples", dist_dir=dist)
        cls.server = create_server(cls.app, "127.0.0.1", 0)
        cls.port = cls.server.server_address[1]
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def request(self, method, path, body=None, raw=None, headers=None):
        url = f"http://127.0.0.1:{self.port}{path}"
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

    def jsonreq(self, method, path, body=None, raw=None, headers=None):
        code, ctype, data = self.request(method, path, body, raw, headers)
        try:
            parsed = json.loads(data.decode("utf-8"))
        except Exception:
            parsed = data.decode("utf-8", errors="replace")
        return code, parsed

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
        names = {t["name"] for t in templates["templates"]}
        self.assertIn("spheres", names)
        self.assertIn("calibration/restitution_drop", names)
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
        code, _, data = self.request("GET", f"/api/runs/{run_id}/files/frames/geometry_0.vtu")
        self.assertEqual(code, 200)
        self.assertIn(b"VTKFile", data)
        code, _, html = self.request("GET", f"/api/runs/{run_id}/report")
        self.assertEqual(code, 200)
        self.assertIn(b"Delta DEM run report", html)
        self.assertIn(run_id.encode(), html)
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

    def test_validation_run(self):
        code, result = self.jsonreq("POST", "/api/validation/run", {})
        self.assertEqual(code, 200)
        self.assertGreaterEqual(len(result["cases"]), 2)
        for case in result["cases"]:
            self.assertTrue(case["passed"], f"case failed: {case}")


if __name__ == "__main__":
    unittest.main()
