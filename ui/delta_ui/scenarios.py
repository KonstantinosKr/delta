"""Scenario validation, template loading and saved-scenario CRUD."""

from __future__ import annotations

import copy
import json
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional

from .security import SecurityError, atomic_write_text, safe_join, sanitize_name, workspace_dir

ALLOWED_TOP = {
    "version", "name", "description", "units", "domain", "gravity", "solver",
    "contact", "materials", "bodies", "output", "ui",
}
ALLOWED_SOLVER = {
    "backend", "mode", "collisionModel", "dtSource", "dt", "steps", "seed",
}
ALLOWED_DOMAIN = {"lo", "hi"}
ALLOWED_GRAVITY = {"enabled", "vector"}
ALLOWED_CONTACT = {
    "spring", "dashpot", "friction", "frictionLaw", "staticFriction",
    "dynamicFriction", "restitution", "rollingFriction", "youngModulus",
    "characteristicSize", "tangentialStiffness", "stabilityFraction",
}
ALLOWED_MATERIAL = {"id", "density"}
ALLOWED_SPHERE = {
    "type", "id", "radius", "center", "velocity", "angularVelocity",
    "material", "friction", "epsilon", "mass",
}
ALLOWED_MESH = {
    "type", "id", "file", "vertices", "triangles", "scale", "center",
    "orientation", "kinematics", "material", "friction", "epsilon",
    "mass", "velocity", "angularVelocity",
}
ALLOWED_LATTICE = {
    "type", "shape", "idStart", "count", "origin", "spacing", "radius",
    "jitter", "velocity", "angularVelocity", "material", "friction",
    "epsilon",
}
ALLOWED_OUTPUT = {"dir", "saveEvery", "contactLogEvery", "summary"}
BACKENDS = {"serial", "amrex", "gpu"}
MODES = {"nogrid", "regular", "adaptive", "reluctant"}
MODELS = {
    "sphere", "convex", "bruteforce", "penalty",
    "penalty-boundary-aware", "hybrid", "hybrid2d", "hybridbatches",
    "penaltyboundaryaware", "hybrid-2d",
}
FRICTION_LAWS = {"persistent", "legacy"}


INT_MAX = 2**31 - 1


def _is_finite_number(v: Any) -> bool:
    import math
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        return False
    try:
        return math.isfinite(float(v))
    except (OverflowError, ValueError, TypeError):
        return False


def _is_int(v: Any) -> bool:
    return isinstance(v, int) and not isinstance(v, bool) and -2**31 <= v <= INT_MAX


def _is_bool(v: Any) -> bool:
    return isinstance(v, bool)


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


def _keys(obj: Any, allowed: set, label: str) -> None:
    if not isinstance(obj, dict):
        raise ValueError(f"{label} must be an object")
    unknown = set(obj.keys()) - allowed
    if unknown:
        raise ValueError(f"unknown {label} key(s): " + ", ".join(sorted(unknown)))


def _vec3(v: Any, label: str) -> None:
    if not isinstance(v, list) or len(v) != 3 or not all(_is_finite_number(x) for x in v):
        raise ValueError(f"{label} must be three finite numbers")


def _quat(v: Any, label: str) -> None:
    if not isinstance(v, list) or len(v) != 4 or not all(_is_finite_number(x) for x in v):
        raise ValueError(f"{label} must be a unit quaternion [w, x, y, z]")
    import math
    norm = math.sqrt(sum(float(x) * float(x) for x in v))
    if not (norm > 1e-12):
        raise ValueError(f"{label} quaternion must have non-zero length")
    if abs(norm - 1.0) > 1e-3:
        raise ValueError(f"{label} quaternion must be unit length (norm={norm:.6g})")


def validate_scenario(scenario: Any) -> Dict[str, Any]:
    """Validate the UI JSON schema (docs/UI-CONTRACT.md) or raise ValueError."""
    if not isinstance(scenario, dict):
        raise ValueError("scenario must be a JSON object")
    _check_numbers(scenario)
    unknown = set(scenario.keys()) - ALLOWED_TOP
    if unknown:
        raise ValueError("unknown scenario key(s): " + ", ".join(sorted(unknown)))
    if "version" not in scenario:
        raise ValueError("missing required key 'version'")
    if not _is_int(scenario["version"]) or scenario["version"] != 1:
        raise ValueError("scenario.version must be 1")
    for key in ("name", "description", "units"):
        if key in scenario and not isinstance(scenario[key], str):
            raise ValueError(f"scenario.{key} must be a string")

    domain = scenario.get("domain", {})
    _keys(domain, ALLOWED_DOMAIN, "scenario.domain")
    lo = domain.get("lo", [0.0, 0.0, 0.0])
    hi = domain.get("hi", [1.0, 1.0, 1.0])
    _vec3(lo, "domain.lo")
    _vec3(hi, "domain.hi")
    if any(b <= a for a, b in zip(lo, hi)):
        raise ValueError("domain must be non-empty (hi must be greater than lo)")

    if "gravity" in scenario:
        gravity = scenario["gravity"]
        _keys(gravity, ALLOWED_GRAVITY, "gravity")
        if "enabled" in gravity and not _is_bool(gravity["enabled"]):
            raise ValueError("gravity.enabled must be true or false")
        if "vector" in gravity:
            _vec3(gravity["vector"], "gravity.vector")

    solver = scenario.get("solver", {})
    _keys(solver, ALLOWED_SOLVER, "solver")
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
    if "steps" in solver and (not _is_int(solver["steps"]) or solver["steps"] <= 0):
        raise ValueError("solver.steps must be a positive integer")
    if "seed" in solver and (not _is_int(solver["seed"]) or solver["seed"] < 0):
        raise ValueError("solver.seed must be a non-negative integer")

    contact = scenario.get("contact", {})
    _keys(contact, ALLOWED_CONTACT, "contact")
    for key, value in contact.items():
        if key == "frictionLaw":
            if value not in FRICTION_LAWS:
                raise ValueError("contact.frictionLaw must be persistent|legacy")
            continue
        if not _is_finite_number(value):
            raise ValueError(f"contact.{key} must be a finite number")
        x = float(value)
        if x != -1.0:
            if key == "restitution":
                if x < 0.0 or x > 1.0:
                    raise ValueError("contact.restitution must be in [0, 1] (or -1)")
            elif x < 0.0:
                raise ValueError(f"contact.{key} must be >= 0 (or -1)")

    materials = scenario.get("materials", [])
    if not isinstance(materials, list):
        raise ValueError("materials must be an array")
    material_ids = set()
    for i, m in enumerate(materials):
        _keys(m, ALLOWED_MATERIAL, f"materials[{i}]")
        mid = m.get("id")
        if not isinstance(mid, str) or not mid:
            raise ValueError(f"materials[{i}] needs a non-empty string id")
        if mid in material_ids:
            raise ValueError(f"duplicate material id '{mid}'")
        material_ids.add(mid)
        if "density" in m and (not _is_finite_number(m["density"]) or m["density"] <= 0):
            raise ValueError(f"materials[{i}].density must be > 0")


    bodies = scenario.get("bodies")
    if not isinstance(bodies, list):
        raise ValueError("bodies must be an array")
    backend = solver.get("backend", "serial")
    next_auto_id = 0
    id_ranges: List[tuple] = []

    def reserve_ids(lo: int, hi: int, label: str) -> None:
        nonlocal next_auto_id
        if not _is_int(lo) or lo < 0 or not _is_int(hi) or hi < lo:
            raise ValueError(f"{label}.id/idStart must be an integer in 0..{INT_MAX}")
        if hi > INT_MAX - 1:
            raise ValueError(f"{label}.id range exceeds {INT_MAX - 1}")
        if backend == "amrex":
            for (a, b, other) in id_ranges:
                if lo <= b and a <= hi:
                    raise ValueError(
                        f"duplicate body id range {lo}..{hi} at {label} (overlaps {other}): "
                        "AMReX backend requires unique global ids")
        id_ranges.append((lo, hi, label))
        if hi + 1 > next_auto_id:
            next_auto_id = hi + 1

    def allocate_single_id(body: dict, label: str) -> int:
        nonlocal next_auto_id
        if "id" in body:
            bid = body["id"]
            if not _is_int(bid) or bid < 0:
                raise ValueError(f"{label}.id must be an integer >= 0")
        else:
            bid = next_auto_id
        reserve_ids(bid, bid, label)
        return bid

    def check_common(body: dict, label: str) -> None:
        mat = body.get("material")
        if mat is not None and mat != "":
            if not isinstance(mat, str):
                raise ValueError(f"{label}.material must be a string")
            if mat not in material_ids:
                known = f" (declared: {', '.join(sorted(material_ids))})" if material_ids else " (no materials declared)"
                raise ValueError(f"{label}.material '{mat}' is unknown{known}")
        if "friction" in body and not _is_bool(body["friction"]):
            raise ValueError(f"{label}.friction must be true or false")
        if "epsilon" in body and (not _is_finite_number(body["epsilon"]) or body["epsilon"] < 0):
            raise ValueError(f"{label}.epsilon must be >= 0")

    for i, body in enumerate(bodies):
        label = f"bodies[{i}]"
        if not isinstance(body, dict):
            raise ValueError(f"{label} must be an object")
        kind = body.get("type")
        if kind not in ("sphere", "mesh", "lattice"):
            raise ValueError(f"{label}.type must be sphere|mesh|lattice")
        allowed = {"sphere": ALLOWED_SPHERE, "mesh": ALLOWED_MESH, "lattice": ALLOWED_LATTICE}[kind]
        _keys(body, allowed, label)
        if kind == "sphere":
            allocate_single_id(body, label)
            if "radius" not in body:
                raise ValueError(f"{label} needs radius")
            if not _is_finite_number(body["radius"]) or body["radius"] <= 0:
                raise ValueError(f"{label}.radius must be > 0")
            if "center" in body:
                _vec3(body["center"], f"{label}.center")
            for key in ("velocity", "angularVelocity"):
                if key in body:
                    _vec3(body[key], f"{label}.{key}")
            if "mass" in body and not _is_finite_number(body["mass"]):
                raise ValueError(f"{label}.mass must be a finite number")
            check_common(body, label)
        elif kind == "mesh":
            allocate_single_id(body, label)
            has_inline = "vertices" in body or "triangles" in body
            has_file = "file" in body
            if has_file and has_inline:
                raise ValueError(f"{label}: specify either file or inline vertices+triangles, not both")
            if not has_file and not ("vertices" in body and "triangles" in body):
                raise ValueError(f"{label} requires file or both vertices and triangles")
            if has_file:
                if not isinstance(body["file"], str) or not body["file"]:
                    raise ValueError(f"{label}.file must be a non-empty string")
            else:
                verts = body["vertices"]
                if not isinstance(verts, list) or not verts:
                    raise ValueError(f"{label}.vertices must be a non-empty array of [x, y, z]")
                for j, v in enumerate(verts):
                    _vec3(v, f"{label}.vertices[{j}]")
                tris = body["triangles"]
                if not isinstance(tris, list) or not tris:
                    raise ValueError(f"{label}.triangles must be a non-empty array of [a, b, c]")
                for j, t in enumerate(tris):
                    if not isinstance(t, list) or len(t) != 3 or not all(_is_int(x) and 0 <= x < len(verts) for x in t):
                        raise ValueError(f"{label}.triangles[{j}] must reference three valid vertex indices")
            if "scale" in body and (not _is_finite_number(body["scale"]) or body["scale"] <= 0):
                raise ValueError(f"{label}.scale must be positive")
            if "center" in body:
                _vec3(body["center"], f"{label}.center")
            if "velocity" in body:
                _vec3(body["velocity"], f"{label}.velocity")
            if "angularVelocity" in body:
                _vec3(body["angularVelocity"], f"{label}.angularVelocity")
            if "orientation" in body:
                _quat(body["orientation"], f"{label}.orientation")
            if "kinematics" in body and body["kinematics"] not in ("static", "free"):
                raise ValueError(f"{label}.kinematics must be static|free")
            if "mass" in body and not _is_finite_number(body["mass"]):
                raise ValueError(f"{label}.mass must be a finite number")
            check_common(body, label)
        else:
            if "shape" in body and body["shape"] != "grid":
                raise ValueError(f"{label}.shape must be grid")
            if "idStart" in body and (not _is_int(body["idStart"]) or body["idStart"] < 0):
                raise ValueError(f"{label}.idStart must be an integer >= 0")
            cnt = body.get("count")
            if not (isinstance(cnt, list) and len(cnt) == 3 and all(_is_int(x) and x > 0 for x in cnt)):
                raise ValueError(f"{label}.count must be three positive integers")
            total = cnt[0] * cnt[1] * cnt[2]
            if total > 100000000:
                raise ValueError(f"{label}.count lattice is too large")
            id_start = body["idStart"] if "idStart" in body else next_auto_id
            reserve_ids(id_start, id_start + total - 1, label)
            if "origin" in body:
                _vec3(body["origin"], f"{label}.origin")
            spacing = body.get("spacing")
            if spacing is None:
                raise ValueError(f"{label} needs spacing")
            _vec3(spacing, f"{label}.spacing")
            if any(float(x) <= 0 for x in spacing):
                raise ValueError(f"{label}.spacing must be positive")
            if "radius" not in body:
                raise ValueError(f"{label} needs radius")
            if not _is_finite_number(body["radius"]) or body["radius"] <= 0:
                raise ValueError(f"{label}.radius must be > 0")
            if "jitter" in body and (not _is_finite_number(body["jitter"]) or body["jitter"] < 0):
                raise ValueError(f"{label}.jitter must be >= 0")
            for key in ("velocity", "angularVelocity"):
                if key in body:
                    _vec3(body[key], f"{label}.{key}")
            check_common(body, label)

    output = scenario.get("output", {})
    _keys(output, ALLOWED_OUTPUT, "output")
    if "dir" in output and not isinstance(output["dir"], str):
        raise ValueError("output.dir must be a string")
    for key in ("saveEvery", "contactLogEvery"):
        if key in output and (not _is_int(output[key]) or output[key] < 0):
            raise ValueError(f"output.{key} must be a non-negative integer")
    if "summary" in output and not _is_bool(output["summary"]):
        raise ValueError("output.summary must be true or false")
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
            candidate.relative_to(template_dir.resolve())
        except ValueError:
            continue  # symlinked mesh escaping its template directory
        try:
            rel = candidate.relative_to(workspace.resolve())
            body["file"] = rel.as_posix()
        except ValueError:
            # external/installed examples: use trusted absolute template asset
            body["file"] = str(candidate)
    return out


def load_templates(workspace: Path, examples_dir: Optional[Path] = None) -> List[Dict[str, Any]]:
    ws = Path(workspace).resolve()
    root = (Path(examples_dir) if examples_dir else (ws / "examples")).resolve()
    templates: List[Dict[str, Any]] = []
    if not root.is_dir():
        return templates
    for raw_path in sorted(root.rglob("scenario.json")):
        try:
            scenario_path = safe_join(raw_path.parent, raw_path.name)
            scenario_path.relative_to(root)
        except (SecurityError, ValueError, OSError):
            continue
        try:
            scenario_text = safe_join(scenario_path.parent, "scenario.json").read_text(encoding="utf-8")
            scenario = json.loads(scenario_text)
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
        entry = {
            "name": name,
            "title": title or scenario.get("name") or name,
            "description": scenario.get("description", ""),
            "path": (scenario_path.relative_to(ws).as_posix()
                     if scenario_path.is_relative_to(ws) else str(scenario_path)),
            "scenario": scenario,
        }
        try:
            cal_path = safe_join(scenario_path.parent, "calibration.json")
            if cal_path.is_file():
                entry["calibration"] = json.loads(cal_path.read_text(encoding="utf-8"))
        except Exception:
            pass
        templates.append(entry)
    return templates


def _scenarios_dir(workspace: Path) -> Path:
    return workspace_dir(workspace, "scenarios")


def list_saved_scenarios(workspace: Path) -> List[Dict[str, Any]]:
    ws = Path(workspace).resolve()
    out = []
    d = _scenarios_dir(ws)
    for p in sorted(d.glob("*.json")):
        try:
            safe_join(d, p.name)
            scenario = json.loads(p.read_text(encoding="utf-8"))
            if not isinstance(scenario, dict):
                continue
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
    if not isinstance(scenario, dict):
        raise ValueError(f"scenario '{name}' must be a JSON object")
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


def resolve_scenario_assets(workspace: Path, scenario: Dict[str, Any],
                            extra_roots: Optional[List[Path]] = None,
                            prefer_extra: bool = False) -> Dict[str, Any]:
    """Resolve mesh paths to absolute paths inside the workspace or trusted extra roots.

    extra_roots are server-supplied trusted template/validation directories
    (e.g. installed examples); arbitrary client scenarios get workspace only.
    prefer_extra tries trusted template/case roots before the workspace so an
    uploaded workspace asset cannot shadow a template's own mesh.
    """
    ws = Path(workspace).resolve()
    extra = [Path(r).resolve() for r in (extra_roots or [])]
    roots = extra + [ws] if prefer_extra else [ws] + extra
    out = copy.deepcopy(scenario)

    def allowed(resolved: Path) -> bool:
        for r in roots:
            try:
                resolved.relative_to(r)
                return True
            except ValueError:
                continue
        return False

    for i, body in enumerate(out.get("bodies", [])):
        if not isinstance(body, dict) or body.get("type") != "mesh":
            continue
        f = body.get("file")
        if not isinstance(f, str) or not f:
            continue
        p = Path(f)
        if p.is_absolute():
            resolved = p.resolve(strict=False)
            if not allowed(resolved):
                raise SecurityError(f"bodies[{i}].file escapes trusted roots: {f}")
        else:
            if ".." in p.parts:
                raise SecurityError(f"bodies[{i}].file must not traverse directories: {f}")
            resolved = None
            for r in roots:
                cand = safe_join(r, f)
                if cand.is_file():
                    resolved = cand
                    break
            if resolved is None:
                resolved = safe_join(ws, f)
        body["file"] = str(resolved)
    return out


def template_by_name(workspace: Path, name: str, examples_dir: Optional[Path] = None) -> Dict[str, Any]:
    for t in load_templates(workspace, examples_dir):
        if t["name"] == name or t["title"] == name:
            return t
    raise KeyError(name)
