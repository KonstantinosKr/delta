#!/usr/bin/env python3
"""Generate the small STL floor/wall assets used by the UI example scenarios."""
from pathlib import Path

ROOT = Path(__file__).resolve().parent


def box_stl(path: Path, xmin, xmax, ymin, ymax, zmin, zmax, name="box"):
    v = [
        (xmin, ymin, zmin), (xmax, ymin, zmin), (xmax, ymax, zmin), (xmin, ymax, zmin),
        (xmin, ymin, zmax), (xmax, ymin, zmax), (xmax, ymax, zmax), (xmin, ymax, zmax),
    ]
    faces = [
        (0, 2, 1), (0, 3, 2),  # -z
        (4, 5, 6), (4, 6, 7),  # +z
        (0, 1, 5), (0, 5, 4),  # -y
        (3, 7, 6), (3, 6, 2),  # +y
        (0, 4, 7), (0, 7, 3),  # -x
        (1, 2, 6), (1, 6, 5),  # +x
    ]
    lines = [f"solid {name}"]
    for a, b, c in faces:
        lines.append("  facet normal 0 0 0")
        lines.append("    outer loop")
        for idx in (a, b, c):
            x, y, z = v[idx]
            lines.append(f"      vertex {x:.6g} {y:.6g} {z:.6g}")
        lines.append("    endloop")
        lines.append("  endfacet")
    lines.append(f"endsolid {name}\n")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines), encoding="utf-8")


def main():
    # Floor slab centered in xy, top face at y=0, 1x0.1x1 footprint.
    floor = ROOT / "assets" / "floor.stl"
    box_stl(floor, -0.5, 0.5, -0.1, 0.0, -0.5, 0.5, "floor")
    # Simple outer hopper safety walls (static).
    # Walls are centered boxes so Object's target-centroid placement maps
    # their centers cleanly to the left/right hopper boundaries.
    box_stl(ROOT / "assets" / "wall_left.stl", -0.01, 0.01, -0.3, 0.3, -0.5, 0.5, "wall_left")
    box_stl(ROOT / "assets" / "wall_right.stl", -0.01, 0.01, -0.3, 0.3, -0.5, 0.5, "wall_right")
    # Calibration/validation cases reuse the same floor asset beside their scenario.
    for rel in ("../calibration/restitution_drop", "../calibration/inclined_plane",
                "../calibration/angle_of_repose"):
        target = (ROOT / rel / "assets" / "floor.stl").resolve()
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(floor.read_bytes())
    print("generated STL assets under", ROOT)


if __name__ == "__main__":
    main()
