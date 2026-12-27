"""Scenario validation, template loading and saved-scenario CRUD."""

from __future__ import annotations

import copy
import json
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional

from .security import SecurityError, atomic_write_text, safe_join, sanitize_name

ALLOWED_TOP = {
    "version", "name", "description", "units", "domain", "gravity", "solver",
    "contact", "materials", "bodies", "output", "ui",
}
ALLOWED_SOLVER = {
    "backend", "mode", "collisionModel", "dtSource", "dt", "steps", "seed",
}
BACKENDS = {"serial", "amrex", "gpu"}
MODES = {"nogrid", "regular", "adaptive", "reluctant"}
MODELS = {
    "sphere", "convex", "bruteforce", "penalty",
    "penalty-boundary-aware", "hybrid", "hybrid2d", "hybridbatches",
    "penaltyboundaryaware", "hybrid-2d",
}
FRICTION_LAWS = {"persistent", "legacy"}


def _is_finite_number(v: Any) -> bool:
    import math
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(float(v))


def _check_numbers(obj: Any, path: str = "$") -> None:
    if isinstance(obj, dict):
        for k, v in obj.items():
            _check_numbers(v, f"{path}.{k}")
    elif isinstance(obj, list):
        for i, v in enumerate(obj):
            _check_numbers(v, f"{path}[{i}]")
    elif isinstance(obj, float):
        import math
        if not math.isfinite(obj):
            raise ValueError(f"non-finite number at {path}")


def validate_scenario(scenario: Any) -> Dict[str, Any]:
    """Validate the UI JSON schema (docs/UI-CONTRACT.md) or raise ValueError."""
    if not isinstance(scenario, dict):
        raise ValueError("scenario must be a JSON object")
    _check_numbers(scenario)
    unknown = set(scenario.keys()) - ALLOWED_TOP
    if unknown:
        raise ValueError("unknown scenario key(s): " + ", ".join(sorted(unknown)))
    if scenario.get("version", 1) != 1:
        raise ValueError("scenario.version must be 1")
    solver = scenario.get("solver", {})
    if not isinstance(solver, dict):
        raise ValueError("solver must be an object")
    unknown = set(solver.keys()) - ALLOWED_SOLVER
    if unknown:
        raise ValueError("unknown solver key(s): " + ", ".join(sorted(unknown)))
    if solver.get("backend", "serial") not in BACKENDS:
        raise ValueError("solver.backend must be serial|amrex|gpu")
    if solver.get("mode", "nogrid") not in MODES:
        raise ValueError("solver.mode must be nogrid|regular|adaptive|reluctant")
    if solver.get("collisionModel", "sphere") not in MODELS:
        raise ValueError("solver.collisionModel is not supported")
    if solver.get("dtSource", "fixed") not in ("fixed", "grid"):
        raise ValueError("solver.dtSource must be fixed|grid")
    if "dt" in solver and (not _is_finite_number(solver["dt"]) or solver["dt"] <= 0):
        raise ValueError("solver.dt must be > 0")
    if "steps" in solver and (not isinstance(solver["steps"], int) or solver["steps"] < 0):
        raise ValueError("solver.steps must be a non-negative integer")
    if "seed" in solver and (not isinstance(solver["seed"], int) or solver["seed"] < 0):
        raise ValueError("solver.seed must be a non-negative integer")

    contact = scenario.get("contact", {})
    if not isinstance(contact, dict):
        raise ValueError("contact must be an object")
    if "frictionLaw" in contact and contact["frictionLaw"] not in FRICTION_LAWS:
        raise ValueError("contact.frictionLaw must be persistent|legacy")

    materials = scenario.get("materials", [])
    if not isinstance(materials, list):
        raise ValueError("materials must be an array")
    material_ids = set()
    for i, m in enumerate(materials):
        if not isinstance(m, dict) or not isinstance(m.get("id"), str) or not m["id"]:
            raise ValueError(f"materials[{i}] needs a non-empty string id")
        if m["id"] in material_ids:
            raise ValueError(f"duplicate material id '{m['id']}'")
        material_ids.add(m["id"])
        if "density" in m and (not _is_finite_number(m["density"]) or m["density"] <= 0):
            raise ValueError(f"materials[{i}].density must be > 0")

    domain = scenario.get("domain")
    if domain is not None:
        if not isinstance(domain, dict):
            raise ValueError("domain must be an object")
        lo, hi = domain.get("lo"), domain.get("hi")
        if lo is not None:
            if not isinstance(lo, list) or len(lo) != 3 or not all(_is_finite_number(x) for x in lo):
                raise ValueError("domain.lo must be three finite numbers")
        if hi is not None:
            if not isinstance(hi, list) or len(hi) != 3 or not all(_is_finite_number(x) for x in hi):
                raise ValueError("domain.hi must be three finite numbers")
        if lo is not None and hi is not None and any(b <= a for a, b in zip(lo, hi)):
            raise ValueError("domain.hi must be greater than domain.lo")

    bodies = scenario.get("bodies")
    if not isinstance(bodies, list):
        raise ValueError("bodies must be an array")
    seen_ids = set()
    for i, body in enumerate(bodies):
        if not isinstance(body, dict):
            raise ValueError(f"bodies[{i}] must be an object")
        kind = body.get("type")
        if kind not in ("sphere", "mesh", "lattice"):
            raise ValueError(f"bodies[{i}].type must be sphere|mesh|lattice")
        mat = body.get("material")
        if mat is not None and material_ids and mat not in material_ids:
            raise ValueError(f"bodies[{i}].material '{mat}' is not declared in materials")
        if kind == "sphere":
            if not _is_finite_number(body.get("radius")) or body["radius"] <= 0:
                raise ValueError(f"bodies[{i}].radius must be > 0")
            if not (isinstance(body.get("center"), list) and len(body["center"]) == 3):
                raise ValueError(f"bodies[{i}].center must be three numbers")
        if kind == "mesh":
            inline = "vertices" in body or "triangles" in body
            if not inline and not isinstance(body.get("file"), str):
                raise ValueError(f"bodies[{i}] mesh needs file or vertices+triangles")
            if body.get("kinematics", "free") not in ("static", "free"):
                raise ValueError(f"bodies[{i}].kinematics must be static|free")
        if kind == "lattice":
            cnt = body.get("count")
            if not (isinstance(cnt, list) and len(cnt) == 3 and
                    all(isinstance(x, int) and x >= 0 for x in cnt)):
                raise ValueError(f"bodies[{i}].count must be three non-negative integers")
            if not _is_finite_number(body.get("radius")) or body["radius"] <= 0:
                raise ValueError(f"bodies[{i}].radius must be > 0")
        bid = body.get("id")
        if kind != "lattice" and isinstance(bid, int):
            if bid in seen_ids:
                if solver.get("backend", "serial") == "amrex":
                    raise ValueError(
                        f"duplicate body id {bid}: AMReX backend requires unique global ids")
            seen_ids.add(bid)
    if solver.get("backend", "serial") == "amrex":
        seen = set()
        for i, b in enumerate(bodies):
            bid = b.get("id", 0)
            if isinstance(bid, int):
                if bid in seen:
                    raise ValueError("AMReX backend requires unique body ids")
                seen.add(bid)

    output = scenario.get("output", {})
    if not isinstance(output, dict):
        raise ValueError("output must be an object")
    for key in ("saveEvery", "contactLogEvery"):
        if key in output and (not isinstance(output[key], int) or output[key] < 0):
            raise ValueError(f"output.{key} must be a non-negative integer")
    return scenario


def apply_overrides(scenario: Dict[str, Any], overrides: Optional[Dict[str, Any]]) -> Dict[str, Any]:
    """Shallow-merge the contract's contact/solver override sections."""
    out = copy.deepcopy(scenario)
    if not overrides:
        return out
    if not isinstance(overrides, dict):
        raise ValueError("overrides must be an object")
    for section in ("contact", "solver"):
        if section in overrides:
            if not isinstance(overrides[section], dict):
                raise ValueError(f"overrides.{section} must be an object")
            out.setdefault(section, {}).update(overrides[section])
    return validate_scenario(out)


def _rewrite_template_paths(workspace: Path, template_dir: Path, scenario: Dict[str, Any]) -> Dict[str, Any]:
    """Make mesh file paths workspace-relative so the UI can run saved copies."""
    out = copy.deepcopy(scenario)
    for body in out.get("bodies", []):
        if not isinstance(body, dict) or body.get("type") != "mesh":
            continue
        f = body.get("file")
        if not isinstance(f, str) or not f or Path(f).is_absolute():
            continue
        candidate = (template_dir / f).resolve()
        try:
            rel = candidate.relative_to(workspace.resolve())
            body["file"] = rel.as_posix()
        except ValueError:
            pass
    return out


def load_templates(workspace: Path, examples_dir: Optional[Path] = None) -> List[Dict[str, Any]]:
    ws = Path(workspace).resolve()
    root = examples_dir or (ws / "examples")
    templates: List[Dict[str, Any]] = []
    if not root.is_dir():
        return templates
    for scenario_path in sorted(root.rglob("scenario.json")):
        try:
            scenario = json.loads(scenario_path.read_text(encoding="utf-8"))
            validate_scenario(scenario)
        except Exception:
            continue
        rel = scenario_path.parent.relative_to(root).as_posix()
        if rel == ".":
            name = scenario_path.parent.name
        else:
            name = rel
        scenario = _rewrite_template_paths(ws, scenario_path.parent, scenario)
        title = scenario.get("ui", {}).get("title") if isinstance(scenario.get("ui"), dict) else None
        templates.append({
            "name": name,
            "title": title or scenario.get("name") or name,
            "description": scenario.get("description", ""),
            "path": scenario_path.relative_to(ws).as_posix(),
            "scenario": scenario,
        })
    return templates


def _scenarios_dir(workspace: Path) -> Path:
    d = workspace / "scenarios"
    d.mkdir(parents=True, exist_ok=True)
    return d


def list_saved_scenarios(workspace: Path) -> List[Dict[str, Any]]:
    ws = Path(workspace).resolve()
    out = []
    d = _scenarios_dir(ws)
    for p in sorted(d.glob("*.json")):
        try:
            scenario = json.loads(p.read_text(encoding="utf-8"))
        except Exception:
            continue
        out.append({
            "name": p.stem,
            "description": scenario.get("description", ""),
            "scenario": scenario,
        })
    return out


def get_saved_scenario(workspace: Path, name: str) -> Dict[str, Any]:
    name = sanitize_name(name)
    path = safe_join(_scenarios_dir(workspace), name + ".json")
    if not path.is_file():
        raise KeyError(name)
    scenario = json.loads(path.read_text(encoding="utf-8"))
    return {"name": name, "scenario": scenario}


def save_scenario(workspace: Path, name: str, scenario: Any) -> Dict[str, Any]:
    name = sanitize_name(name)
    validate_scenario(scenario)
    path = safe_join(_scenarios_dir(workspace), name + ".json")
    atomic_write_text(path, json.dumps(scenario, indent=2) + "\n")
    return {"name": name, "scenario": scenario}


def delete_scenario(workspace: Path, name: str) -> None:
    name = sanitize_name(name)
    path = safe_join(_scenarios_dir(workspace), name + ".json")
    if path.exists():
        path.unlink()


def resolve_scenario_assets(workspace: Path, scenario: Dict[str, Any]) -> Dict[str, Any]:
    """Resolve mesh file paths to absolute paths inside the workspace."""
    ws = Path(workspace).resolve()
    out = copy.deepcopy(scenario)
    for i, body in enumerate(out.get("bodies", [])):
        if not isinstance(body, dict) or body.get("type") != "mesh":
            continue
        f = body.get("file")
        if not isinstance(f, str) or not f:
            continue
        p = Path(f)
        if p.is_absolute():
            resolved = p.resolve(strict=False)
            try:
                resolved.relative_to(ws)
            except ValueError as exc:
                raise SecurityError(f"bodies[{i}].file escapes workspace: {f}") from exc
        else:
            resolved = safe_join(ws, f)
        body["file"] = str(resolved)
    return out


def template_by_name(workspace: Path, name: str, examples_dir: Optional[Path] = None) -> Dict[str, Any]:
    for t in load_templates(workspace, examples_dir):
        if t["name"] == name or t["title"] == name:
            return t
    raise KeyError(name)
