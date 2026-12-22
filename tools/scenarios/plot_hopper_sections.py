"""Render the hopper section-time benchmark CSV into bar charts (PIL, no matplotlib).

Reads docs/benchmarks/hopper_sections.csv and writes one PNG per scenario.
"""
import csv
import os
from collections import defaultdict
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
CSV_PATH = os.path.join(ROOT, 'docs', 'benchmarks', 'hopper_sections.csv')

COLORS = {
    'Setup + engine build': (120, 130, 145),
    'Broadphase (grid + candidates)': (70, 120, 220),
    'Narrowphase (contact kernels)': (220, 110, 70),
    'Forces': (60, 170, 110),
    'Position / rotation update': (150, 90, 200),
    'State / logging': (160, 160, 90),
    'Loop overhead': (190, 190, 200),
}
SUBTITLES = {
    'hopper_sph10000': '10 000 spheres | adaptive GridHierarchy | 3 600 steps | dt=2e-4',
    'hopper_gran1000': '1 000 granulates | adaptive GridHierarchy | 6 000 steps | dt=1e-4',
}


def font(size, bold=False):
    paths = [
        '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf' if bold else
        '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',
        '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',
    ]
    for p in paths:
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def draw_chart(scenario, rows):
    W, H = 1100, 640
    left, right = 320, W - 170
    top, bottom = 160, H - 90
    bg = (248, 249, 251)
    im = Image.new('RGB', (W, H), bg)
    dr = ImageDraw.Draw(im)
    total = max(r[1] for r in rows)
    f_title = font(26, True)
    f_sub = font(15)
    f_lab = font(15)
    f_val = font(15, True)
    f_note = font(12)
    dr.text((40, 28), 'Hopper section-time benchmark — ' + scenario, fill=(25, 40, 52), font=f_title)
    dr.text((40, 68), SUBTITLES.get(scenario, ''), fill=(75, 90, 105), font=f_sub)
    dr.text((40, 94), 'Total: %.1f s (simulation + setup; excludes CSV dump and video encoding)' % total,
            fill=(75, 90, 105), font=f_sub)

    row_h = (bottom - top) / max(1, len(rows))
    bar_h = min(34, row_h * 0.55)
    max_v = max(r[1] for r in rows) or 1.0
    dr.line([(left, top - 8), (left, bottom + 4)], fill=(190, 200, 210), width=2)
    for i, (name, val) in enumerate(rows):
        cy = top + i * row_h + row_h * 0.5
        col = COLORS.get(name, (120, 130, 145))
        dr.text((left - 16, cy), name, fill=(40, 55, 68), font=f_lab, anchor='rm')
        x1 = max(left + 3, left + int((right - left) * val / max_v * 0.88))
        dr.rounded_rectangle([left + 2, cy - bar_h / 2, x1, cy + bar_h / 2],
                             radius=5, fill=col + (255,) if False else col)
        pct = 100.0 * val / total
        label = '%.2f s (%.1f%%)' % (val, pct)
        tx = x1 + 8
        if tx + 150 > W - 20:
            tx = max(left + 8, x1 - 170)
            tcol = (255, 255, 255)
        else:
            tcol = (50, 65, 78)
        dr.text((tx, cy), label, fill=tcol, font=f_val, anchor='lm')
    dr.text((40, H - 36),
            '12 OpenMP threads per run, run sequentially; optimized build (cached adaptive grid, hybrid scratch, sphere update skip). '
            'Broadphase = GridHierarchy rebuild + candidate generation/filtering; narrowphase = candidate evaluation.',
            fill=(110, 125, 140), font=f_note)
    out = os.path.join(ROOT, 'docs', 'benchmarks', f'hopper_sections_{scenario}.png')
    im.save(out)
    print('wrote', out)


def main():
    rows = defaultdict(list)
    with open(CSV_PATH) as f:
        for r in csv.DictReader(f):
            rows[r['scenario']].append((r['section'], float(r['seconds'])))
    for sc, items in rows.items():
        items.sort(key=lambda kv: -kv[1])
        draw_chart(sc, items)


if __name__ == '__main__':
    main()
