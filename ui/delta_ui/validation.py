"""Validation-case evaluator shared by the server and standalone CLI."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple


def _lookup(summary: Dict[str, Any], run_dir: Optional[Path], path: str) -> Tuple[bool, Any]:
    path = path.strip()
    if path.startswith("summary."):
        value: Any = summary
        for part in path[len("summary."):].split("."):
            if not isinstance(value, dict) or part not in value:
                return False, None
            value = value[part]
        return True, value
    if path == "files.frameCount":
        if run_dir and (run_dir / "frames").is_dir():
            return True, len(list((run_dir / "frames").glob("geometry_*.vtu")))
        return True, summary.get("frameCount", 0)
    if path in summary:
        return True, summary[path]
    if isinstance(summary.get("summary"), dict) and path in summary["summary"]:
        return True, summary["summary"][path]
    return False, None


def _compare(actual: Any, op: str, expected: Any, tolerance: float) -> bool:
    try:
        if op == "approx":
            return isinstance(actual, (int, float)) and abs(float(actual) - float(expected)) <= tolerance
        if isinstance(actual, (int, float)) and isinstance(expected, (int, float)):
            a, e = float(actual), float(expected)
        else:
            a, e = actual, expected
        if op == "eq":
            return a == e
        if op == "ge":
            return a >= e
        if op == "gt":
            return a > e
        if op == "le":
            return a <= e
        if op == "lt":
            return a < e
    except TypeError:
        return False
    return False


def evaluate_expected(expected: Dict[str, Any], summary: Dict[str, Any],
                      run_dir: Optional[Path] = None) -> List[Dict[str, Any]]:
    checks = []
    for ch in expected.get("checks", []):
        path = str(ch.get("path", ""))
        op = str(ch.get("op", "ge"))
        value = ch.get("value")
        tolerance = float(ch.get("tolerance", 0.0) or 0.0)
        found, actual = _lookup(summary or {}, run_dir, path)
        passed = found and _compare(actual, op, value, tolerance)
        msg = ""
        if not found:
            msg = f"{path} not present in summary"
        elif not passed:
            msg = f"{path}={actual!r} fails {op} {value!r}"
        checks.append({
            "path": path, "op": op, "expected": value,
            "actual": actual, "passed": bool(passed), "message": msg,
        })
    return checks


def load_case(case_dir: Path) -> Tuple[Dict[str, Any], Dict[str, Any]]:
    scenario = json.loads((case_dir / "case.json").read_text(encoding="utf-8"))
    expected = json.loads((case_dir / "expected.json").read_text(encoding="utf-8"))
    return scenario, expected


def run_validation(jobs: Any, cases_root: Path, names: Optional[List[str]] = None,
                   timeout: float = 300.0) -> List[Dict[str, Any]]:
    """Run every examples/validation/<case> through the job manager."""
    cases_root = Path(cases_root)
    results = []
    if not cases_root.is_dir():
        return results
    for case_dir in sorted(p for p in cases_root.iterdir() if p.is_dir()):
        if names and case_dir.name not in names:
            continue
        if not (case_dir / "case.json").is_file() or not (case_dir / "expected.json").is_file():
            continue
        name = case_dir.name
        try:
            scenario, expected = load_case(case_dir)
            run_id = jobs.create_run(scenario, scenario_name=f"validation:{name}",
                                     extra_asset_root=case_dir)
            jobs.wait_for_run(run_id, timeout=timeout)
            info = jobs.get_run_info(run_id)
            checks = evaluate_expected(expected, info.get("summary") or {},
                                       jobs.run_dir(run_id))
            passed = info.get("status") == "succeeded" and all(c["passed"] for c in checks)
            results.append({"name": name, "passed": bool(passed), "checks": checks,
                            "runId": run_id})
        except Exception as exc:
            results.append({"name": name, "passed": False,
                            "checks": [{"path": "run", "op": "eq", "expected": "ok",
                                        "actual": "error", "passed": False,
                                        "message": str(exc)}],
                            "runId": None})
    return results
