"""Generate simple visual explainers for the hopper benchmark improvements (PIL only)."""
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
OUT = os.path.join(ROOT, 'docs', 'benchmarks')
BG = (248, 249, 251)
INK = (30, 45, 58)
MUTED = (85, 100, 115)
BLUE = (70, 120, 220)
ORANGE = (220, 120, 60)
GREEN = (60, 165, 105)
PURPLE = (145, 95, 195)
GREY = (190, 200, 210)


def font(size, bold=False):
    paths = ('/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf' if bold
             else '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',
             '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf')
    for p in paths:
        if os.path.exists(p):
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def slide(title, subtitle, panels, footer=''):
    W, H = 1100, 620
    im = Image.new('RGB', (W, H), BG)
    dr = ImageDraw.Draw(im)
    dr.text((40, 26), title, fill=INK, font=font(27, True))
    dr.text((40, 66), subtitle, fill=MUTED, font=font(15))
    for panel in panels:
        x0, y0, x1, y1 = panel['box']
        dr.rounded_rectangle([x0, y0, x1, y1], radius=14,
                             fill=panel.get('fill', (255, 255, 255)),
                             outline=panel.get('outline', GREY), width=2)
        dr.text((x0 + 20, y0 + 14), panel['title'], fill=panel.get('accent', INK),
                font=font(20, True))
        y = y0 + 56
        for line in panel['lines']:
            col = MUTED
            prefix = ''
            f = font(15)
            if isinstance(line, tuple):
                if len(line) == 3:
                    line, col, prefix = line
                else:
                    line, col = line
            if prefix:
                dr.text((x0 + 20, y), prefix, fill=col, font=font(20, True))
            dr.text((x0 + (42 if prefix else 20), y), line, fill=col, font=f)
            y += 30
    if footer:
        dr.text((40, H - 38), footer, fill=MUTED, font=font(12))
    return im


def save(im, name):
    p = os.path.join(OUT, name)
    im.save(p)
    print('wrote', p)


def main():
    # 1. Before / after summary bars
    W, H = 1100, 560
    im = Image.new('RGB', (W, H), BG)
    dr = ImageDraw.Draw(im)
    dr.text((40, 26), 'Hopper benchmarks — total wall time before / after', fill=INK, font=font(27, True))
    dr.text((40, 66), '12 OpenMP threads, adaptive grid, --no-dump; lower is better', fill=MUTED, font=font(15))
    data = [('hopper_sph10000 (10k spheres)', 219.37, 34.81),
            ('hopper_gran1000 (1k granulates)', 85.86, 60.08)]
    left, right = 330, 860
    maxv = 230.0
    for i, (name, old, new) in enumerate(data):
        y = 180 + i * 190
        dr.text((40, y), name, fill=INK, font=font(18, True))
        for j, (label, val, col) in enumerate((('before', old, GREY), ('after', new, BLUE))):
            yy = y + 34 + j * 48
            dr.text((left - 75, yy + 12), label, fill=MUTED, font=font(14))
            x1 = left + int((right - left) * val / maxv)
            dr.rounded_rectangle([left, yy, x1, yy + 30], radius=6, fill=col)
            dr.text((x1 + 10, yy + 3), '%.1f s' % val, fill=INK, font=font(15, True))
        speed = old / new
        dr.text((880, y + 34), '%.2fx' % speed, fill=GREEN, font=font(34, True))
        dr.text((880, y + 78), 'faster', fill=GREEN, font=font(15, True))
    dr.text((40, H - 34), 'Numbers from hopper_sections.csv (both runs sequential, same machine).', fill=MUTED, font=font(12))
    save(im, 'improvement_speedup.png')

    # 2. Broadphase cache
    im = slide('Improvement 1 — cache the adaptive grid shortlist',
               'Biggest win: adaptive GridHierarchy was rebuilt from scratch on every step',
               [dict(box=(40, 130, 520, 510), title='Before: rebuild every step', accent=ORANGE,
                     lines=[
                         ('10 000 bodies → 10 000 cell entries', INK),
                         ('every step builds std::map cells', MUTED),
                         ('every step walks neighbour stencils', MUTED),
                         ('halo reach was 2× too large', MUTED),
                         ('sphere broadphase: 190 s', ORANGE),
                         ('granulate broadphase: 25.9 s', ORANGE),
                     ]),
                dict(box=(580, 130, 1060, 510), title='After: cached pairs + skin', accent=GREEN,
                     lines=[
                         ('half-halo reach (correct pair distance)', INK),
                         ('keep a shortlist of neighbour pairs', INK),
                         ('reuse while relative motion < skin/2', MUTED),
                         ('free fall: everyone moves together → reuse', MUTED),
                         ('rebuild only when the shortlist expires', MUTED),
                         ('filter shortlist by current halo every step', MUTED),
                         ('sphere broadphase: 190 → 15 s (12.7×)', GREEN),
                         ('granulate broadphase: 25.9 → 2.2 s (11.7×)', GREEN),
                     ])],
               footer='Analogy: keep a paper shortlist of likely neighbours instead of re-drawing the whole neighbourhood map every step.')
    save(im, 'improvement_broadphase_cache.png')

    # 3. Hybrid / obstacle filtering
    im = slide('Improvement 2 — smarter mesh–mesh narrowphase',
               'Whole-body AABB check + triangle AABB cache/scratch reuse + obstacle BVH filtering',
               [dict(box=(40, 130, 520, 510), title='Before', accent=ORANGE,
                     lines=[
                         ('candidate pair → allocate fresh vectors', MUTED),
                         ('build triangle AABB array for every pair', MUTED),
                         ('scan all hopper triangles per particle', MUTED),
                         ('goal: same bit-identical contacts', MUTED),
                         ('granulate narrowphase: 53.5 s', ORANGE),
                         ('sphere update (separate fix): 12.0 s', ORANGE),
                     ]),
                dict(box=(580, 130, 1060, 510), title='After', accent=GREEN,
                     lines=[
                         ('1. whole-body mesh AABB precheck', INK),
                         ('2. ObstacleBvh returns nearby obstacle triangles', INK),
                         ('3. keep a flat triangle list for query box', MUTED),
                         ('4. reuse per-thread scratch arrays', MUTED),
                         ('5. hybrid fallback stays bit-identical', MUTED),
                         ('granulate narrowphase: 53.5 → 51.9 s', GREEN),
                         ('sphere narrowphase: ~15.5 s (unchanged)', MUTED),
                     ])],
               footer='Obstacle triangles live in one flat array + one TriBvh; any solver can query it by a body AABB.')
    save(im, 'improvement_hybrid_scratch.png')

    # 4. Sphere update skip
    im = slide('Improvement 3 — skip pointless sphere updates',
               'Analytic spheres have no mesh; rotating an identity matrix every step is wasted work',
               [dict(box=(40, 130, 520, 510), title='Before', accent=ORANGE,
                     lines=[
                         ('10 000 spheres × every step:', INK),
                         ('• update rotation matrix', MUTED),
                         ('• loop over 0 mesh vertices', MUTED),
                         ('• update angle/vertices machinery', MUTED),
                         ('position / rotation section: 12.0 s', ORANGE),
                     ]),
                dict(box=(580, 130, 1060, 510), title='After', accent=GREEN,
                     lines=[
                         ('if no mesh vertices and no angular speed:', INK),
                         ('  skip rotation update', MUTED),
                         ('if no mesh vertices:', INK),
                         ('  skip vertex loop', MUTED),
                         ('meshes still update orientation/vertices', MUTED),
                         ('position / rotation section: 12.0 → 2.5 s (4.7×)', GREEN),
                     ])],
               footer='Only spheres benefit; granulate bodies with real meshes keep the full update path.')
    save(im, 'improvement_sphere_update.png')

    # 5. Obstacle BVH concept
    im = slide('Improvement 4 — one obstacle triangle index for every solver',
               'ObstacleBvh no longer depends on the collision model; it depends on obstacles existing',
               [dict(box=(40, 130, 520, 510), title='Flat obstacle triangle structure', accent=BLUE,
                     lines=[
                         ('floor mesh → triangles  ┐', INK),
                         ('hopper mesh → triangles ┤', INK),
                         ('                            ├→ one flat array', INK),
                         ('ObstacleBvh = one TriBvh tree', INK),
                         ('leaf holds up to 4 triangles', MUTED),
                         ('triMesh_[t] remembers source mesh', MUTED),
                     ]),
                dict(box=(580, 130, 1060, 510), title='Query path', accent=GREEN,
                     lines=[
                         ('sphere / free mesh AABB expanded by margin', INK),
                         ('→ tree lookup: nearby obstacle triangles', INK),
                         ('→ filter by obstacle mesh id', MUTED),
                         ('→ narrowphase sphere-mesh or hybrid', INK),
                         ('Hybrid now uses it too (previously Sphere/Convex only)', MUTED),
                         ('hybrid sphere/mesh contacts stay identical', MUTED),
                     ])],
               footer='Analogy: a library index for all wall/floor triangles; ask for only the page near a grain.')
    save(im, 'improvement_obstacle_bvh.png')


if __name__ == '__main__':
    main()
