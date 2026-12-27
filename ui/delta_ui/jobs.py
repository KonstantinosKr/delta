"""Single-worker run queue for the Delta UI workbench."""

from __future__ import annotations

import copy
import datetime
import json
import os
import queue
import random
import re
import shutil
import signal
import subprocess
import threading
import time
from pathlib import Path
from typing import Any, Dict, List, Optional

from .scenarios import (
    apply_overrides,
    resolve_scenario_assets,
    validate_scenario,
)
from .security import SecurityError, atomic_write_text, safe_join


def _now() -> str:
    return datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")


def _sort_key(path: Path) -> int:
    stem = path.stem
    digits = "".join(ch for ch in stem if ch.isdigit())
    try:
        return int(digits) if digits else 0
    except ValueError:
        return 0


class JobManager:
    """Owns the run directory, one background worker and cancellation."""

    def __init__(self, workspace: Path, binary: str, runs_root: Optional[Path] = None):
        self.workspace = Path(workspace).resolve()
        self.binary = self._resolve_binary(binary)
        if runs_root is None:
            self.runs_root = safe_join(self.workspace, "output", "ui", "runs")
        else:
            candidate = Path(runs_root)
            if not candidate.is_absolute():
                candidate = self.workspace / candidate
            self.runs_root = candidate.resolve(strict=False)
            try:
                self.runs_root.relative_to(self.workspace)
            except ValueError as exc:
                raise SecurityError("runs_root escapes the workspace") from exc
        self.runs_root.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        self._cond = threading.Condition(self._lock)
        self._queue: "queue.Queue[str]" = queue.Queue()
        self._meta: Dict[str, Dict[str, Any]] = {}
        self._cancel: set[str] = set()
        self._terminating: set[str] = set()
        self._procs: Dict[str, subprocess.Popen] = {}
        self.cancel_grace = float(os.environ.get("DELTA_UI_CANCEL_GRACE", "3.0"))
        self._load_existing()
        self._shutdown = False
        self._worker = threading.Thread(target=self._worker_loop, name="delta-ui-runner", daemon=True)
        self._worker.start()

    def _resolve_binary(self, binary: str) -> Path:
        raw = Path(binary) if binary else Path("delta")
        if raw.is_absolute():
            return raw
        for cand in (self.workspace / raw, Path.cwd() / raw):
            if cand.exists():
                return cand.resolve()
        found = shutil.which(str(binary))
        if found:
            return Path(found)
        return self.workspace / raw

    def _load_existing(self) -> None:
        for entry in sorted(self.runs_root.iterdir(), key=lambda p: p.name):
            try:
                if not entry.is_dir():
                    continue
                rdir = safe_join(self.runs_root, entry.name)
                run_file = safe_join(rdir, "run.json")
                if not run_file.is_file():
                    continue
                meta = json.loads(run_file.read_text(encoding="utf-8"))
                if isinstance(meta, dict) and meta.get("runId"):
                    if meta.get("status") in ("queued", "running"):
                        meta["status"] = "failed"
                        meta["error"] = "server restarted while run was active"
                        atomic_write_text(run_file, json.dumps(meta, indent=2))
                    self._meta[meta["runId"]] = meta
            except Exception:
                continue

    # ---- paths / metadata -------------------------------------------------
    def run_dir(self, run_id: str) -> Path:
        return safe_join(self.runs_root, run_id)

    def _write_meta(self, run_id: str) -> None:
        meta = self._meta[run_id]
        path = safe_join(self.run_dir(run_id), "run.json")
        atomic_write_text(path, json.dumps(meta, indent=2) + "\n")

    def _update(self, run_id: str, **fields: Any) -> None:
        with self._lock:
            self._meta[run_id].update(fields)
            self._write_meta(run_id)
            self._cond.notify_all()

    # ---- public API -------------------------------------------------------
    def create_run(self, scenario: Dict[str, Any], scenario_name: Optional[str] = None,
                   overrides: Optional[Dict[str, Any]] = None,
                   extra_asset_root: Optional[Path] = None,
                   prefer_extra_assets: bool = False) -> str:
        scenario = copy.deepcopy(scenario)
        scenario = apply_overrides(scenario, overrides)
        scenario = resolve_scenario_assets(
            self.workspace, scenario,
            [Path(extra_asset_root)] if extra_asset_root is not None else None,
            prefer_extra=prefer_extra_assets)
        validate_scenario(scenario)

        with self._lock:
            run_id = time.strftime("%Y%m%d-%H%M%S") + "-" + f"{random.randrange(1 << 24):06x}"
            while run_id in self._meta:
                run_id = time.strftime("%Y%m%d-%H%M%S") + "-" + f"{random.randrange(1 << 24):06x}"
            rdir = self.run_dir(run_id)
            rdir.mkdir(parents=True, exist_ok=False)
            (rdir / "frames").mkdir(parents=True, exist_ok=True)
            atomic_write_text(rdir / "scenario.json", json.dumps(scenario, indent=2) + "\n")
            sname = scenario_name or scenario.get("name") or run_id
            meta = {
                "runId": run_id,
                "scenarioName": sname,
                "status": "queued",
                "createdAt": _now(),
                "startedAt": None,
                "finishedAt": None,
                "exitCode": None,
                "command": [],
                "error": "",
            }
            self._meta[run_id] = meta
            self._write_meta(run_id)
            self._queue.put(run_id)
            self._cond.notify_all()
        return run_id

    def wait_for_run(self, run_id: str, timeout: float = 300.0) -> Dict[str, Any]:
        deadline = time.time() + timeout
        with self._cond:
            while True:
                meta = self._meta.get(run_id)
                if meta is None:
                    raise KeyError(run_id)
                if meta["status"] in ("succeeded", "failed", "cancelled"):
                    return self.get_run_info(run_id)
                remaining = deadline - time.time()
                if remaining <= 0:
                    # Cancel/reap the timed-out run so the single worker queue
                    # is not blocked behind a hung sample.
                    self.cancel_run(run_id)
                    reap_deadline = time.time() + max(0.0, self.cancel_grace) + 2.0
                    while time.time() < reap_deadline:
                        meta = self._meta.get(run_id) or {}
                        if meta.get("status") in ("succeeded", "failed", "cancelled"):
                            break
                        self._cond.wait(timeout=0.1)
                    raise TimeoutError(f"run {run_id} did not finish within {timeout}s")
                self._cond.wait(timeout=min(remaining, 0.25))

    def shutdown(self) -> None:
        """Terminate active/queued runs and stop the background worker."""
        with self._lock:
            self._shutdown = True
            for rid, meta in self._meta.items():
                if meta.get("status") in ("queued", "running"):
                    self._cancel.add(rid)
                    if meta["status"] == "queued":
                        meta["status"] = "cancelled"
                        meta["finishedAt"] = _now()
                        meta["error"] = "server shutdown"
                        self._write_meta(rid)
            procs = list(self._procs.items())
            self._cond.notify_all()
        for _rid, proc in procs:
            self._signal_process(proc, signal.SIGTERM)
        deadline = time.time() + max(0.0, self.cancel_grace)
        while time.time() < deadline and any(p.poll() is None for _, p in procs):
            time.sleep(0.05)
        for _rid, proc in procs:
            if proc.poll() is None:
                self._signal_process(proc, signal.SIGKILL)
        self._queue.put(None)
        if self._worker.is_alive():
            self._worker.join(timeout=2.0)

    def cancel_run(self, run_id: str) -> Dict[str, Any]:
        with self._lock:
            if run_id not in self._meta:
                raise KeyError(run_id)
            meta = self._meta[run_id]
            if meta["status"] in ("succeeded", "failed", "cancelled"):
                return {"ok": True, "status": meta["status"]}
            self._cancel.add(run_id)
            proc = self._procs.get(run_id)
            if meta["status"] == "queued" and proc is None:
                meta["status"] = "cancelled"
                meta["finishedAt"] = _now()
                meta["error"] = ""
                self._cancel.discard(run_id)
                self._write_meta(run_id)
                self._cond.notify_all()
                return {"ok": True, "status": "cancelled"}
            # Running run: keep status non-terminal until the child is reaped.
            self._cond.notify_all()
        if proc is not None:
            self._request_termination(run_id, proc)
        return {"ok": True, "status": "cancelled"}

    @staticmethod
    def _signal_process(proc: subprocess.Popen, sig: int) -> None:
        if proc.poll() is not None:
            return
        try:
            os.killpg(os.getpgid(proc.pid), sig)
            return
        except Exception:
            pass
        try:
            if sig == signal.SIGKILL:
                proc.kill()
            else:
                proc.terminate()
        except Exception:
            pass

    def _request_termination(self, run_id: str, proc: subprocess.Popen) -> None:
        with self._lock:
            if run_id in self._terminating:
                return
            self._terminating.add(run_id)

        def escalate() -> None:
            try:
                if proc.poll() is not None:
                    return
                self._signal_process(proc, signal.SIGTERM)
                try:
                    proc.wait(timeout=max(0.0, self.cancel_grace))
                    return
                except subprocess.TimeoutExpired:
                    pass
                if proc.poll() is None:
                    self._signal_process(proc, signal.SIGKILL)
                    try:
                        proc.wait(timeout=5.0)
                    except subprocess.TimeoutExpired:
                        pass
            finally:
                with self._lock:
                    self._terminating.discard(run_id)

        threading.Thread(target=escalate, name=f"delta-ui-cancel-{run_id}",
                         daemon=True).start()

    def list_runs(self) -> List[Dict[str, Any]]:
        with self._lock:
            metas = [copy.deepcopy(m) for m in self._meta.values()]
        metas.sort(key=lambda m: m.get("createdAt", ""), reverse=True)
        out = []
        for m in metas:
            out.append({
                "runId": m["runId"],
                "status": m["status"],
                "scenarioName": m.get("scenarioName", ""),
                "createdAt": m.get("createdAt"),
                "summary": self._read_summary(m["runId"]),
            })
        return out

    def _read_summary(self, run_id: str) -> Optional[Dict[str, Any]]:
        try:
            path = safe_join(self.run_dir(run_id), "summary.json")
            if not path.is_file():
                return None
            return json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            return None

    def get_run_info(self, run_id: str) -> Dict[str, Any]:
        if not isinstance(run_id, str) or "/" in run_id or "\\" in run_id or run_id in ("", ".", ".."):
            raise KeyError(run_id)
        rdir = self.run_dir(run_id)
        with self._lock:
            meta = self._meta.get(run_id)
        if meta is None:
            try:
                run_file = safe_join(rdir, "run.json")
                if not run_file.is_file():
                    raise KeyError(run_id)
                meta = json.loads(run_file.read_text(encoding="utf-8"))
            except SecurityError:
                raise KeyError(run_id)
            with self._lock:
                self._meta[run_id] = meta
        log_tail: List[str] = []
        try:
            log_file = safe_join(rdir, "run.log")
            if log_file.is_file():
                try:
                    lines = log_file.read_text(encoding="utf-8", errors="replace").splitlines()
                    log_tail = lines[-80:]
                except Exception:
                    pass
        except SecurityError:
            pass
        frames = []
        contact_logs = []
        pvd = None
        try:
            frames_dir = safe_join(rdir, "frames")
            if frames_dir.is_dir():
                frames = [p.name for p in sorted(frames_dir.glob("geometry_*.vtu"), key=_sort_key)]
                contact_logs = [p.name for p in sorted(frames_dir.glob("contacts_*.json"), key=_sort_key)]
                pvd_file = safe_join(frames_dir, "geometry.pvd")
                pvd = "geometry.pvd" if pvd_file.is_file() else None
        except SecurityError:
            pass
        summary = self._read_summary(run_id)
        progress = 0.0
        status = meta.get("status", "queued")
        if status == "succeeded":
            progress = 100.0
        elif status in ("failed", "cancelled"):
            progress = 100.0 if summary else 0.0
        elif status == "running":
            steps = 0
            try:
                sp = safe_join(rdir, "scenario.json")
                if sp.is_file():
                    try:
                        steps = int((json.loads(sp.read_text(encoding="utf-8"))
                                     .get("solver", {}).get("steps", 0)))
                    except Exception:
                        steps = 0
            except SecurityError:
                steps = 0
            last = -1
            for line in reversed(log_tail):
                m = re.search(r"\bstep\s+(\d+)\b|\bi:(\d+)\b", line)
                if m:
                    last = int(m.group(1) or m.group(2))
                    break
            if last < 0 and frames:
                try:
                    last = int(re.sub(r"\D", "", frames[-1]) or "-1")
                except ValueError:
                    last = -1
            if steps > 0 and last >= 0:
                progress = min(99.0, 100.0 * (last + 1) / steps)
        return {
            "runId": run_id,
            "status": status,
            "progress": round(progress, 2),
            "scenarioName": meta.get("scenarioName", ""),
            "createdAt": meta.get("createdAt"),
            "startedAt": meta.get("startedAt"),
            "finishedAt": meta.get("finishedAt"),
            "exitCode": meta.get("exitCode"),
            "error": meta.get("error", ""),
            "logTail": log_tail,
            "summary": summary,
            "files": {
                "frames": frames,
                "pvd": pvd,
                "contactLogs": contact_logs,
                "report": "report.html",
            },
        }

    # ---- worker -----------------------------------------------------------
    def _command_for(self, run_id: str) -> List[str]:
        rdir = self.run_dir(run_id)
        scenario = json.loads(safe_join(rdir, "scenario.json").read_text(encoding="utf-8"))
        solver = scenario.get("solver", {})
        output = scenario.get("output", {})
        cmd = [
            str(self.binary),
            "--input", str(rdir / "scenario.json"),
            "--out", str(rdir / "frames"),
            "--summary", str(rdir / "summary.json"),
            "--save-every", str(int(output.get("saveEvery", 0))),
            "--contact-log-every", str(int(output.get("contactLogEvery", 0))),
        ]
        if "steps" in solver:
            cmd += ["--steps", str(int(solver["steps"]))]
        if "dt" in solver:
            cmd += ["--dt", repr(float(solver["dt"]))]
        if "seed" in solver:
            cmd += ["--seed", str(int(solver["seed"]))]
        return cmd

    def _worker_loop(self) -> None:
        while True:
            run_id = self._queue.get()
            if run_id is None:
                self._queue.task_done()
                return
            try:
                self._execute(run_id)
            except Exception as exc:  # keep worker alive
                try:
                    self._finish(run_id, status="failed", error=str(exc), finishedAt=_now())
                except Exception:
                    pass
            finally:
                self._queue.task_done()

    def _finish(self, run_id: str, **fields: Any) -> None:
        with self._lock:
            self._meta[run_id].update(fields)
            self._write_meta(run_id)
        try:
            self._write_report(run_id)
        except Exception:
            pass
        with self._lock:
            self._cond.notify_all()

    def _write_report(self, run_id: str) -> None:
        from . import report as report_mod
        info = self.get_run_info(run_id)
        scenario: Dict[str, Any] = {}
        sp = safe_join(self.run_dir(run_id), "scenario.json")
        if sp.is_file():
            scenario = json.loads(sp.read_text(encoding="utf-8"))
        html = report_mod.generate_report(info, scenario, run_id)
        atomic_write_text(safe_join(self.run_dir(run_id), "report.html"), html)

    def ensure_report(self, run_id: str) -> None:
        rdir = self.run_dir(run_id)
        if not safe_join(rdir, "report.html").is_file():
            self._write_report(run_id)

    def _execute(self, run_id: str) -> None:
        with self._lock:
            if run_id in self._cancel or self._meta[run_id]["status"] == "cancelled":
                self._cancel.discard(run_id)
                return
            self._meta[run_id]["status"] = "running"
            self._meta[run_id]["startedAt"] = _now()
            self._write_meta(run_id)
            rdir = self.run_dir(run_id)
            cmd = self._command_for(run_id)
            self._meta[run_id]["command"] = cmd
            self._write_meta(run_id)
            self._cond.notify_all()

        log_path = safe_join(rdir, "run.log")
        exit_code: Optional[int] = None
        error = ""
        try:
            with log_path.open("w", encoding="utf-8") as log:
                proc = subprocess.Popen(
                    cmd, cwd=str(self.workspace), stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, text=True, bufsize=1,
                    start_new_session=True,
                )
                with self._lock:
                    self._procs[run_id] = proc
                    cancelled_now = run_id in self._cancel
                if cancelled_now:
                    self._request_termination(run_id, proc)
                if proc.stdout is not None:
                    try:
                        for line in proc.stdout:
                            log.write(line)
                            log.flush()
                    finally:
                        proc.stdout.close()
                exit_code = proc.wait()
        except FileNotFoundError as exc:
            exit_code = 127
            error = f"cannot execute binary '{self.binary}': {exc}"
            log_path.write_text(error + "\n", encoding="utf-8")
        except Exception as exc:
            exit_code = 1
            error = str(exc)
            try:
                log_path.write_text(error + "\n", encoding="utf-8")
            except Exception:
                pass
        summary = self._read_summary(run_id)
        with self._lock:
            self._procs.pop(run_id, None)
            cancelled = run_id in self._cancel or self._meta[run_id].get("status") == "cancelled"
            if cancelled:
                fields = dict(status="cancelled", finishedAt=_now(),
                              exitCode=exit_code if exit_code is not None else -15, error="")
            else:
                ok = exit_code == 0
                if summary is not None:
                    if summary.get("status") == "failed" or summary.get("finite") is False:
                        ok = False
                    error = error or str(summary.get("error", "") or "")
                else:
                    ok = False
                    error = error or "run did not produce summary.json"
                fields = dict(status="succeeded" if ok else "failed",
                              finishedAt=_now(), exitCode=exit_code, error=error)
            self._meta[run_id].update(fields)
            self._write_meta(run_id)
            self._cancel.discard(run_id)
            self._cond.notify_all()
        try:
            self._write_report(run_id)
        except Exception:
            pass
