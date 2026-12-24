"""Render one granulate scenario run (CSV dump) into an mp4.

Reads <dir>/{walls,shapes,particles}.csv + meta.txt written by granulate_scenarios,
draws orthographic silhouette polygons (convex granulates), and encodes with ffmpeg.

Usage:
  python3 render_scenarios.py --dir <run dir> --out <file.mp4>
"""
import argparse
import colorsys
import math
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 800, 600
TOPBAR = 64
BOTBAR = 42
FPS = 15

AZ = math.radians(35.0)
EL = math.radians(22.0)
# Camera basis: right, up, depth (towards viewer)
RIGHT = np.array([math.cos(AZ), 0.0, -math.sin(AZ)])
UP = np.array([-math.sin(EL) * math.sin(AZ), math.cos(EL),
               -math.sin(EL) * math.cos(AZ)])
DIR = np.array([math.cos(EL) * math.sin(AZ), math.sin(EL),
                math.cos(EL) * math.cos(AZ)])

LEVEL_COLOURS = {
    0: (120, 130, 150),
    1: (70, 120, 220),
    2: (60, 170, 110),
    3: (230, 150, 40),
    4: (210, 70, 80),
    5: (150, 90, 200),
    6: (40, 170, 190),
}


def level_colour(level):
    return LEVEL_COLOURS.get(level, (200, 100, 100))


def load_grid(path):
    if not os.path.exists(path):
        return {}
    frames = {}
    with open(path) as f:
        for ln in f:
            if not ln.strip() or ln.startswith('frame,'):
                continue
            row = [float(v) for v in ln.split(',')]
            frames.setdefault(int(row[0]), []).append(row[1:])
    return {fr: np.array(rows, dtype=float) for fr, rows in frames.items()}


def load_meta(path):
    meta = {}
    with open(path) as f:
        for line in f:
            if '=' in line:
                k, v = line.rstrip('\n').split('=', 1)
                meta[k] = v
    return meta


def load_walls(path):
    with open(path) as f:
        rows = [ln for ln in f if ln.strip() and not ln.startswith('x,')]
    if not rows:
        return np.zeros((0, 3, 3))
    a = np.array([[float(v) for v in ln.split(',')] for ln in rows])
    return a.reshape(-1, 3, 3)


def load_shapes(path):
    if not os.path.exists(path):
        return {}
    rows = []
    with open(path) as f:
        for ln in f:
            if not ln.strip() or ln.startswith('id,'):
                continue
            rows.append([float(v) for v in ln.split(',')])
    if not rows:
        return {}
    shapes = {}
    for row in rows:
        pid = int(row[0])
        shapes.setdefault(pid, []).append(row[2:5])
    return {pid: np.array(v, dtype=float) for pid, v in shapes.items()}


def load_spheres(path):
    if not os.path.exists(path):
        return {}
    out = {}
    with open(path) as f:
        for ln in f:
            if not ln.strip() or ln.startswith('id,'):
                continue
            pid, rad = ln.split(',')
            out[int(pid)] = float(rad)
    return out


def load_particles(path):
    data = np.loadtxt(path, delimiter=',', skiprows=1)
    if data.ndim == 1:
        data = data[None, :]
    frames = {}
    for row in data:
        fr = int(row[0])
        frames.setdefault(fr, []).append(row)
    return {fr: np.array(rows, dtype=float) for fr, rows in frames.items()}


def convex_hull(points):
    pts = sorted(set((float(x), float(y)) for x, y in points))
    if len(pts) <= 2:
        return pts
    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lower = []
    for p in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], p) <= 0:
            lower.pop()
        lower.append(p)
    upper = []
    for p in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], p) <= 0:
            upper.pop()
        upper.append(p)
    return lower[:-1] + upper[:-1]


def speed_colour(t):
    t = max(0.0, min(1.0, t))
    # blue (slow) -> cyan -> yellow -> red (fast)
    r, g, b = colorsys.hsv_to_rgb((240.0 - 240.0 * t) / 360.0, 0.78, 0.95)
    return (int(r * 255), int(g * 255), int(b * 255))


def font(size):
    for p in ('/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',
              '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'):
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def bounds(meta, walls, frames, shapes):
    pts = []
    if len(walls):
        pts.append(walls.reshape(-1, 3))
    b = [float(v) for v in meta.get('boundary', '0,0,0,1,1,1').split(',')]
    corners = np.array([[x, y, z] for x in (b[0], b[3]) for y in (b[1], b[4])
                        for z in (b[2], b[5])])
    pts.append(corners)
    for rows in list(frames.values())[::max(1, len(frames) // 12)]:
        pts.append(rows[:, 3:6])
    allp = np.vstack(pts)
    px = allp @ RIGHT
    py = allp @ UP
    # include particle radius margin
    rad = 0.025
    return px.min() - rad, px.max() + rad, py.min() - rad, py.max() + rad


DEFAULT_ZOOM = {
    'hopper_sph10000': 1.20,
    'hopper_gran1000': 1.20,
    'hopper100': 1.15,
    'hopper1': 1.10,
    's_pipe': 1.10,
}


def render(dirpath, outpath, zoom=None):
    meta = load_meta(os.path.join(dirpath, 'meta.txt'))
    if zoom is None:
        zoom = DEFAULT_ZOOM.get(meta.get('scenario', ''), 1.0)
    walls = load_walls(os.path.join(dirpath, 'walls.csv'))
    shapes = load_shapes(os.path.join(dirpath, 'shapes.csv'))
    sphere_radii = load_spheres(os.path.join(dirpath, 'spheres.csv'))
    frames = load_particles(os.path.join(dirpath, 'particles.csv'))
    grid_frames = load_grid(os.path.join(dirpath, 'grid.csv'))
    frame_ids = sorted(frames)
    max_speed = max((float(rows[:, 15].max()) for rows in frames.values()
                     if len(rows)), default=1.0)
    if max_speed <= 0:
        max_speed = 1.0

    # union of all local shape vertices for one padded array per particle id
    ids = sorted(shapes)
    # map particle id -> column index (mesh granulates only)
    id_to_col = {pid: k for k, pid in enumerate(ids)}
    if ids:
        maxv = max(shapes[pid].shape[0] for pid in ids)
        shape_arr = np.zeros((len(ids), maxv, 3), dtype=float)
        for pid in ids:
            sh = shapes[pid]
            shape_arr[id_to_col[pid], :sh.shape[0], :] = sh
            shape_arr[id_to_col[pid], sh.shape[0]:, :] = sh[0]
    else:
        maxv = 0
        shape_arr = np.zeros((0, 0, 3), dtype=float)

    xmin, xmax, ymin, ymax = bounds(meta, walls, frames, shapes)
    wall_pts = walls.reshape(-1, 3) if len(walls) else np.zeros((0, 3))
    if len(wall_pts):
        wpx = wall_pts @ RIGHT
        wpy = wall_pts @ UP
        xmin = min(xmin, wpx.min()); xmax = max(xmax, wpx.max())
        ymin = min(ymin, wpy.min()); ymax = max(ymax, wpy.max())
    b = [float(v) for v in meta.get('boundary', '0,0,0,1,1,1').split(',')]
    corners = np.array([[x, y, z] for x in (b[0], b[3]) for y in (b[1], b[4])
                        for z in (b[2], b[5])])
    cpx = corners @ RIGHT; cpy = corners @ UP
    if meta.get('scenario') == 'diagonal2':
        xmin = min(xmin, cpx.min()); xmax = max(xmax, cpx.max())
        ymin = min(ymin, cpy.min()); ymax = max(ymax, cpy.max())

    pad_px = 18
    scale = min((W - 2 * pad_px) / max(xmax - xmin, 1e-9),
                (H - TOPBAR - BOTBAR - 2 * pad_px) / max(ymax - ymin, 1e-9)) * zoom
    cx = 0.5 * (xmin + xmax)
    cy = 0.5 * (ymin + ymax)
    ox = W * 0.5
    oy = TOPBAR + (H - TOPBAR - BOTBAR) * 0.5

    def to_px(p):
        return (ox + (p[..., 0] - cx) * scale,
                oy - (p[..., 1] - cy) * scale)

    # wall triangles: project, shade, wireframe
    wall_polys = []
    for tri in walls:
        n = np.cross(tri[1] - tri[0], tri[2] - tri[0])
        ln = np.linalg.norm(n)
        shade = 0.75
        if ln > 0:
            n /= ln
            shade = 0.55 + 0.35 * abs(float(n @ DIR))
        q = tri @ RIGHT, tri @ UP
        px, py = to_px(np.stack([tri @ RIGHT, tri @ UP], axis=-1))
        wall_polys.append({
            'pts': [(float(a), float(b)) for a, b in zip(px, py)],
            'colour': (int(190 * shade), int(200 * shade), int(215 * shade)),
            'depth': float((tri @ DIR).mean()),
        })
    wall_polys.sort(key=lambda d: d['depth'])

    # box edges for diagonal2 (and all scenarios faint)
    box_edges = []
    if meta.get('scenario') == 'diagonal2':
        cs = corners
        edges = [(0, 1), (0, 2), (0, 4), (1, 3), (1, 5), (2, 3), (2, 6),
                 (3, 7), (4, 5), (4, 6), (5, 7), (6, 7)]
        for i, j in edges:
            p0 = cs[i] @ RIGHT, cs[i] @ UP
            p1 = cs[j] @ RIGHT, cs[j] @ UP
            a = to_px(np.array([p0, p1]))
            box_edges.append((float(a[0][0]), float(a[1][0]),
                              float(a[0][1]), float(a[1][1])))

    os.makedirs(os.path.join(dirpath, 'frames'), exist_ok=True)
    f_title = font(17)
    f_sub = font(12)
    f_small = font(10)

    for n, fr in enumerate(frame_ids):
        im = Image.new('RGB', (W, H), (248, 249, 251))
        dr = ImageDraw.Draw(im, 'RGBA')
        # walls first (behind)
        for wp in wall_polys:
            dr.polygon(wp['pts'], fill=wp['colour'] + (150,),
                       outline=(80, 95, 110, 170))
        if box_edges:
            for x0, x1, y0, y1 in box_edges:
                dr.line([(x0, y0), (x1, y1)], fill=(120, 130, 145, 150), width=1)

        # grid cells (adaptive/reluctant): wireframe cube per occupied cell,
        # coloured by refinement level.
        grows = grid_frames.get(fr)
        if grows is not None and len(grows):
            for gi in np.argsort(-grows[:, 1:4] @ DIR):
                lev = int(grows[gi, 0])
                cg = grows[gi, 1:4]
                edge = float(grows[gi, 4])
                half = 0.5 * edge
                corners8 = np.array([
                    [cg[0] - half, cg[1] - half, cg[2] - half],
                    [cg[0] + half, cg[1] - half, cg[2] - half],
                    [cg[0] - half, cg[1] + half, cg[2] - half],
                    [cg[0] + half, cg[1] + half, cg[2] - half],
                    [cg[0] - half, cg[1] - half, cg[2] + half],
                    [cg[0] + half, cg[1] - half, cg[2] + half],
                    [cg[0] - half, cg[1] + half, cg[2] + half],
                    [cg[0] + half, cg[1] + half, cg[2] + half]])
                q = np.stack([corners8 @ RIGHT, corners8 @ UP], axis=-1)
                gpx, gpy = to_px(q)
                col = level_colour(lev)
                for i, j in ((0, 1), (2, 3), (4, 5), (6, 7),
                             (0, 2), (1, 3), (4, 6), (5, 7),
                             (0, 4), (1, 5), (2, 6), (3, 7)):
                    dr.line([(gpx[i], gpy[i]), (gpx[j], gpy[j])],
                            fill=col + (170,), width=1)

        rows = frames[fr]
        if len(rows):
            pids = rows[:, 2].astype(int)
            centres = rows[:, 3:6]
            orient = rows[:, 6:15].reshape(-1, 3, 3).transpose(0, 2, 1)
            speeds = rows[:, 15]
            depth = np.einsum('ni,i->n', centres, DIR)
            is_sph = np.array([pid in sphere_radii for pid in pids])
            sph_pos = np.full(len(rows), -1, dtype=int)
            mesh_pos = np.full(len(rows), -1, dtype=int)
            # spheres: projected centres + pixel radius
            sph_xy = None
            if is_sph.any():
                sph_pos[is_sph] = np.arange(int(is_sph.sum()))
                cxy = np.stack([centres[is_sph] @ RIGHT, centres[is_sph] @ UP], axis=-1)
                cpx, cpy = to_px(cxy)
                sph_xy = (cpx, cpy, np.array([sphere_radii[pid] for pid in pids[is_sph]]))
            # mesh granulates: world vertices at once
            sx = sy = None
            if (~is_sph).any():
                mesh_pos[~is_sph] = np.arange(int((~is_sph).sum()))
                mesh_rows = ~is_sph
                sel = np.array([id_to_col[pid] for pid in pids[mesh_rows]])
                local = shape_arr[sel]
                world = centres[mesh_rows, None, :] + np.einsum(
                    'nij,nkj->nki', orient[mesh_rows], local)
                msx = world @ RIGHT
                msy = world @ UP
                msx, msy = to_px(np.stack([msx, msy], axis=-1))
                sx, sy = msx, msy
            order = np.argsort(depth)
            for i in order:
                col = speed_colour(float(speeds[i]) / max_speed)
                edge = tuple(int(c * 0.62) for c in col)
                if is_sph[i]:
                    cpx, cpy, rads = sph_xy
                    k = sph_pos[i]
                    rpx = max(1.5, float(rads[k]) * scale)
                    x0, y0 = float(cpx[k]), float(cpy[k])
                    dr.ellipse([x0 - rpx, y0 - rpx, x0 + rpx, y0 + rpx],
                               fill=col + (245,), outline=edge + (255,))
                else:
                    k = mesh_pos[i]
                    pts = convex_hull(zip(sx[k], sy[k]))
                    if len(pts) < 3:
                        continue
                    dr.polygon(pts, fill=col + (245,), outline=edge + (255,))
        # top/bottom bars
        dr.rectangle([0, 0, W, TOPBAR], fill=(252, 252, 253, 255))
        dr.line([(0, TOPBAR), (W, TOPBAR)], fill=(220, 224, 230, 255))
        dr.rectangle([0, H - BOTBAR, W, H], fill=(252, 252, 253, 255))
        dr.line([(0, H - BOTBAR), (W, H - BOTBAR)], fill=(220, 224, 230, 255))
        title = meta.get('title', meta.get('scenario', ''))
        dr.text((16, 10), title, fill=(30, 45, 55), font=f_title)
        dr.text((16, 36),
                "grid=%s   solver=hybrid   t=%.3f s   frame %d/%d" % (
                    meta.get('grid', ''), frames_time(rows),
                    n + 1, len(frame_ids)),
                fill=(80, 95, 110), font=f_sub)
        dr.text((16, H - 25),
                "dt=%s s   N=%d" % (
                    meta.get('dt', '?'), len(rows)),
                fill=(110, 125, 140), font=f_small)
        if grows is not None and len(grows):
            counts = {}
            for row in grows:
                lev = int(row[0])
                counts[lev] = counts.get(lev, 0) + 1
            lx = 150
            for lev in sorted(counts):
                col = level_colour(lev)
                dr.rectangle([lx, H - 26, lx + 9, H - 17], fill=col + (255,))
                dr.text((lx + 12, H - 27), "L%d:%d" % (lev, counts[lev]),
                        fill=(70, 85, 100), font=f_small)
                lx += 68
        # speed colour bar bottom right
        bx1, bx0, by = W - 20, W - 160, H - 22
        for k in range(bx0, bx1):
            c = speed_colour((k - bx0) / float(bx1 - bx0))
            dr.line([(k, by - 5), (k, by + 5)], fill=c + (255,))
        dr.rectangle([bx0, by - 6, bx1, by + 6], outline=(170, 180, 190, 255))
        dr.text((bx0 - 70, H - 30), "|v| 0", fill=(110, 125, 140), font=f_small)
        dr.text((bx1 + 3, H - 30), "max", fill=(110, 125, 140), font=f_small)
        im.save(os.path.join(dirpath, 'frames', 'frame_%04d.png' % n))

    os.makedirs(os.path.dirname(os.path.abspath(outpath)), exist_ok=True)
    cmd = ['ffmpeg', '-y', '-loglevel', 'error', '-framerate', str(FPS),
           '-i', os.path.join(dirpath, 'frames', 'frame_%04d.png'),
           '-c:v', 'libx264', '-pix_fmt', 'yuv420p', '-crf', '23', outpath]
    subprocess.check_call(cmd)
    # keep the frame PNGs out of the repo footprint after encoding
    shutil.rmtree(os.path.join(dirpath, 'frames'), ignore_errors=True)
    print('wrote', outpath)


def frames_time(rows):
    if len(rows) == 0:
        return 0.0
    return float(rows[0, 1])


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--dir', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--zoom', type=float, default=None)
    args = ap.parse_args()
    render(args.dir, args.out, args.zoom)
