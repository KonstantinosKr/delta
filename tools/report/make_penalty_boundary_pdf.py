#!/usr/bin/env python3
"""Generate docs/penalty-boundary-aware.pdf (plain penalty vs boundary-aware)."""
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import getSampleStyleSheet, ParagraphStyle
from reportlab.lib.units import mm
from reportlab.lib import colors
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (SimpleDocTemplate, Paragraph, Spacer, Preformatted,
                                Table, TableStyle, PageBreak)

FONT_DIR = "/usr/share/fonts/truetype/dejavu"
pdfmetrics.registerFont(TTFont("DejaVu", f"{FONT_DIR}/DejaVuSans.ttf"))
pdfmetrics.registerFont(TTFont("DejaVu-Bold", f"{FONT_DIR}/DejaVuSans-Bold.ttf"))
pdfmetrics.registerFont(TTFont("DejaVu-Mono", f"{FONT_DIR}/DejaVuSansMono.ttf"))
pdfmetrics.registerFont(TTFont("DejaVu-Mono-Bold", f"{FONT_DIR}/DejaVuSansMono-Bold.ttf"))
from reportlab.pdfbase.pdfmetrics import registerFontFamily
registerFontFamily("DejaVu", normal="DejaVu", bold="DejaVu-Bold",
                   italic="DejaVu", boldItalic="DejaVu-Bold")

styles = getSampleStyleSheet()
body = ParagraphStyle("body", parent=styles["BodyText"], fontName="DejaVu",
                      fontSize=9.5, leading=13.5, spaceAfter=5)
small = ParagraphStyle("small", parent=body, fontSize=8, leading=11)
title = ParagraphStyle("title", parent=styles["Title"], fontName="DejaVu-Bold",
                       fontSize=18, leading=22, spaceAfter=4)
subtitle = ParagraphStyle("subtitle", parent=body, fontSize=10, leading=13,
                          textColor=colors.HexColor("#444444"), spaceAfter=12)
h1 = ParagraphStyle("h1", parent=body, fontName="DejaVu-Bold", fontSize=13,
                    leading=16, spaceBefore=10, spaceAfter=4,
                    textColor=colors.HexColor("#12355b"))
h2 = ParagraphStyle("h2", parent=body, fontName="DejaVu-Bold", fontSize=10.5,
                    leading=13, spaceBefore=8, spaceAfter=3)
eq = ParagraphStyle("eq", parent=body, fontName="DejaVu-Mono", fontSize=8.5,
                    leading=11.5, leftIndent=8, spaceBefore=2, spaceAfter=6,
                    backColor=colors.HexColor("#f4f6f8"))
code = ParagraphStyle("code", parent=body, fontName="DejaVu-Mono", fontSize=8,
                      leading=10.5, leftIndent=6, spaceBefore=4, spaceAfter=6,
                      backColor=colors.HexColor("#f4f6f8"))
bullet = ParagraphStyle("bullet", parent=body, leftIndent=12, bulletIndent=3,
                        spaceAfter=2)

story = []
def P(t, s=body): story.append(Paragraph(t, s))
def E(t): story.append(Preformatted(t, eq))
def C(t): story.append(Preformatted(t, code))
def B(t): story.append(Paragraph("&bull; " + t, bullet))

P("Triangle–Triangle Distance:<br/>Plain Penalty vs Penalty Boundary-Aware", title)
P("Delta contact detection — mathematical notes and implementation reference<br/>"
  "Date: 2026-12-20", subtitle)

P("This note explains the two triangle-triangle contact solvers in Delta, their "
  "mathematical formulations, why the plain penalty method struggles on boundary "
  "and coplanar configurations, and how the separate penalty boundary-aware model "
  "solves those cases exactly.", body)

P("1. Notation and the triangle-distance problem", h1)
P("Let triangle A have vertices A<sub>0</sub>, A<sub>1</sub>, A<sub>2</sub> and "
  "triangle B have vertices B<sub>0</sub>, B<sub>1</sub>, B<sub>2</sub>. Define "
  "edge vectors BA = A<sub>1</sub>−A<sub>0</sub>, CA = A<sub>2</sub>−A<sub>0</sub>, "
  "ED = B<sub>1</sub>−B<sub>0</sub>, FD = B<sub>2</sub>−B<sub>0</sub>.")
E("x(a,b) = A0 + a·BA + b·CA          (triangle A, (a,b) in simplex SA)\n"
  "y(g,d) = B0 + g·ED + d·FD          (triangle B, (g,d) in simplex SB)\n"
  "SA = { (a,b) : a >= 0, b >= 0, a+b <= 1 }\n"
  "SB = { (g,d) : g >= 0, d >= 0, g+d <= 1 }")
P("The squared distance problem is the convex quadratic program")
E("minimize   f(a,b,g,d) = ||x(a,b) − y(g,d)||²\n"
  "subject to h(a,b,g,d) <= 0, with the six inequalities\n"
  "  h = ( −a, −b, a+b−1, −g, −d, g+d−1 ) <= 0.")
P("For a candidate pair, the closest points P = x(a,b) on A and Q = y(g,d) on B "
  "have distance d = ||P − Q||. Contact is accepted when d <= ε<sub>A</sub> + ε<sub>B</sub>; "
  "the contact normal is (P − Q)/d oriented from B toward A (master-A convention). "
  "Contact point is the midpoint of (P,Q), and triangle contacts use depth = 0 "
  "(contact-only policy).")

P("2. Plain penalty solver (Algorithm 5)", h1)
P("The plain solver replaces the six inequalities by a quadratic penalty:")
E("P(a,b,g,d) = ||x − y||² + ρ · Σ<sub>i=1..6</sub> max(0, h<sub>i</sub>)²\n"
  "∇P = ∇f + 2ρ Σ max(0,h<sub>i</sub>) ∇h<sub>i</sub>\n"
  "H = H<sub>f</sub> + 2ρ Σ<sub>active</sub> ∇h<sub>i</sub> ∇h<sub>i</sub><sup>T</sup> + δ I\n"
  "x<sub>k+1</sub> = x<sub>k</sub> − H<sup>−1</sup> ∇P")
P("Starting from (0.33, 0.33, 0.33, 0.34) (the implementation starts at 0.33 in all "
  "four coordinates), Newton steps are capped at 8. The constants are derived from "
  "the mean squared edge length s² of both triangles:")
E("s² = ( |BA|² + |CA|² + |BC|² + |ED|² + |FD|² + |FG|² ) / 6\n"
  "ρ = 1e10 · s²,   δ = 1e-6 · s²,   tol = 1e-14 · s²,   cap = 8")
P("The certificate requires both conditions:")
E("residual:     ∇P · ∇P <= tol²\n"
  "feasibility:  h_i <= 1e-15   for all six simplex inequalities")
P("Additional guards: a triangle is degenerate when its normalized edge cross has "
  "sin²θ <= 1e-24, and pairs whose computed distance² is at roundoff level "
  "(d² <= 1e-24·s²) are also reported as failed so hybrid/fallback paths can use "
  "brute force and preserve exact touching contacts.")

P("Why boundary and coplanar cases fail in the plain interior penalty", h2)
B("<b>Boundary optima:</b> the true minimiser of the convex QP often lies on an edge "
  "or vertex of one or both simplexes. The penalty method approaches an active "
  "constraint from outside, leaving a finite-ρ violation > 1e-15, so the strict "
  "feasibility certificate rejects it.")
B("<b>Rank deficiency:</b> parallel or face-to-face pairs give a flat Hessian "
  "direction (many points have the same distance); δI fixes singularity but not "
  "the active-set geometry.")
B("<b>Coplanar overlap:</b> the distance is zero and the closest-point set is a "
  "2D region (non-unique), so the minimiser is not identifiable from the "
  "interior penalty equations. A normal also needs additional face/body geometry.")
B("In the old benchmark comparison log, coplanar walls and random oriented pairs "
  "failed the penalty certificate 100% of the time; hybrid then reran brute force "
  "for every pair, so it paid penalty plus brute force.")

P("Coplanar fast path in the current plain penalty/hybrid", h2)
P("To stop wasting Newton iterations, current plain penalty and hybrid use a "
  "cheap scale-relative coplanarity pre-check:")
E("|nA × nB| <= 1e-6,   both triangles nondegenerate,\n"
  "|(B0 − A0) · nA| <= 1e-6 · sqrt(s²)")
P("If true, the solver flags the pair before Newton. In <b>hybrid</b> the pair goes "
  "to <b>bfSolver</b>; in the standalone <b>penalty()</b> wrapper failed pairs also "
  "rerun <b>bfSolver</b> so the reported contact is exact. Coplanar contacts are "
  "therefore now correct, and hybrid avoids the 8 wasted Newton steps — but this is "
  "still brute force for that pair, not a boundary-aware penalty solve.")

P("3. Penalty boundary-aware solver", h1)
P("The separate penalty boundary-aware model keeps the plain interior penalty "
  "solver only for certified interior separated solutions, and handles every "
  "other configuration with exact boundary/feature geometry.")
C("penaltyBoundaryAwareSolver:\n"
  "  1. Build triangle data; compute s2 and normalized face normals.\n"
  "  2. degenerate = s2<=0 or sin²(edge cross)<=1e-24 on A or B\n"
  "  3. parallel/coplanar test on unit face normals\n"
  "  4. if not degenerate and not coplanar:\n"
  "       run penaltySolver (capped Newton)\n"
  "       if certified and not near-zero:\n"
  "         accept only if closest points are strictly interior\n"
  "         (barycentric > 1e-9 and < 1-1e-9 for both triangles)\n"
  "         -> return penalty result\n"
  "  5. otherwise:\n"
  "       if nondegenerate and (coplanar or parallel):\n"
  "         solve in a 2D orthonormal plane basis (parallelFaceSolver)\n"
  "       else:\n"
  "         solve exactFeatureSolver (6 vertex-face + 9 edge-edge)\n"
  "  6. deterministic tie-breaking; finite fallback for degenerate triangles")

P("Exact boundary solver", h2)
P("For two segments A(s) = A<sub>2</sub> + s·u and B(t) = B<sub>2</sub> + t·v with "
  "u = A<sub>1</sub>−A<sub>2</sub>, v = B<sub>1</sub>−B<sub>2</sub>, w = A<sub>2</sub>−B<sub>2</sub>:")
E("a = u·u, b = u·v, c = v·v, d = u·w, e = v·w, D = ac − b²\n"
  "unconstrained: s = (be − cd)/D,  t = (ae − bd)/D\n"
  "clamp (s,t) to [0,1] with the standard piecewise regions\n"
  "P = A2 + s·u,  Q = B2 + t·v,  d = ||P − Q||")
P("For a point P against triangle (V0,V1,V2), the closest point is found by "
  "projecting onto the affine plane and then selecting the Voronoi region "
  "(vertex/edge/interior) with barycentric coordinates s,t; this is the standard "
  "7-region Eberly test. The solver evaluates:")
B("9 edge-edge candidates (3 edges of A × 3 edges of B),")
B("6 vertex-face candidates (3 vertices of B against A, 3 vertices of A against B).")
P("The minimum is selected with the same tie order as brute force: vertex-face "
  "wins ties over edge-edge; earlier candidates win equal distances. This makes "
  "boundary witnesses deterministic and, when a vertex-face/edge-edge primitive "
  "is selected, bit-identical to the brute-force primitive.")

P("Coplanar and parallel-face solver", h2)
P("For parallel faces (including coplanar), the two plane normals nA, nB are "
  "parallel within tolerance. Choose an orthonormal 2D basis in A's plane:")
E("e1 = normalize(A1 − A0),   e2 = normalize(nA × e1)\n"
  "project A and B onto (e1,e2): A2_i=(d_i·e1,d_i·e2), B2_i=(...)\n"
  "run exactFeatureSolver in 2D -> (p2D, q2D)\n"
  "lift P = A0 + e1·p2D.x + e2·p2D.y  (on A's plane)\n"
  "base = A0 + e1·q2D.x + e2·q2D.y\n"
  "h = (B0 − base)·nB\n"
  "Q = base + h·nB                    (project onto B's plane)\n"
  "d = ||P − Q||")
P("The 3D squared distance is the 2D projected squared distance plus the plane "
  "offset h². Overlapping coplanar triangles return zero distance; separated "
  "coplanar triangles return the exact 2D edge/vertex distance. The 2D tie order "
  "is deterministic and mirrors the brute-force solution.")

P("Why the feature set is complete", h2)
P("The objective f is convex and the feasible set is the product of two "
  "2D simplexes. At a global minimiser, each closest point lies in a face of its "
  "simplex: vertex, open edge, or open face interior. Therefore the minimum is one "
  "of: (i) vertex-face, (ii) edge-edge, (iii) face-face with both closest points "
  "interior. In case (iii), the connecting vector must be perpendicular to both "
  "face normals, which implies the faces are parallel. Cases (i)–(ii) are covered "
  "by the 6+9 feature solver; case (iii) and coplanar faces are covered by the "
  "2D parallel-face solver. Degenerate triangles are handled by the finite "
  "fallback, and near-zero/touching distances use the same contact normal "
  "hardening as the plain kernel.")

P("4. Comparison", h1)
data = [
    ["Property", "Plain penalty", "Penalty boundary-aware"],
    ["Interior separated pair", "Penalty Newton; certified",
     "Penalty Newton; certified + interior check"],
    ["Edge-edge / vertex-face optimum",
     "Penalty fails certificate; current penalty()/hybrid falls back to bf",
     "Exact 6+9 feature solver, deterministic tie order, no bf rerun"],
    ["Coplanar / parallel faces",
     "Coplanar pre-check flags failed; bf fallback",
     "2D orthonormal basis projection + exact feature solver"],
    ["Degenerate / near-zero",
     "Guards flag failed; bf fallback",
     "Exact feature solver / finite fallback; hardenNormal"],
    ["Iteration cap", "8 Newton steps (4x4 solve each)",
     "8 Newton steps only for interior; otherwise feature solve"],
    ["Certified result", "Interior feasible + residual + near-zero guards",
     "Interior feasible + strict interior barycentric + exact boundary"],
    ["Contact output", "d<=εA+εB, midpoint, B→A normal, depth=0",
     "Same formula and conventions"],
    ["Performance",
     "Fast when interior converges; pays Newton + bf on boundary pairs",
     "Fast interior; exact boundary cost similar to feature/bf; may attempt penalty before boundary fallback on non-coplanar pairs"],
]
t = Table(data, colWidths=[36*mm, 66*mm, 76*mm])
t.setStyle(TableStyle([
    ("FONTNAME", (0,0), (-1,-1), "DejaVu"),
    ("FONTSIZE", (0,0), (-1,-1), 7.5),
    ("LEADING", (0,0), (-1,-1), 10),
    ("BACKGROUND", (0,0), (-1,0), colors.HexColor("#dce6f1")),
    ("FONTNAME", (0,0), (-1,0), "DejaVu-Bold"),
    ("GRID", (0,0), (-1,-1), 0.4, colors.HexColor("#999999")),
    ("VALIGN", (0,0), (-1,-1), "TOP"),
    ("ROWBACKGROUNDS", (0,1), (-1,-1), [colors.white, colors.HexColor("#f7f7f7")]),
    ("LEFTPADDING", (0,0), (-1,-1), 3),
    ("RIGHTPADDING", (0,0), (-1,-1), 3),
]))
story.append(t)
story.append(Spacer(1, 6))

P("5. Implementation map and validation", h1)
C("Plain penalty + coplanar fast path:\n"
  "  src/dim3/contact/detection/penalty.{h,cpp}\n"
  "  src/dim3/contact/detection/coplanar.h\n"
  "  src/dim3/contact/detection/hybrid.cpp\n"
  "  tests/narrowphase_test.cpp\n\n"
  "Boundary-aware model:\n"
  "  src/dim3/contact/detection/penalty_boundary_aware.{h,cpp}\n"
  "  CollisionModel::PenaltyBoundaryAware in src/core/data/Meta.h\n"
  "  CLI: delta --collision-model penalty-boundary-aware\n"
  "  tests/penalty_boundary_aware_test.cpp\n\n"
  "Current validation: 16/16 serial ctest targets pass, including\n"
  "  narrowphase (coplanar fast path + bit-identical bf/hybrid checks)\n"
  "  penalty_boundary_aware (feature cases + random batch comparison to bf)\n"
  "  parallel (OpenMP determinism)")
P("The boundary-aware tests cover vertex-face, edge-edge, parallel separated "
  "overlap/disjoint, coplanar overlap/separated/opposite winding, touching, "
  "degenerate triangles, contact conventions, and 120 random multi-triangle pair "
  "batches versus the brute-force oracle. Existing 16-test suite was run after "
  "both models were merged.")

P("6. Limitations and performance notes", h1)
B("Epsilon/coverage: boundary-aware emits one contact per triangle pair with the "
  "zero-depth triangle policy, matching existing triangle narrowphase; it does not "
  "create a contact manifold or a penetration depth for intersecting triangle "
  "soups.")
B("Non-uniqueness: coplanar overlapping faces have many equally close witness "
  "points. The solver chooses a deterministic witness; normal hardening supplies "
  "a valid unit normal when distance is zero. For body-level contact depth/normal "
  "on convex bodies, use the convex GJK/EPA path.")
B("No benchmark has been run for the new boundary-aware path yet. Compared with "
  "plain penalty + hybrid fallback, it should avoid a second full brute-force "
  "call on boundary pairs when the feature solver is exact; measure ms/pair and "
  "fallback rates on a dedicated machine before quoting speedups.")
B("The plain penalty benchmark log's coplanar/random failure rates predate the "
  "new coplanar pre-check and penalty/hybrid bf fallback; re-run "
  "tools/bench/run_comparisons.sh after these changes.")
B("Triangle contact depth remains zero at this layer; sphere/convex paths use "
  "their own depth models. All force signs use the master-A (B→A) normal "
  "convention.")

doc = SimpleDocTemplate("/workspace/delta/docs/penalty-boundary-aware.pdf",
                        pagesize=A4,
                        leftMargin=16*mm, rightMargin=16*mm,
                        topMargin=15*mm, bottomMargin=15*mm,
                        title="Penalty vs Penalty Boundary-Aware",
                        author="Delta")
doc.build(story)
print("wrote /workspace/delta/docs/penalty-boundary-aware.pdf")
