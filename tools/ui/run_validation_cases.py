#!/usr/bin/env python3
"""Run examples/validation cases against a delta binary using the UI evaluator."""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "ui"))

from delta_ui.jobs import JobManager  # noqa: E402
from delta_ui.validation import run_validation  # noqa: E402


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default=str(ROOT / "builds" / "build_main" / "delta"))
    parser.add_argument("--cases", default=str(ROOT / "examples" / "validation"))
    parser.add_argument("--workspace", default=str(ROOT))
    parser.add_argument("--timeout", type=float, default=300.0)
    parser.add_argument("--case", action="append", dest="names", help="only run this case (repeatable)")
    args = parser.parse_args(argv)

    workspace = Path(args.workspace).resolve()
    binary = Path(args.binary)
    if not binary.is_absolute():
        binary = workspace / binary if (workspace / binary).exists() else Path.cwd() / binary
    cases_root = Path(args.cases)
    if not cases_root.is_absolute():
        cases_root = workspace / cases_root
    if not cases_root.is_dir():
        print(f"cases directory not found: {cases_root}", file=sys.stderr)
        return 2
    if not binary.exists():
        print(f"delta binary not found: {binary}", file=sys.stderr)
        return 2

    jobs = JobManager(workspace, str(binary))
    results = run_validation(jobs, cases_root, args.names, timeout=args.timeout)
    if not results:
        print(f"no validation cases found in {cases_root}", file=sys.stderr)
        return 2
    failed = 0
    for case in results:
        mark = "PASS" if case["passed"] else "FAIL"
        print(f"[{mark}] {case['name']} (run {case.get('runId')})")
        for chk in case["checks"]:
            m = "  ok  " if chk["passed"] else "  FAIL"
            detail = f" [{chk['message']}]" if chk.get("message") else ""
            print(f"{m} {chk['path']} {chk['op']} {chk['expected']!r} -> {chk['actual']!r}{detail}")
        if not case["passed"]:
            failed += 1
    print(f"{len(results) - failed}/{len(results)} validation cases passed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
