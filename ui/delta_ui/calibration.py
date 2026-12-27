"""Black-box calibration wizard: sample a contact parameter and fit a metric."""

from __future__ import annotations

import copy
import json
import math
import os
import re
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any, Dict, List, Optional

from .security import safe_join

_FRAME_RE = re.compile(r"geometry_(\d+)\.vtu$")


def parse_vtu(path: Path) -> Dict[str, Any]:
    """Parse the ASCII VTU subset emitted by core/io/FrameStaging."""
    root = ET.parse(path).getroot()
    piece = root.find(".//Piece")
    points: List[List[float]] = []
    fields: Dict[str, List[Any]] = {}
    if piece is not None:
        pts_el = piece.find("Points")
        if pts_el is not None:
            for da in pts_el.findall("DataArray"):
                text = (da.text or "").strip()
                vals = [float(x) for x in text.split()] if text else []
                for i in range(0, len(vals) - 2, 3):
                    points.append([vals[i], vals[i + 1], vals[i + 2]])
        for section in ("PointData", "CellData"):
            sect = piece.find(section)
            if sect is None:
                continue
            for da in sect.findall("DataArray"):
                name = da.get("Name", "")
                ncomp = int(da.get("NumberOfComponents", "1"))
                text = (da.text or "").strip()
                if da.get("type", "").startswith("Int"):
                    raw = [int(round(float(x))) for x in text.split()] if text else []
                else:
                    raw = [float(x) for x in text.split()] if text else []
                if ncomp == 1:
                    fields[name] = raw
                else:
                    fields[name] = [raw[i:i + ncomp] for i in range(0, len(raw), ncomp)]
    return {"points": points, "fields": fields}


def list_frames(frames_dir: Path) -> List[Path]:
    if not frames_dir.is_dir():
        return []
    frames = []
    for p in frames_dir.glob("geometry_*.vtu"):
        m = _FRAME_RE.search(p.name)
        if m:
            frames.append((int(m.group(1)), p))
    frames.sort(key=lambda x: x[0])
    return [p for _, p in frames]


def _summary_lookup(summary: Dict[str, Any], metric: str) -> Any:
    path = metric[len("summary."):] if metric.startswith("summary.") else metric
    value: Any = summary or {}
    for part in path.split("."):
        if not isinstance(value, dict) or part not in value:
            raise KeyError(f"metric '{metric}' not found in summary")
        value = value[part]
    return value


def extract_metric(metric: str, summary: Dict[str, Any], frames_dir: Path,
                   body_id: int = 0) -> float:
    if metric.startswith("summary.") or metric in ("contacts", "maxForce", "maxVelocity", "particles"):
        value = _summary_lookup(summary, metric if metric.startswith("summary.") else "summary." + metric)
        return float(value)
    frames = list_frames(frames_dir)
    if not frames:
        raise ValueError(f"metric '{metric}' needs VTU frames but none were written")
    parsed = [parse_vtu(p) for p in frames]
    target_id = int(body_id)
    velocities = []
    points = []
    for fr in parsed:
        ids = fr["fields"].get("body_id")
        if ids is not None:
            sel = [i for i, bid in enumerate(ids) if int(bid) == target_id]
        else:
            sel = [target_id] if 0 <= target_id < len(fr["points"]) else []
        if not sel:
            raise ValueError(f"body {target_id} not found in VTU frames")
        vel = fr["fields"].get("velocity")
        if vel is None or any(i >= len(vel) for i in sel):
            raise ValueError(f"body {target_id} velocity missing from frames")
        k = len(sel)
        velocities.append([sum(float(vel[i][c]) for i in sel) / k for c in range(3)])
        pts = [fr["points"][i] for i in sel]
        points.append([sum(float(p[c]) for p in pts) / k for c in range(3)])
    if metric == "finalSpeed":
        v = velocities[-1]
        return math.sqrt(sum(float(c) * float(c) for c in v[:3]))
    if metric == "meanX":
        return float(points[-1][0])
    if metric == "maxY":
        return max(float(p[1]) for p in points)
    if metric == "restitution":
        vy0 = float(velocities[0][1])
        if abs(vy0) < 1e-15:
            raise ValueError("restitution metric requires a nonzero initial vertical velocity")
        if vy0 < 0:
            upward = [float(v[1]) for v in velocities[1:] if float(v[1]) > 0]
        else:
            upward = [abs(float(v[1])) for v in velocities[1:] if float(v[1]) < 0]
        if not upward:
            return 0.0
        return max(upward) / abs(vy0)
    raise ValueError(f"unsupported frame metric '{metric}'")


def _calibration_dir(workspace: Path, template: str,
                     examples_dir: Optional[Path] = None) -> Path:
    if "\\" in template or ".." in template.split("/"):
        raise ValueError("invalid template name")
    root = (Path(examples_dir) if examples_dir else (workspace / "examples")).resolve()
    rel = template if "/" in template else ("calibration/" + template)
    cand = safe_join(root, rel)
    scenario_path = safe_join(cand, "scenario.json")
    if not scenario_path.is_file():
        raise KeyError(template)
    return cand


def fit(jobs: Any, workspace: Path, template: str, metric: Optional[str] = None,
        vary: Optional[str] = None, bounds: Optional[List[float]] = None,
        samples: Optional[int] = None, target: Optional[float] = None,
        body_id: Optional[int] = None, timeout: Optional[float] = None,
        examples_dir: Optional[Path] = None) -> Dict[str, Any]:
    cdir = _calibration_dir(Path(workspace), template, examples_dir)
    scenario = json.loads(safe_join(cdir, "scenario.json").read_text(encoding="utf-8"))
    meta: Dict[str, Any] = {}
    meta_path = safe_join(cdir, "calibration.json")
    if meta_path.is_file():
        meta = json.loads(meta_path.read_text(encoding="utf-8"))
    metric = metric if metric is not None else meta.get("metric", "summary.maxForce")
    vary = vary if vary is not None else meta.get("vary", "dashpot")
    bounds = bounds if bounds is not None else meta.get("bounds", [0.05, 0.95])
    if not isinstance(metric, str) or not metric:
        raise ValueError("metric must be a non-empty string")
    if not isinstance(vary, str) or not vary or vary not in (
            "spring", "dashpot", "friction", "frictionLaw", "staticFriction",
            "dynamicFriction", "restitution", "rollingFriction", "youngModulus",
            "characteristicSize", "tangentialStiffness", "stabilityFraction"):
        raise ValueError("vary must name a numeric contact parameter")
    try:
        samples = int(samples if samples is not None else meta.get("samples", 5))
        body_id = int(body_id if body_id is not None else meta.get("bodyId", 0))
    except (TypeError, ValueError, OverflowError) as exc:
        raise ValueError("samples/bodyId must be integers") from exc
    if samples < 2:
        raise ValueError("samples must be >= 2")
    if body_id < 0 or body_id > 2**31 - 1:
        raise ValueError("bodyId must be a non-negative 32-bit integer")
    if target is None:
        target = meta.get("target")
    if target is not None:
        try:
            target = float(target)
        except (TypeError, ValueError, OverflowError) as exc:
            raise ValueError("target must be a finite number") from exc
        if not math.isfinite(target):
            raise ValueError("target must be a finite number")
    if not (isinstance(bounds, list) and len(bounds) == 2 and
            all(isinstance(x, (int, float)) and not isinstance(x, bool) for x in bounds)):
        raise ValueError("bounds must be [lo, hi] with hi > lo")
    try:
        lo_f, hi_f = float(bounds[0]), float(bounds[1])
    except (TypeError, ValueError, OverflowError) as exc:
        raise ValueError("bounds must be finite numbers") from exc
    if not (math.isfinite(lo_f) and math.isfinite(hi_f)) or not (hi_f > lo_f):
        raise ValueError("bounds must be [lo, hi] with finite hi > lo")
    bounds = [lo_f, hi_f]
    if samples > 25:
        samples = 25
    if timeout is None:
        timeout = float(os.environ.get("DELTA_UI_CALIBRATION_TIMEOUT", "180"))

    values = [bounds[0] + (bounds[1] - bounds[0]) * i / (samples - 1) for i in range(samples)]
    runs = []
    best = None
    fatal = False
    for v in values:
        item: Dict[str, Any] = {"value": v, "metric": None, "runId": None, "error": None}
        run_id = None
        try:
            run_id = jobs.create_run(copy.deepcopy(scenario),
                                     scenario_name=f"calibration:{template}",
                                     overrides={"contact": {vary: v}},
                                     extra_asset_root=cdir,
                                     prefer_extra_assets=True)
            item["runId"] = run_id
            jobs.wait_for_run(run_id, timeout=timeout)
            info = jobs.get_run_info(run_id)
            if info.get("status") != "succeeded":
                item["error"] = info.get("error") or f"run status {info.get('status')}"
            else:
                frames_dir = safe_join(jobs.run_dir(run_id), "frames")
                mval = extract_metric(metric, info.get("summary") or {}, frames_dir, body_id)
                item["metric"] = mval
                err = abs(float(mval) - float(target)) if target is not None else abs(float(mval))
                item["errorAbs"] = err
                if best is None or err < best["error"]:
                    best = {"value": v, "metric": mval, "error": err,
                            "runId": run_id, "contact": {vary: v}}
        except Exception as exc:
            item["error"] = str(exc)
            if run_id is not None:
                try:
                    jobs.cancel_run(run_id)
                except Exception:
                    pass
            if isinstance(exc, TimeoutError):
                fatal = True
        runs.append(item)
        if fatal:
            break
    return {"runs": runs, "best": best, "metric": metric, "vary": vary,
            "target": target}
