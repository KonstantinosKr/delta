"""HTTP server and JSON API for the Delta DEM UI workbench (stdlib only)."""

from __future__ import annotations

import json
import mimetypes
import re
import sys
import traceback
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, Optional
from urllib.parse import parse_qs, unquote, urlsplit

from . import calibration, report, validation
from .jobs import JobManager
from .scenarios import (
    delete_scenario,
    get_saved_scenario,
    list_saved_scenarios,
    load_templates,
    save_scenario,
    template_by_name,
    validate_scenario,
)
from .security import SecurityError, safe_join, sanitize_name, atomic_write_text, workspace_dir

MAX_JSON_BODY = 4 * 1024 * 1024
MAX_UPLOAD_BODY = 50 * 1024 * 1024


class ApiError(Exception):
    def __init__(self, status: int, message: str):
        super().__init__(message)
        self.status = status
        self.message = message


class UIApp:
    def __init__(self, workspace: Path, binary: str, runs_root: Optional[Path] = None,
                 examples_dir: Optional[Path] = None, dist_dir: Optional[Path] = None):
        self.workspace = Path(workspace).resolve()
        self.binary = str(binary)
        self.examples_dir = Path(examples_dir).resolve() if examples_dir else (self.workspace / "examples")
        self.jobs = JobManager(self.workspace, self.binary, runs_root)
        if dist_dir is not None:
            self.dist_dir = Path(dist_dir).resolve()
        else:
            self.dist_dir = (Path(__file__).resolve().parent.parent / "web" / "dist").resolve()
            if not self.dist_dir.is_dir() and (self.workspace / "ui" / "web" / "dist").is_dir():
                self.dist_dir = (self.workspace / "ui" / "web" / "dist").resolve()

    def health(self) -> Dict[str, Any]:
        binary = Path(self.binary)
        return {
            "ok": True,
            "binary": str(binary),
            "binaryExists": binary.exists(),
            "workspace": str(self.workspace),
            "uiDist": self.dist_dir.is_dir() and (self.dist_dir / "index.html").is_file(),
            "version": "1",
        }

    def templates(self) -> Dict[str, Any]:
        return {"templates": load_templates(self.workspace, self.examples_dir)}

    def scenario_for_request(self, body: Dict[str, Any]) -> tuple[Dict[str, Any], str, Optional[Path], bool]:
        if "scenario" in body:
            scenario = body["scenario"]
            validate_scenario(scenario)
            name = body.get("scenarioName") or scenario.get("name") or "scenario"
            # Trusted examples root lets edited template scenarios keep absolute
            # asset paths (e.g. installed examples); workspace stays first for
            # ordinary relative user assets.
            return scenario, str(name), self.examples_dir, False
        if "template" in body:
            t = template_by_name(self.workspace, str(body["template"]), self.examples_dir)
            tp = Path(t["path"])
            if not tp.is_absolute():
                tp = self.workspace / tp
            return t["scenario"], t["name"], tp.parent, True
        if "scenarioName" in body:
            saved = get_saved_scenario(self.workspace, str(body["scenarioName"]))
            return saved["scenario"], saved["name"], self.examples_dir, False
        raise ApiError(400, "POST /api/runs needs one of scenario, template or scenarioName")

    def start_run(self, body: Dict[str, Any]) -> Dict[str, Any]:
        scenario, name, extra_root, prefer_extra = self.scenario_for_request(body)
        run_id = self.jobs.create_run(scenario, scenario_name=name,
                                      overrides=body.get("overrides"),
                                      extra_asset_root=extra_root,
                                      prefer_extra_assets=prefer_extra)
        return {"runId": run_id, "status": "queued"}

    def validation_root(self) -> Path:
        cand = self.examples_dir / "validation"
        if cand.is_dir():
            return cand
        return self.workspace / "examples" / "validation"


class UIRequestHandler(BaseHTTPRequestHandler):
    server_version = "DeltaUI/1.0"

    @property
    def app(self) -> UIApp:
        return self.server.app  # type: ignore[attr-defined]

    def log_message(self, fmt: str, *args: Any) -> None:
        sys.stderr.write("[delta-ui] " + (fmt % args) + "\n")

    # ---- response helpers -------------------------------------------------
    def _send_bytes(self, status: int, payload: bytes, content_type: str,
                    extra_headers: Optional[Dict[str, str]] = None) -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(payload)

    def _json(self, status: int, obj: Any) -> None:
        self._send_bytes(status, (json.dumps(obj, indent=2) + "\n").encode("utf-8"),
                         "application/json; charset=utf-8")

    def _error(self, status: int, message: str) -> None:
        self._json(status, {"error": message})

    def _read_body(self, limit: int) -> bytes:
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            raise ApiError(400, "invalid Content-Length")
        if length < 0:
            raise ApiError(400, "invalid Content-Length")
        if length > limit:
            raise ApiError(413, f"request body exceeds {limit} bytes")
        return self.rfile.read(length) if length else b""

    def _read_json(self, required: bool = True) -> Dict[str, Any]:
        raw = self._read_body(MAX_JSON_BODY)
        if not raw:
            if required:
                raise ApiError(400, "request body must be JSON")
            return {}
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception as exc:
            raise ApiError(400, f"invalid JSON body: {exc}")
        if not isinstance(obj, dict):
            raise ApiError(400, "request body must be a JSON object")
        return obj

    def _serve_file(self, path: Path) -> None:
        if not path.is_file():
            raise ApiError(404, "file not found")
        ctype = mimetypes.guess_type(str(path))[0] or "application/octet-stream"
        data = path.read_bytes()
        self._send_bytes(200, data, ctype)

    # ---- dispatchers ------------------------------------------------------
    def do_HEAD(self) -> None:
        self.do_GET()

    def do_GET(self) -> None:
        self._dispatch(lambda: self._handle_get())

    def do_PUT(self) -> None:
        self._dispatch(lambda: self._handle_put())

    def do_POST(self) -> None:
        self._dispatch(lambda: self._handle_post())

    def do_DELETE(self) -> None:
        self._dispatch(lambda: self._handle_delete())

    def _dispatch(self, fn: Any) -> None:
        try:
            fn()
        except ApiError as exc:
            self._error(exc.status, exc.message)
        except SecurityError as exc:
            self._error(400, str(exc))
        except KeyError as exc:
            self._error(404, f"not found: {exc.args[0] if exc.args else exc}")
        except (ValueError, TypeError, OverflowError) as exc:
            self._error(400, str(exc))
        except BrokenPipeError:
            pass
        except Exception as exc:
            traceback.print_exc()
            self._error(500, f"internal error: {exc}")

    # ---- GET --------------------------------------------------------------
    def _handle_get(self) -> None:
        parsed = urlsplit(self.path)
        path = unquote(parsed.path)
        app = self.app

        if path == "/api/health":
            self._json(200, app.health())
            return
        if path == "/api/templates":
            self._json(200, app.templates())
            return
        m = re.fullmatch(r"/api/templates/(.+)", path)
        if m:
            self._json(200, template_by_name(app.workspace, m.group(1), app.examples_dir))
            return
        if path == "/api/scenarios":
            self._json(200, {"scenarios": list_saved_scenarios(app.workspace)})
            return
        m = re.fullmatch(r"/api/scenarios/([^/]+)", path)
        if m:
            self._json(200, get_saved_scenario(app.workspace, m.group(1)))
            return
        if path == "/api/runs":
            self._json(200, {"runs": app.jobs.list_runs()})
            return
        m = re.fullmatch(r"/api/runs/([^/]+)", path)
        if m:
            self._json(200, app.jobs.get_run_info(m.group(1)))
            return
        m = re.fullmatch(r"/api/runs/([^/]+)/report", path)
        if m:
            run_id = m.group(1)
            info = app.jobs.get_run_info(run_id)
            rdir = app.jobs.run_dir(run_id)
            scenario: Dict[str, Any] = {}
            sp = safe_join(rdir, "scenario.json")
            if sp.is_file():
                scenario = json.loads(sp.read_text(encoding="utf-8"))
            html = report.generate_report(info, scenario, run_id)
            atomic_write_text(safe_join(rdir, "report.html"), html)
            self._send_bytes(200, html.encode("utf-8"), "text/html; charset=utf-8")
            return
        m = re.fullmatch(r"/api/runs/([^/]+)/files/(.+)", path)
        if m:
            run_id, rel = m.group(1), m.group(2)
            # ensure run exists (KeyError -> 404)
            app.jobs.get_run_info(run_id)
            target = safe_join(app.jobs.run_dir(run_id), rel)
            if Path(rel).as_posix() == "report.html" and not target.is_file():
                app.jobs.ensure_report(run_id)
            self._serve_file(target)
            return
        if path.startswith("/api/"):
            raise ApiError(404, "unknown API endpoint")

        # ---- static frontend ------------------------------------------------
        if not app.dist_dir.is_dir():
            self._send_bytes(200, (
                "<!doctype html><html><body><h1>Delta UI</h1>"
                "<p>Frontend bundle not found at <code>" + str(app.dist_dir) + "</code>. "
                "Build it with <code>cd ui/web &amp;&amp; npm install &amp;&amp; npm run build</code> "
                "or use the API under <code>/api/health</code>.</p></body></html>"
            ).encode("utf-8"), "text/html; charset=utf-8")
            return
        rel = path.lstrip("/") or "index.html"
        try:
            target = safe_join(app.dist_dir, rel)
        except SecurityError:
            raise ApiError(404, "not found")
        if target.is_dir():
            target = safe_join(target, "index.html")
        if not target.is_file():
            if "." not in Path(rel).name:
                target = safe_join(app.dist_dir, "index.html")
            else:
                raise ApiError(404, "not found")
        self._serve_file(target)

    # ---- PUT --------------------------------------------------------------
    def _handle_put(self) -> None:
        parsed = urlsplit(self.path)
        path = unquote(parsed.path)
        app = self.app
        m = re.fullmatch(r"/api/scenarios/([^/]+)", path)
        if m:
            body = self._read_json()
            if "scenario" not in body:
                raise ApiError(400, "PUT /api/scenarios/<name> needs {\"scenario\": {...}}")
            saved = save_scenario(app.workspace, m.group(1), body["scenario"])
            self._json(200, {"ok": True, **saved})
            return
        m = re.fullmatch(r"/api/uploads", path)
        if m:
            self._handle_upload(parsed)
            return
        raise ApiError(404, "unknown API endpoint")

    # ---- DELETE -----------------------------------------------------------
    def _handle_delete(self) -> None:
        parsed = urlsplit(self.path)
        path = unquote(parsed.path)
        app = self.app
        m = re.fullmatch(r"/api/scenarios/([^/]+)", path)
        if m:
            delete_scenario(app.workspace, m.group(1))
            self._json(200, {"ok": True})
            return
        raise ApiError(404, "unknown API endpoint")

    # ---- POST -------------------------------------------------------------
    def _handle_upload(self, parsed: Any) -> None:
        app = self.app
        qs = parse_qs(parsed.query)
        raw_name = (qs.get("name") or [""])[0]
        try:
            name = sanitize_name(raw_name)
        except SecurityError:
            raise ApiError(400, "upload name must match [A-Za-z0-9._-]+")
        data = self._read_body(MAX_UPLOAD_BODY)
        if not data:
            raise ApiError(400, "empty upload body")
        workspace_dir(app.workspace, "assets")
        target = safe_join(app.workspace, "assets", name)
        target.write_bytes(data)
        self._json(200, {"ok": True, "path": "assets/" + name, "bytes": len(data)})

    def _handle_post(self) -> None:
        parsed = urlsplit(self.path)
        path = unquote(parsed.path)
        app = self.app
        if path == "/api/runs":
            body = self._read_json()
            self._json(202, app.start_run(body))
            return
        m = re.fullmatch(r"/api/runs/([^/]+)/cancel", path)
        if m:
            result = app.jobs.cancel_run(m.group(1))
            self._json(200, result)
            return
        if path == "/api/uploads":
            self._handle_upload(parsed)
            return
        if path == "/api/calibration/fit":
            body = self._read_json()
            template = body.get("template")
            if not isinstance(template, str) or not template:
                raise ApiError(400, "calibration/fit needs a template name")
            result = calibration.fit(
                app.jobs, app.workspace, template,
                metric=body.get("metric"), vary=body.get("vary"),
                bounds=body.get("bounds"), samples=body.get("samples"),
                target=body.get("target"), body_id=body.get("bodyId"),
                examples_dir=app.examples_dir,
            )
            self._json(200, result)
            return
        if path == "/api/validation/run":
            body = self._read_json(required=False)
            names = body.get("cases") if isinstance(body.get("cases"), list) else None
            results = validation.run_validation(app.jobs, app.validation_root(), names)
            self._json(200, {"cases": results})
            return
        raise ApiError(404, "unknown API endpoint")


class UIServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, addr: tuple[str, int], app: UIApp):
        super().__init__(addr, UIRequestHandler)
        self.app = app


def create_server(app: UIApp, host: str = "127.0.0.1", port: int = 8765) -> UIServer:
    return UIServer((host, int(port)), app)
