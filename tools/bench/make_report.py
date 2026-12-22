#!/usr/bin/env python3
"""Build plots and a PDF report from a tools/bench/run_all.sh result directory.

Usage: python3 tools/bench/make_report.py [results-dir]
Defaults to the newest tools/bench/results/* directory.
"""
from __future__ import annotations

import csv
import re
import sys
from collections import OrderedDict, defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages
from matplotlib.patches import Circle, Polygon, Rectangle


def load_csv(path: Path):
    with path.open(newline="") as fh:
        rows = [line for line in fh if line.strip() and not line.startswith("#")]
    return list(csv.DictReader(rows))


def load_parallel(path: Path):
    hopper = {}
    pile = defaultdict(list)
    kernel = defaultdict(dict)   # geometry -> kernel -> {"ms": [1T, maxT], "speedup": x}
    text = path.read_text()
    section = None
    model = None
    geometry = None
    for line in text.splitlines():
        if line.startswith("1. hopper"):
            section, model = 1, "hopper"
        elif line.startswith("2. 36-box"):
            section, model = 2, None
        elif line.startswith("3. single kernel"):
            section, model = 3, None
        elif section == 2 and line.startswith("  ") and not line.startswith("    "):
            model = line.strip()
        elif section == 3 and line.startswith("  geometry: "):
            geometry = line[len("  geometry: "):].strip()
            kernel[geometry] = {}
        m = re.search(r"threads=(\d+)\s+([\d.]+) ms/step\s+speedup ([\d.]+)x", line)
        if m and section == 1:
            hopper[int(m.group(1))] = (float(m.group(2)), float(m.group(3)))
        elif m and section == 2 and model:
            pile[model].append((int(m.group(1)), float(m.group(2)), float(m.group(3))))
        m = re.match(r"^\s{4}([A-Za-z0-9_-]+)\s+speedup ([\d.]+)x", line)
        if m and section == 3 and geometry:
            kernel[geometry][m.group(1)]["speedup"] = float(m.group(2))
        m = re.match(
            r"^\s{4}([A-Za-z0-9_-]+)\s+\d+ triangles\s+([\d.]+) ms\s+\((\d+) contacts\)",
            line,
        )
        if m and section == 3 and geometry:
            kn = kernel[geometry].setdefault(m.group(1), {})
            kn.setdefault("ms", []).append(float(m.group(2)))
            kn["contacts"] = int(m.group(3))
    return hopper, pile, kernel


# One color per solver across every plot, so the reader can trace a model
# through the whole report.
_MODEL_COLORS = {
    "sphere": "#17becf",
    "bruteforce": "#1f77b4",
    "penalty": "#2ca02c",
    "penalty-scalar": "#98df8a",
    "penalty-block": "#2ca02c",
    "hybrid-pair": "#e377c2",
    "penalty-boundary-aware": "#d62728",
    "hybrid": "#ff7f0e",
    "hybrid2d": "#ffbb78",
    "hybrid2d-pair": "#fdae6b",
    "hybrid-batch": "#bcbd22",
    "hybrid-batch (duplicate)": "#bcbd22",
    "convex": "#9467bd",
}


def mcolor(model: str, fallback_idx: int = 0) -> str:
    key = model.replace(" (duplicate)", "").strip()
    if model in _MODEL_COLORS:
        return _MODEL_COLORS[model]
    if key in _MODEL_COLORS:
        return _MODEL_COLORS[key]
    return _MODEL_COLORS.get("bruteforce", "#1f77b4") if fallback_idx == 0 else \
        plt.get_cmap("tab10").colors[fallback_idx % 10]


def bar_labels(ax, bars, fmt="{:.0f}", **kw):
    for b in bars:
        h = b.get_height()
        ax.annotate(fmt.format(h), (b.get_x() + b.get_width() / 2, h),
                    ha="center", va="bottom", fontsize=6.5, **kw)


def _setup_ax(title, caption):
    fig, ax = plt.subplots(figsize=(9, 5))
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 5)
    ax.axis("off")
    ax.set_title(title, fontsize=14, weight="bold")
    ax.text(0.2, 0.55, caption, fontsize=9.5, va="top", wrap=True)
    return fig, ax


def _grid_wall(ax, x, y, w, h, n=9):
    ax.add_patch(Rectangle((x, y), w, h, facecolor="#dbeafe",
                           edgecolor="#1d4ed8", lw=1.5))
    for i in range(1, n):
        ax.plot([x + w * i / n] * 2, [y, y + h], color="#60a5fa", lw=0.7)
        ax.plot([x, x + w], [y + h * i / n] * 2, color="#60a5fa", lw=0.7)


def make_setup_figures():
    import numpy as np

    figs = []

    # 1. solver_bench: coplanar walls
    fig, ax = _setup_ax(
        "Setup 1: Coplanar 4050-triangle walls",
        "Two 45x45 quad grids (4050 triangles each) in the SAME plane, laterally "
        "shifted by 1.5 mm. Coplanar overlapping pairs are the degenerate case: "
        "Newton penalty hits the iteration cap, so this workload isolates "
        "fallback/coplanar-path cost for scalar vs SIMD penalty and bf.")
    _grid_wall(ax, 1.2, 2.2, 3.2, 2.0)
    _grid_wall(ax, 4.7, 2.2, 3.2, 2.0)
    ax.annotate("", xy=(4.55, 3.2), xytext=(3.6, 3.2),
                arrowprops=dict(arrowstyle="<->", lw=1.5))
    ax.text(4.07, 3.45, "1.5 mm lateral shift", ha="center", fontsize=8)
    ax.text(2.8, 1.7, "wall A (z = 0)", ha="center")
    ax.text(6.3, 1.7, "wall B (z = 0, shifted)", ha="center")
    figs.append(("setup_coplanar_walls.png", fig))

    # 2. solver_bench: random oriented pairs
    fig, ax = _setup_ax(
        "Setup 2: Random oriented triangle pairs",
        "200 random triangles A x 1000 random triangles B (~200k pairs) in random "
        "positions and orientations. Measures general 3D triangle-triangle cost, "
        "accuracy agreement with bf, and fallback/failure rates.")
    rng = np.random.default_rng(7)
    for color, cx, label in (("#fca5a5", 2.6, "200 A"), ("#93c5fd", 7.4, "1000 B")):
        for _ in range(16):
            c = rng.normal([cx, 3.0], [0.75, 0.75])
            ang = rng.uniform(0, 2 * np.pi)
            r = rng.uniform(0.25, 0.5)
            pts = c + r * np.c_[np.cos(ang + np.arange(3) * 2.1),
                                np.sin(ang + np.arange(3) * 2.1)]
            ax.add_patch(Polygon(pts, closed=True, facecolor=color,
                                 edgecolor="#374151", alpha=0.85))
        ax.text(cx, 1.6, label, ha="center")
    ax.annotate("", xy=(6.7, 3.0), xytext=(3.3, 3.0),
                arrowprops=dict(arrowstyle="<->", lw=1.2, ls="--"))
    ax.text(5.0, 3.15, "all pairs tested", ha="center")
    figs.append(("setup_random_pairs.png", fig))

    # 3. solver_bench: parallel overlapping varied gaps
    fig, ax = _setup_ax(
        "Setup 3: Parallel overlapping triangles (varied gap)",
        "One triangle A tested against 200k nearly parallel triangles B aligned with it "
        "in projection (tiny rotation/offset), with a z gap varied over 0.5-3.5 mm. "
        "Exercises the near-parallel/coplanar fast path and Newton iteration counts.")
    a_pts = [[1.0, 2.4], [4.2, 2.4], [2.6, 4.1]]
    ax.add_patch(Polygon(a_pts, closed=True, facecolor="#fecaca",
                         edgecolor="#991b1b", lw=1.5))
    for i in range(7):
        dx, dy = 0.06 * i, 0.04 * i
        ang = 0.01 * i
        b_pts = [[5.2 + dx, 2.4 + dy], [8.4 + dx, 2.4 + dy],
                 [6.8 + dx, 4.1 + dy - ang]]
        ax.add_patch(Polygon(b_pts, closed=True, facecolor="none",
                             edgecolor="#1e3a8a", alpha=0.55, lw=0.9))
    for (x1, y1), (x2, y2) in zip(a_pts, [[5.2, 2.4], [8.4, 2.4], [6.8, 4.1]]):
        ax.plot([x1, x2], [y1, y2], ls=":", color="#9ca3af", lw=1)
    ax.text(2.6, 1.75, "A: single triangle", ha="center")
    ax.text(6.8, 1.75, "200k aligned B triangles", ha="center")
    ax.annotate("", xy=(9.6, 3.9), xytext=(9.6, 2.4),
                arrowprops=dict(arrowstyle="<->", lw=1.2))
    ax.text(9.4, 3.15, "z gap\n0.5-3.5 mm", ha="right", va="center")
    figs.append(("setup_parallel_overlap.png", fig))

    # 4. all_solvers_bench: convex cubes
    fig, ax = _setup_ax(
        "Setup 4: Convex cube pairs (GJK/EPA)",
        "200 cube pairs with separation from -4 mm (overlap) to +4 mm (gap), repeated "
        "100x. Measures convexContact GJK/EPA ns/pair, contact count, and distance/depth "
        "checksum.")
    for x, tone in ((2.1, "#fde68a"), (5.7, "#bfdbfe")):
        ax.add_patch(Rectangle((x, 2.1), 1.5, 1.5, facecolor=tone,
                               edgecolor="#111827", lw=1.5))
        ax.add_patch(Polygon([[x, 3.6], [x + 0.45, 4.0],
                              [x + 1.95, 4.0], [x + 1.5, 3.6]], closed=True,
                             facecolor=tone, edgecolor="#111827", lw=1.2))
        ax.add_patch(Polygon([[x + 1.5, 2.1], [x + 1.95, 2.5],
                              [x + 1.95, 4.0], [x + 1.5, 3.6]], closed=True,
                             facecolor=tone, edgecolor="#111827", lw=1.2))
    ax.annotate("", xy=(6.0, 2.85), xytext=(5.4, 2.85),
                arrowprops=dict(arrowstyle="<->", lw=1.4))
    ax.text(5.7, 1.55, "gap = -4 .. +4 mm", ha="center")
    ax.text(2.6, 1.55, "cube A", ha="center")
    ax.text(7.6, 1.55, "cube B", ha="center")
    figs.append(("setup_convex_cubes.png", fig))

    # 5. parallel_bench: hopper
    fig, ax = _setup_ax(
        "Setup 5: hopper.mbfcp (15 651 bodies)",
        "The real hopper scene: 15,625 spheres + 26 obstacle bodies (208 wall "
        "triangles), run for 20 steps. CollisionModel::Sphere measures driver, broadphase, and force "
        "scaling from 1 to 16 OpenMP threads.")
    ax.add_patch(Polygon([[1.2, 4.2], [2.7, 1.1], [7.3, 1.1],
                          [8.8, 4.2]], closed=True, facecolor="#f3f4f6",
                         edgecolor="#374151", lw=2))
    rng = np.random.default_rng(3)
    for _ in range(130):
        y = rng.uniform(1.2, 3.9)
        half = 1.0 + (4.2 - y) * 1.25
        x = rng.uniform(5.0 - half, 5.0 + half)
        ax.add_patch(Circle((x, y), 0.055, facecolor="#f59e0b",
                            edgecolor="#78350f", lw=0.4))
    ax.text(5.0, 0.8, "208 wall triangles / 15,651 bodies / 20 steps", ha="center")
    figs.append(("setup_hopper.png", fig))

    # 6. parallel_bench: 36-box pile
    fig, ax = _setup_ax(
        "Setup 6: 36-box pile + floor",
        "36 box bodies arranged in a 6x6 layer on a floor box (37 particles and 444 "
        "triangles total), 10 steps. Every engine model (Sphere, BruteForce, Penalty, "
        "boundary-aware, Hybrid, Convex) is timed on the same scene for 1..16 threads.")
    ax.add_patch(Rectangle((0.8, 1.0), 8.4, 0.5, facecolor="#d9f99d",
                           edgecolor="#3f6212"))
    size = 0.48
    for row in range(6):
        for col in range(6):
            x = 3.3 + col * 0.55
            y = 1.6 + row * 0.55
            ax.add_patch(Rectangle((x, y), size, size, facecolor="#fdba74",
                                   edgecolor="#7c2d12", lw=1.0))
    ax.text(5.0, 0.8, "36 boxes (6x6) + floor | 10 steps | 1..16 threads",
            ha="center")
    figs.append(("setup_box_pile.png", fig))

    # 7. parallel_bench: kernel call
    fig, ax = _setup_ax(
        "Setup 7: Full kernel call per geometry, 1 vs max threads",
        "Four geometries through the full detection path: coplanar walls "
        "(4050x4050, degenerate), a random soup beyond the 4 mm contact "
        "margin (1500x1500, zero contacts — pure solver arithmetic), "
        "near-parallel overlap stacks (mostly Newton failures) and a dense "
        "parallel stack (all pairs near, converging). Shows where gated "
        "bruteforce wins and where hybrid beats it.")
    _grid_wall(ax, 1.2, 2.6, 2.8, 1.6, n=7)
    _grid_wall(ax, 5.0, 2.6, 2.8, 1.6, n=7)
    ax.text(4.5, 1.95, "same wall pair, 1 thread vs N threads", ha="center",
            weight="bold")
    for i in range(8):
        ax.add_patch(Rectangle((0.9 + i * 1.05, 1.15), 0.85, 0.35,
                               facecolor="#a7f3d0", edgecolor="#065f46"))
    ax.text(5.0, 0.8, "N threads (up to 16)", ha="center", weight="bold")
    figs.append(("setup_kernel_call.png", fig))

    # 8. all_solvers_bench: wrapper calls
    fig, ax = _setup_ax(
        "Setup 8: Full wrapper calls on 4050-triangle walls",
        "The full narrowphase path (pair search, contactpoint construction, "
        "normal hardening, acceptance filtering, stats) for each solver variant "
        "on two same-plane 1.5 mm-shifted 4050-triangle walls. Setup 7 times the "
        "same path directly per kernel; this one compares solver variants.")
    _grid_wall(ax, 0.8, 3.4, 2.4, 1.2, n=7)
    _grid_wall(ax, 3.6, 3.4, 2.4, 1.2, n=7)
    ax.annotate("", xy=(5.0, 2.55), xytext=(5.0, 3.25),
                arrowprops=dict(arrowstyle="->", lw=1.2))
    boxes = ["pair search", "contact\npoints", "harden\nnormal", "filter + stats"]
    for i, label in enumerate(boxes):
        x = 0.8 + i * 2.2
        y = 1.5
        ax.add_patch(Rectangle((x, y), 1.8, 0.85, facecolor="#e9d5ff",
                               edgecolor="#6b21a8", lw=1.2))
        ax.text(x + 0.9, y + 0.425, label, ha="center", va="center", fontsize=8)
        if i < 3:
            ax.annotate("", xy=(x + 2.15, y + 0.425), xytext=(x + 1.8, y + 0.425),
                        arrowprops=dict(arrowstyle="->", lw=1.0))
    figs.append(("setup_wrapper_calls.png", fig))

    # 9. dense parallel stack: converging near-pair setup
    fig, ax = _setup_ax(
        "Setup 9: Dense parallel stack (all pairs near, converging)",
        "Two meshes of 2 mm right triangles confined to parallel planes 2 mm "
        "apart, rotated in-plane and jittered in a 0.5 mm box. Every A-B "
        "pair's closest-point distance is inside the 4 mm margin (measured "
        "100 % contacts, 0 % fallback), normals are parallel and planes "
        "separated, so penalty Newton converges on all pairs — SIMD "
        "penalty-block can solve every pair.")
    # two small planes, one below/one above, with repeated triangle glyphs
    for zoff, xoff, color in ((0, 0, "#fecaca"), (0, 3.4, "#bfdbfe")):
        ax.add_patch(Polygon([[xoff + 1.2, 1.9], [xoff + 2.8, 2.4],
                              [xoff + 1.7, 3.3]], closed=True,
                             facecolor=color, edgecolor="#374151", lw=1.2))
        for d in range(5):
            ox = xoff + 0.2 + 0.45 * d
            oy = 2.05 + 0.18 * d
            ax.add_patch(Polygon([[ox, oy], [ox + 0.35, oy + 0.12],
                                  [ox + 0.12, oy + 0.38]], closed=True,
                                 facecolor=color, edgecolor="#374151",
                                 lw=0.6, alpha=0.8))
    ax.annotate("", xy=(8.4, 3.0), xytext=(8.4, 2.0),
                arrowprops=dict(arrowstyle="<->", lw=1.2))
    ax.text(8.6, 2.5, "2 mm\nplane gap", va="center", fontsize=8)
    ax.text(3.3, 1.55, "all 200k pairs < 4 mm margin", ha="center", fontsize=8)
    figs.append(("setup_dense_stack.png", fig))

    return figs


def main():
    root = Path(__file__).resolve().parents[2]
    if len(sys.argv) > 1:
        res = Path(sys.argv[1])
    else:
        res = sorted((root / "tools/bench/results").iterdir())[-1]
    res = res.resolve()
    out = res / "plots"
    out.mkdir(exist_ok=True)

    # SSE2 rows are the AVX2 rows minus vector width; the report focuses on
    # AVX2 (the build you would ship) and ignores the sse2 variant.
    labels = [lab for lab in ("avx2",)
              if (res / f"{lab}-all_solvers.csv").exists()]
    assert labels, f"no benchmark CSVs in {res}"
    csvs = {lab: load_csv(res / f"{lab}-all_solvers.csv") for lab in labels}
    par = {}
    for lab in labels:
        p = res / f"{lab}-parallel_bench.txt"
        if p.exists():
            par[lab] = load_parallel(p)

    plt.rcParams.update({"font.size": 9, "figure.autolayout": True})
    colors = plt.get_cmap("tab10").colors
    figures = []

    # 1. pair-solver ns/pair (one thread): scalar vs SIMD per workload
    fig, axes = plt.subplots(1, max(len(labels), 1), figsize=(11.5, 4.8),
                             squeeze=False)
    for ax, lab in zip(axes[0], labels):
        rows = [r for r in csvs[lab] if r["section"] == "pair-solver"]
        workloads = list(OrderedDict.fromkeys(r["workload"] for r in rows))
        solvers = list(OrderedDict.fromkeys(r["solver"] for r in rows))
        w = 0.8 / len(solvers)
        for j, sname in enumerate(solvers):
            vals = [next((float(r["ns_per_pair"]) for r in rows
                          if r["workload"] == wl and r["solver"] == sname), 0)
                    for wl in workloads]
            fb = [next((float(r["fallback"]) for r in rows
                        if r["workload"] == wl and r["solver"] == sname), 0)
                  for wl in workloads]
            x = [i - 0.4 + (j + 0.5) * w for i in range(len(workloads))]
            bars = ax.bar(x, vals, w, label=sname, color=mcolor(sname, j))
            pairs = {"coplanar 4050-triangle walls (1.5 mm apart)": 498150,
                     "random oriented triangle pairs": 200000,
                     "parallel overlapping triangle pairs (varied gap)": 200000,
                     "dense parallel stack (all near converging)": 200000}
            for b, v, f, wl in zip(bars, vals, fb, workloads):
                label = f"{v:.0f}"
                total = pairs.get(wl)
                if f > 0 and sname != "bruteforce" and total:
                    pct = 100.0 * f / total
                    label += f"\n{pct:.0f}% fb"
                ax.annotate(label, (b.get_x() + b.get_width() / 2, v),
                            ha="center", va="bottom", fontsize=6, rotation=90)
        wl_short = {
            "coplanar 4050-triangle walls (1.5 mm apart)": "coplanar walls\n(degenerate)",
            "random oriented triangle pairs": "random oriented\n(general)",
            "parallel overlapping triangle pairs (varied gap)": "parallel overlap\n(easy)",
            "dense parallel stack (all near converging)": "dense parallel stack\n(all near)",
        }
        ax.set_xticks(range(len(workloads)))
        ax.set_xticklabels([wl_short.get(w, w) for w in workloads], fontsize=7.5)
        ax.set_ylabel("ns / pair (1 thread, lower is better)")
        ax.set_title(f"{lab} build")
        ax.grid(axis="y", alpha=0.3)
        ax.set_ylim(0, max(next(float(r["ns_per_pair"]) for r in rows
                                if r["solver"] == sv and r["workload"] == wl)
                           for sv in solvers for wl in workloads) * 1.18)
    handles, names = axes[0][0].get_legend_handles_labels()
    fig.legend(handles, names, loc="lower center", ncol=len(names), fontsize=8)
    fig.suptitle("Pair solver latency (1 thread): penalty scalar/block, "
                 "hybrid-pair / hybrid2d-pair, bf, boundary-aware", fontsize=11)
    fig.tight_layout(rect=(0, 0.08, 1, 0.94))
    figures.append(("pair_solvers.png", fig))

    # 1b. the comparison that reveals the difference: same solvers, three
    # geometries, 1 thread (left) and the only multithread pair-level data we
    # have, the 16.4M-pair kernel call at 1 vs max threads (right).
    fig, axes = plt.subplots(1, 2, figsize=(13.5, 5.0),
                             gridspec_kw={"width_ratios": [3, 2]})
    ax = axes[0]
    # collect: workload -> solver -> {build: ns}
    wl_order = ["coplanar 4050-triangle walls (1.5 mm apart)",
                "random oriented triangle pairs",
                "parallel overlapping triangle pairs (varied gap)",
                "dense parallel stack (all near converging)"]
    wl_short = {"coplanar 4050-triangle walls (1.5 mm apart)":
                "coplanar walls\n(degenerate)",
                "random oriented triangle pairs": "random oriented\n(general)",
                "parallel overlapping triangle pairs (varied gap)":
                "parallel overlap\n(easy)",
                "dense parallel stack (all near converging)":
                "dense parallel\nstack (all near)"}
    sol_order = ["bruteforce", "penalty-scalar", "penalty-block",
                 "hybrid-pair", "hybrid2d-pair", "penalty-boundary-aware"]
    data = {}
    data_fb = {}
    for lab in labels:
        for r in csvs[lab]:
            if r["section"] != "pair-solver":
                continue
            data.setdefault(r["workload"], {})\
                .setdefault(r["solver"], {})[lab] = float(r["ns_per_pair"])
            data_fb.setdefault(r["workload"], {})\
                .setdefault(r["solver"], {})[lab] = float(r["fallback"])
    wls = [w for w in wl_order if w in data]
    sols = [sv for sv in sol_order
            if any(sv in data[w] for w in wls)]
    slot = 0.0
    ticks, centers = [], []
    nb = max(len(labels), 1)
    group_w = len(sols) * nb * 0.28
    for w in wls:
        base = slot
        for si, sv in enumerate(sols):
            for k, lab in enumerate(labels):
                if sv not in data[w] or lab not in data[w][sv]:
                    continue
                v = data[w][sv][lab]
                x = slot + (si * nb + k) * 0.28
                b = ax.bar(x, v, 0.26, color=mcolor(sv, si),
                           alpha=0.5 if k == 0 and nb > 1 else 1.0)
                fbv = data_fb.get(w, {}).get(sv, {}).get(lab, 0.0)
                lbl = f"{v:.0f}"
                if fbv > 0 and sv != "bruteforce":
                    lbl += f"\nfb"
                ax.annotate(lbl,
                            (b[0].get_x() + b[0].get_width() / 2, v),
                            ha="center", va="bottom", fontsize=6)
        centers.append(base + group_w / 2 - 0.14)
        ticks.append(wl_short.get(w, w))
        slot += group_w + 0.9
    ax.set_xticks(centers)
    ax.set_xticklabels(ticks, fontsize=8.5)
    handles = [plt.Rectangle((0, 0), 1, 1, color=mcolor(sv, i)) for i, sv in enumerate(sols)]
    names = list(sols)
    ax.legend(handles, names, fontsize=7, ncol=3)
    ax.set_ylabel("ns / pair at 1 thread (lower is better)")
    ax.set_title("Pair solvers per geometry (1 thread); "
                 "fb = % pairs where Newton failed",
                 fontsize=9.5)
    ax.grid(axis="y", alpha=0.3)

    # right panel: multithread side of the same story on the random soup
    # (the general, beyond-margin regime a broadphase would hand over)
    ax2 = axes[1]
    xs, labels2 = [], []
    kx = 0
    geo = "random soup (general, beyond margin)"
    kernels = list(OrderedDict.fromkeys(
        k for lab in par for k in par[lab][2].get(geo, {})))
    for kn in kernels:
        for lab in par:
            ms = par[lab][2].get(geo, {}).get(kn, {}).get("ms")
            if ms and len(ms) >= 2:
                ax2.bar(kx - 0.19, ms[0], 0.36, color=mcolor(kn, 0), alpha=0.55)
                b = ax2.bar(kx + 0.19, ms[1], 0.36, color=mcolor(kn, 0))
                ax2.annotate(f"{ms[0]:.0f}", (kx - 0.19, ms[0]),
                             ha="center", va="bottom", fontsize=6)
                ax2.annotate(f"{ms[1]:.0f}", (kx + 0.19, ms[1]),
                             ha="center", va="bottom", fontsize=6)
        labels2.append(kn)
        kx += 1
    ax2.set_xticks(range(len(labels2)))
    ax2.set_xticklabels([{"penalty-boundary-aware": "penalty-b-aware",
                          "hybrid-batch": "hybrid-batch (dup)",
                          "hybrid-batch (duplicate)": "hybrid-batch (dup)"}
                         .get(x, x) for x in labels2],
                        rotation=15, ha="right", fontsize=8)
    ax2.set_yscale("log")
    ax2.set_ylabel("ms per kernel call (log)")
    ax2.set_title("Random-soup kernel at 1 vs max threads\n"
                  "(light = 1T, solid = maxT; log scale)", fontsize=10)
    ax2.grid(axis="y", alpha=0.3)
    fig.suptitle("Scalar vs SIMD across geometries (left) and 1 vs 16 "
                 "threads (right)", fontsize=11)
    fig.tight_layout(rect=(0, 0, 1, 0.93))
    figures.append(("scalar_vs_simd.png", fig))

    # 2. wrapper ms/call
    fig, ax = plt.subplots(figsize=(9, 4.5))
    title = None
    all_solvers = list(OrderedDict.fromkeys(
        r["solver"] for lab in labels for r in csvs[lab] if r["section"] == "wrapper"))
    w = 0.8 / len(labels)
    all_vals = []
    for j, lab in enumerate(labels):
        rows = {r["solver"]: r for r in csvs[lab] if r["section"] == "wrapper"}
        wthreads = next((r["threads"] for r in csvs[lab]
                         if r["section"] == "wrapper"), "1")
        vals = [float(rows[s]["ms_per_call"]) if s in rows else 0 for s in all_solvers]
        all_vals.extend(vals)
        y = [i - 0.4 + (j + 0.5) * w for i in range(len(all_solvers))]
        bars = ax.barh(y, vals, w,
                       color=[mcolor(sv, i) for i, sv in enumerate(all_solvers)])
        for b, v in zip(bars, vals):
            ax.annotate(f"{v:.0f}", (v * 1.12, b.get_y() + b.get_height() / 2),
                        va="center", fontsize=8)
        title = next((r["workload"] for r in csvs[lab] if r["section"] == "wrapper"), title)
    ax.set_yticks(range(len(all_solvers)))
    def _disp_solver(name):
        return {"hybrid-batch": "hybrid-batch (duplicate)",
                "penalty-boundary-aware": "penalty-b-aware"}.get(name, name)
    ax.set_yticklabels([_disp_solver(s) for s in all_solvers])
    ax.invert_yaxis()
    ax.set_xscale("log")
    ax.set_xlim(min(all_vals) * 0.6, max(all_vals) * 2.2)
    from matplotlib.ticker import FuncFormatter
    from matplotlib.ticker import NullLocator
    lo = min(all_vals) * 0.6
    hi = max(all_vals) * 2.2
    ticks = [t for t in (20, 50, 100, 200, 500, 1000, 2000, 5000, 10000)
             if lo <= t <= hi]
    ax.xaxis.set_major_locator(matplotlib.ticker.FixedLocator(ticks))
    ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:.0f}"))
    ax.xaxis.set_minor_locator(NullLocator())
    ax.set_xlabel(f"ms / wrapper call at {wthreads} threads (log scale)\n"
                  "one full narrowphase call, two 4050-triangle walls\n"
                  "(solver labels: hybrid-batch is the duplicate of hybrid; "
                  "penalty-b-aware = penalty-boundary-aware)")
    ax.set_title(f"Wrapper calls: {title}")
    ax.grid(axis="x", alpha=0.3)
    figures.append(("wrapper_calls.png", fig))

    # 3. 36-box pile thread scaling (AVX2 build).
    if par:
        def is_simd(model):
            return model == "penalty" or model.startswith("hybrid")

        fig, axes = plt.subplots(1, 2, figsize=(12.5, 4.8))

        # left panel: the SIMD question at ONE thread — ms/step per model.
        # SIMD-path models (penalty/hybrid) show both builds (light=sse2,
        # solid=avx2); the rest are averaged (SSE2/AVX2 diff = compile noise).
        ax = axes[0]
        models_1t = []
        for lab in par:
            for m in par[lab][1]:
                if m not in models_1t:
                    models_1t.append(m)
        preferred = ("sphere", "convex", "bruteforce", "penalty", "hybrid",
                     "hybrid2d", "hybrid-batch (duplicate)",
                     "penalty-boundary-aware")
        order = [m for m in preferred if m in models_1t]
        order += [m for m in models_1t if m not in order]
        for j, model in enumerate(order):
            vals_1t = [par[lab][1][model][0][1] for lab in par
                       if model in par[lab][1]]
            simd = is_simd(model)
            width = 0.36 if (simd and len(vals_1t) == 2) else 0.6
            for k, v in enumerate(vals_1t):
                off = 0 if len(vals_1t) == 1 else \
                    ((k - 0.5) * 0.38 if simd else (k - 0.5) * 0.38)
                b = ax.bar(j + off, v, width,
                           color=mcolor(model, j),
                           alpha=0.5 if (simd and len(vals_1t) == 2 and k == 0) else 1.0)
                ax.annotate(f"{v:.1f}",
                            (b[0].get_x() + b[0].get_width() / 2, v),
                            ha="center", va="bottom", fontsize=6.5)
        short = {"penalty-boundary-aware": "penalty-b-aware",
                 "hybrid-batch (duplicate)": "hybrid-batch (dup)",
                 "hybrid-pair": "hybrid (pair)",
                 "hybrid2d-pair": "hybrid2d (pair)"}
        ax.set_xticks(range(len(order)))
        ax.set_xticklabels([short.get(m, m) for m in order],
                           rotation=20, ha="right", fontsize=7.5)
        ax.set_yscale("log")
        ax.set_ylabel("ms / step at 1 thread (log scale)")
        ax.set_title("1 thread: which model is fastest?", fontsize=10)
        ax.grid(axis="y", alpha=0.3)
        ymin = min(par[lab][1][m][0][1] for lab in par for m in par[lab][1])
        ymax = max(par[lab][1][m][0][1] for lab in par for m in par[lab][1])
        ax.set_ylim(ymin * 0.6, ymax * 1.6)

        # right panel: how every engine model scales with threads (the
        # hybrid-batch duplicate is left out; it is the same code as hybrid)
        ax2 = axes[1]
        shown = []
        for lab in par:
            for m in par[lab][1]:
                if m not in shown and m != "hybrid-batch (duplicate)":
                    shown.append(m)
        for model in shown:
            for k, (lab, (_, pile, _)) in enumerate(par.items()):
                pts = sorted(pile.get(model, []))
                ax2.plot([p[0] for p in pts], [p[2] for p in pts],
                         marker="o", color=mcolor(model),
                         label=model, alpha=0.85,
                         lw=2.0 if is_simd(model) else 1.2)
        ax2.axhline(1.0, color="#9ca3af", lw=0.8)
        ax2.set_title("thread scaling, every engine model\n"
                      "(thick = SIMD-path models; hybrid-batch (dup) omitted)",
                      fontsize=10)
        ax2.set_ylabel("speedup vs 1 thread")
        ax2.grid(alpha=0.3)
        ax2.legend(fontsize=6, loc="lower right", ncol=2)
        for a in (ax2,):
            a.set_xscale("log", base=2)
            a.set_xticks([1, 2, 4, 8, 16])
            a.set_xticklabels([str(t) for t in a.get_xticks()])
            a.xaxis.set_minor_locator(matplotlib.ticker.NullLocator())
            a.set_xlabel("threads")
        ax2.set_ylim(0, max(ax2.get_ylim()[1], 7))
        fig.suptitle("36-box pile: SIMD at one thread (left) and thread "
                     "scaling (right)", fontsize=11)
        fig.tight_layout(rect=(0, 0, 1, 0.93))
        figures.append(("thread_scaling.png", fig))

    # 4. hopper ms/step (Sphere model has no SIMD path: fold SSE2/AVX2)
    if par:
        fig, ax = plt.subplots(figsize=(7, 4.2))
        merged = {}
        for lab, (hopper, _, _) in par.items():
            for t, (ms, sp) in hopper.items():
                merged.setdefault(t, []).append(ms)
        pts = sorted(merged.items())
        ax.plot([p[0] for p in pts],
                [sum(v) / len(v) for v in (p[1] for p in pts)],
                marker="o", color=colors[0],
                label=("mean of " + ", ".join(par)) if len(par) > 1
                else "avx2 build")
        ax.set_xscale("log", base=2)
        ax.set_xticks([1, 2, 4, 8, 16])
        ax.set_xticklabels([str(t) for t in ax.get_xticks()])
        ax.xaxis.set_minor_locator(matplotlib.ticker.NullLocator())
        ax.set_xlabel("threads")
        ax.set_ylabel("ms / step (lower is better)")
        ax.set_title("hopper.mbfcp, 15 651 bodies, Sphere (20 steps)\n"
                     "plateau = serial driver/broadphase dominates")
        ax.grid(alpha=0.3)
        ax.legend(fontsize=7)
        figures.append(("hopper.png", fig))

    # 5. kernel parallel time per geometry at max threads: hybrid family vs
    # gated bruteforce, per geometry.
    fig, axes = plt.subplots(1, 3, figsize=(14.5, 4.6))
    geo_names = [g for g in
                 ("coplanar walls (degenerate)",
                  "random soup (general, beyond margin)",
                  "parallel overlap (converging stacks)",
                  "dense parallel stack (all near converging)")
                 if any(g in par[lab][2] for lab in par)]
    if len(geo_names) > 3:
        fig, axes = plt.subplots(1, len(geo_names), figsize=(18, 4.6))
    else:
        fig, axes = plt.subplots(1, max(len(geo_names), 1), figsize=(14.5, 4.6))
    for ax, geo in zip(axes, geo_names):
        kernels = list(OrderedDict.fromkeys(
            k for lab in par for k in par[lab][2].get(geo, {})))
        kernels = [k for k in kernels if k != "hybrid-batch"]
        w = 0.8 / len(kernels)
        for j, kn in enumerate(kernels):
            for i, lab in enumerate(par):
                ms = par[lab][2][geo].get(kn, {}).get("ms")
                if not ms or len(ms) < 2:
                    continue
                x = j - 0.4 + (i + 0.5) * w
                b = ax.bar(x, ms[1], w, color=mcolor(kn, j))
                ax.annotate(f"{ms[1]:.0f}",
                            (b[0].get_x() + b[0].get_width() / 2, ms[1]),
                            ha="center", va="bottom", fontsize=6.5)
        ax.set_xticks(range(len(kernels)))
        ax.set_xticklabels([{"penalty-boundary-aware": "penalty-b-aware",
                             "hybrid-batch": "hybrid-batch (dup)"}
                            .get(k, k) for k in kernels],
                           rotation=20, ha="right", fontsize=7.5)
        # the headline: best hybrid-family model vs bruteforce at max threads
        if "bruteforce" in kernels and "hybrid" in kernels:
            for lab in par:
                msb = par[lab][2][geo].get("bruteforce", {}).get("ms")
                candidates = []
                for kn in ("hybrid", "hybrid2d"):
                    msv = par[lab][2][geo].get(kn, {}).get("ms")
                    if msv and len(msv) >= 2:
                        candidates.append((msv[1], kn))
                if msb and candidates and len(msb) >= 2:
                    best_ms, best_name = min(candidates)
                    ratio = (best_ms - msb[1]) / msb[1] * 100.0
                    verdict = (f"{best_name} {abs(ratio):.0f}% faster @maxT"
                               if ratio < 0 else
                               f"{best_name} +{ratio:.0f}% slower @maxT")
                    ax.set_title(f"{geo.split(' (')[0]}\n{verdict}",
                                 fontsize=9.5)
        ax.set_ylabel("ms per kernel call at max threads (log)")
        ax.grid(axis="y", alpha=0.3)
        ax.set_yscale("log")
    fig.suptitle("Kernel call time per geometry at max threads (lower is "
                 "better): hybrid family vs gated bruteforce\n"
                 "(hybrid and hybrid2d marked separately; speedup ratios per "
                 "model: thread_scaling.png)", fontsize=10)
    handles, names = axes[0].get_legend_handles_labels()
    fig.legend(handles, names, loc="lower center", ncol=5, fontsize=7)
    fig.tight_layout(rect=(0, 0.09, 1, 0.88))
    figures.append(("kernel_speedup.png", fig))

    # 6. convex GJK/EPA (measured but previously never plotted)
    fig, ax = plt.subplots(figsize=(7, 3.6))
    for j, lab in enumerate(labels):
        rows = [r for r in csvs[lab] if r["section"] == "convex"]
        if not rows:
            continue
        r = rows[0]
        ns = float(r["ns_per_pair"])
        contacts = int(r["contacts"])
        b = ax.barh([0], [ns], 0.5, color=mcolor("convex"))
        ax.annotate(f"{ns:.0f} ns/pair, {contacts}/200 within 4 mm",
                    (ns * 1.05, 0), va="center", fontsize=9)
    ax.set_yticks([])
    ax.set_xlim(0, 2000)
    ax.set_xlabel("ns per convex cube pair (lower is better)")
    ax.set_title("convexContact (GJK/EPA): 200 cube pairs,\n"
                 "gap -4 mm (overlap) to +4 mm, 100 reps", fontsize=10)
    ax.grid(axis="x", alpha=0.3)
    figures.append(("convex.png", fig))

    setup_figures = make_setup_figures()

    for name, fig in figures + setup_figures:
        fig.savefig(out / name, dpi=150)

    env = (res / "environment.txt").read_text() if (res / "environment.txt").exists() else ""
    commit = re.search(r"git_commit=(\S+)", env)
    date = re.search(r"date_utc=(\S+)", env)
    pdf_path = res / "report.pdf"
    with PdfPages(pdf_path) as pdf:
        cover = plt.figure(figsize=(11, 8.5))
        cover.text(0.08, 0.82, "Delta benchmark report", fontsize=26, weight="bold")
        lines = [
            f"Results: {res.name}",
            f"Date (UTC): {date.group(1) if date else 'unknown'}",
            f"Commit: {commit.group(1) if commit else 'unknown'}",
            f"Builds: {', '.join(labels)}",
            "",
            "Setup diagrams:",
            "  1. Coplanar 4050-triangle walls",
            "  2. Random oriented triangle pairs",
            "  3. Parallel overlapping triangles (varied gap)",
            "  4. Convex cube pairs (GJK/EPA)",
            "  5. hopper.mbfcp (15 651 bodies)",
            "  6. 36-box pile + floor",
            "  7. Single kernel call (4050-triangle walls)",
            "  8. Full wrapper calls",
            "  9. Dense parallel stack (near pairs, converging)",
            "",
            "Plots:",
            "  A. Pair-solver latency (ns/pair)",
            "  B. Per-geometry scalar/SIMD comparison + 1 vs max threads",
            "  C. Full wrapper call latency (ms/call)",
            "  D. 36-box pile thread scaling",
            "  E. hopper.mbfcp ms/step vs threads",
            "  F. Kernel call time per geometry at max threads",
            "  G. Convex GJK/EPA (cube pairs)",
        ]
        for i, line in enumerate(lines):
            weight = "bold" if line.endswith(":") else "normal"
            cover.text(0.08, 0.76 - i * 0.038, line, fontsize=10.5, weight=weight)
        pdf.savefig(cover)
        plt.close(cover)
        for fig in (f for _, f in setup_figures + figures):
            pdf.savefig(fig)
            plt.close(fig)

    print(f"wrote {pdf_path}")
    for name, _ in setup_figures + figures:
        print(f"wrote {out / name}")


if __name__ == "__main__":
    main()
