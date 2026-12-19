/*
 * Convex narrowphase: support mapping, GJK distance and EPA penetration.
 *
 * This file is part of Delta and is distributed under the MIT license.
 */

#include "dim3/contact/detection/convex_narrowphase.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

namespace delta {
namespace contact {
namespace detection {

namespace {

inline Point3 addv(const Point3& a, const Point3& b)
{
  return {{a[0] + b[0], a[1] + b[1], a[2] + b[2]}};
}

inline Point3 subv(const Point3& a, const Point3& b)
{
  return {{a[0] - b[0], a[1] - b[1], a[2] - b[2]}};
}

inline Point3 mulv(const Point3& a, iREAL s)
{
  return {{a[0] * s, a[1] * s, a[2] * s}};
}

inline Point3 negv(const Point3& a)
{
  return {{-a[0], -a[1], -a[2]}};
}

inline iREAL dotv(const Point3& a, const Point3& b)
{
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline Point3 crossv(const Point3& a, const Point3& b)
{
  return {{a[1] * b[2] - a[2] * b[1],
           a[2] * b[0] - a[0] * b[2],
           a[0] * b[1] - a[1] * b[0]}};
}

inline iREAL len2v(const Point3& a)
{
  return dotv(a, a);
}

inline iREAL lenv(const Point3& a)
{
  return std::sqrt(len2v(a));
}

inline Point3 normalize(const Point3& a)
{
  const iREAL l = lenv(a);
  if (l > 0)
    return mulv(a, 1 / l);
  return {{0, 0, 0}};
}

Point3 meanVertex(const ConvexBody& body)
{
  Point3 c = {{0, 0, 0}};
  for (const Point3& p : body.vertices)
    c = addv(c, p);
  if (!body.vertices.empty())
    c = mulv(c, 1 / static_cast<iREAL>(body.vertices.size()));
  return c;
}

/* Diameter measured relative to the body centroid, independent of any
 * world-space offset. */
iREAL bodyDiameter(const ConvexBody& body)
{
  if (body.vertices.empty())
    return 0;
  const Point3 c = meanVertex(body);
  iREAL d2 = 0;
  for (const Point3& p : body.vertices)
    d2 = std::max(d2, len2v(subv(p, c)));
  return 2 * std::sqrt(d2);
}

/* Characteristic size used to scale tolerances. */
iREAL pairScale(const ConvexBody& a, const ConvexBody& b)
{
  if (a.vertices.empty() || b.vertices.empty())
    return 1;
  const iREAL da = bodyDiameter(a);
  const iREAL db = bodyDiameter(b);
  const iREAL s = std::max(da, db);
  return s > 1e-12 ? s : 1e-12;
}

/* Body-relative tolerance plus the cancellation floor of support points at
 * their world-space distance from the origin: each support coordinate carries
 * ~eps*|p| rounding, so the Minkowski difference has a noise floor of about
 * 8*eps*max|vertex|. This is the offset-relative contact floor: at |p|~1e9 it
 * is ~3e-6 for doubles, well below representable gaps such as 1e-5, yet large
 * enough that genuine touching is not lost to cancellation noise. */
iREAL solveTolerance(const ConvexBody& a, const ConvexBody& b, iREAL scale)
{
  iREAL m2 = 0;
  for (const Point3& p : a.vertices)
    m2 = std::max(m2, len2v(p));
  for (const Point3& p : b.vertices)
    m2 = std::max(m2, len2v(p));
  return 1e-10 * scale + 8 * std::numeric_limits<iREAL>::epsilon() * std::sqrt(m2);
}

struct SupportPoint
{
  Point3 w; /* a - b */
  Point3 a; /* support on A */
  Point3 b; /* support on B */
};

SupportPoint minkowskiSupport(const ConvexBody& a, const ConvexBody& b,
                              const Point3& dir)
{
  const Point3 pa = supportPoint(a, dir);
  const Point3 pb = supportPoint(b, negv(dir));
  return {subv(pa, pb), pa, pb};
}

void closestOnSegment(const Point3& p, const Point3& a, const Point3& b,
                      iREAL w[2])
{
  const Point3 ab = subv(b, a);
  const iREAL d = len2v(ab);
  if (!(d > 0))
  {
    w[0] = 1;
    w[1] = 0;
    return;
  }
  iREAL t = dotv(subv(p, a), ab) / d;
  if (t < 0)
    t = 0;
  else if (t > 1)
    t = 1;
  w[0] = 1 - t;
  w[1] = t;
}

/* Barycentric weights of the closest point on triangle (a, b, c) to p. */
void closestOnTriangle(const Point3& p, const Point3& a, const Point3& b,
                       const Point3& c, iREAL w[3])
{
  const Point3 ab = subv(b, a);
  const Point3 ac = subv(c, a);
  const Point3 ap = subv(p, a);

  const iREAL d1 = dotv(ab, ap);
  const iREAL d2 = dotv(ac, ap);
  if (d1 <= 0 && d2 <= 0)
  {
    w[0] = 1; w[1] = 0; w[2] = 0;
    return;
  }

  const Point3 bp = subv(p, b);
  const iREAL d3 = dotv(ab, bp);
  const iREAL d4 = dotv(ac, bp);
  if (d3 >= 0 && d4 <= d3)
  {
    w[0] = 0; w[1] = 1; w[2] = 0;
    return;
  }

  const iREAL vc = d1 * d4 - d3 * d2;
  if (vc <= 0 && d1 >= 0 && d3 <= 0 && d1 - d3 > 0)
  {
    const iREAL v = d1 / (d1 - d3);
    w[0] = 1 - v; w[1] = v; w[2] = 0;
    return;
  }

  const Point3 cp = subv(p, c);
  const iREAL d5 = dotv(ab, cp);
  const iREAL d6 = dotv(ac, cp);
  if (d6 >= 0 && d5 <= d6)
  {
    w[0] = 0; w[1] = 0; w[2] = 1;
    return;
  }

  const iREAL vb = d5 * d2 - d1 * d6;
  if (vb <= 0 && d2 >= 0 && d6 <= 0 && d2 - d6 > 0)
  {
    const iREAL v = d2 / (d2 - d6);
    w[0] = 1 - v; w[1] = 0; w[2] = v;
    return;
  }

  const iREAL va = d3 * d6 - d5 * d4;
  if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0 &&
      (d4 - d3) + (d5 - d6) > 0)
  {
    const iREAL v = (d4 - d3) / ((d4 - d3) + (d5 - d6));
    w[0] = 0; w[1] = 1 - v; w[2] = v;
    return;
  }

  const iREAL denom = va + vb + vc;
  if (denom > 0)
  {
    const iREAL inv = 1 / denom;
    const iREAL v = vb * inv;
    const iREAL u = vc * inv;
    w[0] = 1 - v - u; w[1] = v; w[2] = u;
    if (std::isfinite(w[0]) && std::isfinite(w[1]) && std::isfinite(w[2]))
      return;
  }

  /* Degenerate triangle: fall back to its three edges. */
  const Point3 pts[3] = {a, b, c};
  iREAL best = std::numeric_limits<iREAL>::max();
  w[0] = 1; w[1] = 0; w[2] = 0;
  for (int i = 0; i < 3; ++i)
  {
    const int j = (i + 1) % 3;
    iREAL sw[2];
    closestOnSegment(p, pts[i], pts[j], sw);
    const Point3 q = addv(mulv(pts[i], sw[0]), mulv(pts[j], sw[1]));
    const iREAL d2q = len2v(subv(p, q));
    if (d2q < best)
    {
      best = d2q;
      w[0] = w[1] = w[2] = 0;
      w[i] = sw[0];
      w[j] = sw[1];
    }
  }
}

/* True when the origin lies in (or on) tetrahedron (p0, p1, p2, p3). */
bool tetraContainsOrigin(const Point3 p[4], iREAL w[4])
{
  const Point3 e1 = subv(p[0], p[3]);
  const Point3 e2 = subv(p[1], p[3]);
  const Point3 e3 = subv(p[2], p[3]);
  const Point3 rhs = negv(p[3]);

  const iREAL det = dotv(e1, crossv(e2, e3));
  const iREAL detScale = lenv(e1) * lenv(e2) * lenv(e3);
  if (!(std::fabs(det) > 1e-12 * detScale + 1e-300))
    return false;

  const iREAL w0 = dotv(rhs, crossv(e2, e3)) / det;
  const iREAL w1 = dotv(e1, crossv(rhs, e3)) / det;
  const iREAL w2 = dotv(rhs, crossv(e1, e2)) / det;
  const iREAL w3 = 1 - w0 - w1 - w2;

  const iREAL eps = 1e-10;
  if (w0 < -eps || w1 < -eps || w2 < -eps || w3 < -eps)
    return false;
  if (!(std::isfinite(w0) && std::isfinite(w1) && std::isfinite(w2) &&
        std::isfinite(w3)))
    return false;

  iREAL cw[4] = {std::max<iREAL>(w0, 0), std::max<iREAL>(w1, 0),
                 std::max<iREAL>(w2, 0), std::max<iREAL>(w3, 0)};
  const iREAL sum = cw[0] + cw[1] + cw[2] + cw[3];
  if (!(sum > 0))
    return false;
  for (int i = 0; i < 4; ++i)
    w[i] = cw[i] / sum;
  return true;
}

struct Simplex
{
  int n = 0;
  SupportPoint p[4];
  iREAL lambda[4] = {0, 0, 0, 0};
  Point3 closest = {{0, 0, 0}};
};

/* Closest point of the current simplex to the origin, reducing the simplex to
 * the smallest subset that carries it. */
void reduceSimplex(Simplex& s)
{
  const int n = std::min(s.n, 4);
  if (n <= 0)
  {
    s.n = 0;
    s.closest = {{0, 0, 0}};
    return;
  }

  iREAL bestDist2 = std::numeric_limits<iREAL>::max();
  iREAL bestW[4] = {0, 0, 0, 0};
  const Point3 origin = {{0, 0, 0}};

  const int total = 1 << n;
  for (int mask = 1; mask < total; ++mask)
  {
    int idx[4];
    int m = 0;
    for (int i = 0; i < n; ++i)
      if (mask & (1 << i))
        idx[m++] = i;

    iREAL local[4] = {0, 0, 0, 0};
    Point3 q = origin;
    iREAL d2 = 0;

    if (m == 1)
    {
      local[0] = 1;
      q = s.p[idx[0]].w;
      d2 = len2v(q);
    }
    else if (m == 2)
    {
      iREAL sw[2];
      closestOnSegment(origin, s.p[idx[0]].w, s.p[idx[1]].w, sw);
      local[0] = sw[0]; local[1] = sw[1];
      q = addv(mulv(s.p[idx[0]].w, sw[0]), mulv(s.p[idx[1]].w, sw[1]));
      d2 = len2v(q);
    }
    else if (m == 3)
    {
      iREAL tw[3];
      closestOnTriangle(origin, s.p[idx[0]].w, s.p[idx[1]].w, s.p[idx[2]].w, tw);
      local[0] = tw[0]; local[1] = tw[1]; local[2] = tw[2];
      q = addv(addv(mulv(s.p[idx[0]].w, tw[0]), mulv(s.p[idx[1]].w, tw[1])),
               mulv(s.p[idx[2]].w, tw[2]));
      d2 = len2v(q);
    }
    else /* m == 4 */
    {
      Point3 p4[4] = {s.p[idx[0]].w, s.p[idx[1]].w, s.p[idx[2]].w, s.p[idx[3]].w};
      iREAL tw[4];
      if (!tetraContainsOrigin(p4, tw))
        continue;
      for (int i = 0; i < 4; ++i)
        local[i] = tw[i];
      q = origin;
      d2 = 0;
    }

    if (d2 < bestDist2)
    {
      bestDist2 = d2;
      for (int i = 0; i < 4; ++i)
        bestW[i] = 0;
      for (int i = 0; i < m; ++i)
        bestW[idx[i]] = local[i];
      if (d2 == 0)
        break;
    }
  }

  /* Drop zero-weight vertices so a touching simplex stays minimal. */
  Simplex reduced;
  iREAL sum = 0;
  for (int i = 0; i < n; ++i)
    if (bestW[i] > 0)
      sum += bestW[i];

  if (!(sum > 0))
  {
    /* Keep the single largest weight. */
    int best = 0;
    for (int i = 1; i < n; ++i)
      if (bestW[i] > bestW[best])
        best = i;
    reduced.n = 1;
    reduced.p[0] = s.p[best];
    reduced.lambda[0] = 1;
    reduced.closest = reduced.p[0].w;
    s = reduced;
    return;
  }

  for (int i = 0; i < n; ++i)
  {
    if (bestW[i] > 0)
    {
      reduced.p[reduced.n] = s.p[i];
      reduced.lambda[reduced.n] = bestW[i] / sum;
      reduced.n++;
    }
  }

  reduced.closest = {{0, 0, 0}};
  for (int i = 0; i < reduced.n; ++i)
    reduced.closest = addv(reduced.closest, mulv(reduced.p[i].w, reduced.lambda[i]));
  s = reduced;
}

void fillWitness(const Simplex& s, ConvexContact& out)
{
  Point3 pa = {{0, 0, 0}};
  Point3 pb = {{0, 0, 0}};
  for (int i = 0; i < s.n; ++i)
  {
    pa = addv(pa, mulv(s.p[i].a, s.lambda[i]));
    pb = addv(pb, mulv(s.p[i].b, s.lambda[i]));
  }
  out.pointA = pa;
  out.pointB = pb;
}

Point3 fallbackNormal(const Simplex& s, const ConvexBody& a, const ConvexBody& b)
{
  Point3 n = {{0, 0, 0}};
  if (s.n >= 3)
  {
    n = crossv(subv(s.p[1].w, s.p[0].w), subv(s.p[2].w, s.p[0].w));
  }
  const Point3 axis = subv(meanVertex(a), meanVertex(b));
  if (lenv(n) > 1e-12 * std::max<iREAL>(1, lenv(axis)))
  {
    n = normalize(n);
    if (dotv(n, axis) < 0)
      n = negv(n);
    return n;
  }
  if (len2v(axis) > 0)
    return normalize(axis);
  return {{0, 0, 1}};
}

/* Returns true when the Minkowski difference contains the origin. */
bool gjkSolve(const ConvexBody& a, const ConvexBody& b, iREAL scale, iREAL tol,
              Simplex& s, ConvexContact& out)
{
  out = ConvexContact();
  s = Simplex();

  const iREAL hitTol = tol;
  const iREAL hitTol2 = hitTol * hitTol;

  Point3 dir = subv(meanVertex(b), meanVertex(a));
  if (!(len2v(dir) > 0))
    dir = {{1, 0, 0}};

  s.p[s.n++] = minkowskiSupport(a, b, dir);

  for (int iter = 0; iter < 64; ++iter)
  {
    reduceSimplex(s);
    const Point3 v = s.closest;
    const iREAL v2 = len2v(v);

    if (v2 <= hitTol2)
    {
      out.intersecting = true;
      out.touching = true;
      out.distance = 0;
      out.depth = 0;
      fillWitness(s, out);
      return true;
    }

    const SupportPoint sp = minkowskiSupport(a, b, negv(v));
    const iREAL gap = v2 - dotv(v, sp.w);
    if (gap <= 1e-12 * v2 + std::max<iREAL>(1e-24 * scale * scale, tol * lenv(v)))
    {
      out.intersecting = false;
      out.touching = false;
      fillWitness(s, out);
      out.distance = lenv(v);
      if (out.distance > 0)
        out.normal = mulv(v, 1 / out.distance);
      return false;
    }

    if (s.n >= 4)
    {
      /* Numerically stuck: report the current closest point. */
      out.intersecting = false;
      out.touching = false;
      fillWitness(s, out);
      out.distance = lenv(v);
      if (out.distance > 0)
        out.normal = mulv(v, 1 / out.distance);
      return false;
    }
    s.p[s.n++] = sp;
  }

  out.intersecting = false;
  out.touching = false;
  fillWitness(s, out);
  out.distance = lenv(s.closest);
  if (out.distance > 0)
    out.normal = mulv(s.closest, 1 / out.distance);
  else
    out.intersecting = true;
  return out.intersecting;
}

/* ------------------------------------------------------------------------- */
/* EPA                                                                       */
/* ------------------------------------------------------------------------- */

struct Face
{
  int a = 0;
  int b = 0;
  int c = 0;
  Point3 n = {{0, 0, 0}};
  iREAL dist = 0;
};

bool makeFace(const std::vector<SupportPoint>& v, int a, int b, int c,
              const Point3& interior, Face& f)
{
  Point3 n = crossv(subv(v[b].w, v[a].w), subv(v[c].w, v[a].w));
  const iREAL l = lenv(n);
  if (!(l > 1e-300))
    return false;
  n = mulv(n, 1 / l);
  if (dotv(n, subv(interior, v[a].w)) > 0)
  {
    std::swap(b, c);
    n = negv(n);
  }
  iREAL d = dotv(n, v[a].w);
  if (d < 0)
    d = 0;
  f.a = a; f.b = b; f.c = c;
  f.n = n;
  f.dist = d;
  return true;
}

long long edgeKey(int u, int v)
{
  return (static_cast<long long>(u) << 32) ^ static_cast<long long>(v);
}

/* GJK can reach the origin through a segment or triangle even when the origin
 * lies strictly inside the Minkowski difference. Add support points around
 * that simplex so EPA always starts from a non-degenerate tetrahedron. */
bool buildInitialTetra(const ConvexBody& a, const ConvexBody& b, iREAL scale,
                       Simplex& s)
{
  if (s.n == 4)
    return true;
  if (s.n == 1)
    return false; /* origin is a support point: touching */

  if (s.n == 3)
  {
    Point3 n = crossv(subv(s.p[1].w, s.p[0].w), subv(s.p[2].w, s.p[0].w));
    const iREAL l = lenv(n);
    if (!(l > 1e-14 * scale * scale))
      return false;
    n = mulv(n, 1 / l);
    SupportPoint sp = minkowskiSupport(a, b, n);
    if (std::fabs(dotv(subv(sp.w, s.p[0].w), n)) <= 1e-12 * scale)
    {
      sp = minkowskiSupport(a, b, negv(n));
      if (std::fabs(dotv(subv(sp.w, s.p[0].w), n)) <= 1e-12 * scale)
        return false;
    }
    s.p[3] = sp;
    s.n = 4;
    return true;
  }

  if (s.n == 2)
  {
    Point3 seg = subv(s.p[1].w, s.p[0].w);
    const iREAL segLen = lenv(seg);
    if (!(segLen > 1e-14 * scale))
      return false;
    const Point3 axis = std::fabs(seg[0]) <= 0.9 * segLen
                            ? Point3{{1, 0, 0}}
                            : Point3{{0, 1, 0}};
    const Point3 u = normalize(crossv(seg, axis));
    const SupportPoint sp1 = minkowskiSupport(a, b, u);
    const Point3 triN = crossv(seg, subv(sp1.w, s.p[0].w));
    const iREAL triLen = lenv(triN);
    if (!(triLen > 1e-14 * scale * segLen))
      return false;
    const Point3 n2 = mulv(triN, 1 / triLen);
    SupportPoint sp2 = minkowskiSupport(a, b, n2);
    iREAL h = dotv(subv(sp2.w, s.p[0].w), n2);
    if (std::fabs(h) <= 1e-12 * scale)
    {
      sp2 = minkowskiSupport(a, b, negv(n2));
      h = -h;
      if (std::fabs(h) <= 1e-12 * scale)
        return false;
    }
    s.p[2] = sp1;
    s.p[3] = sp2;
    s.n = 4;
    return true;
  }

  return false;
}

bool epaSolve(const ConvexBody& a, const ConvexBody& b, iREAL scale, iREAL tol,
              const Simplex& s, ConvexContact& out)
{
  if (s.n != 4)
    return false;

  std::vector<SupportPoint> verts;
  verts.reserve(32);
  for (int i = 0; i < 4; ++i)
    verts.push_back(s.p[i]);

  Point3 interior = {{0, 0, 0}};
  for (int i = 0; i < 4; ++i)
    interior = addv(interior, verts[i].w);
  interior = mulv(interior, 0.25);

  std::vector<Face> faces;
  const int combos[4][3] = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};
  for (int i = 0; i < 4; ++i)
  {
    Face f;
    if (!makeFace(verts, combos[i][0], combos[i][1], combos[i][2], interior, f))
      return false;
    faces.push_back(f);
  }

  const iREAL epaTol = tol;
  const iREAL visTol = std::max<iREAL>(1e-12 * scale, 0.5 * tol);

  for (int iter = 0; iter < 96; ++iter)
  {
    if (faces.empty())
      return false;

    int best = 0;
    for (int i = 1; i < static_cast<int>(faces.size()); ++i)
      if (faces[i].dist < faces[best].dist)
        best = i;

    Face& bf = faces[best];
    const SupportPoint sp = minkowskiSupport(a, b, bf.n);
    const iREAL supportDist = dotv(sp.w, bf.n);
    const iREAL ext = supportDist - bf.dist;

    auto finish = [&](const Face& f, iREAL depth) -> bool {
      if (depth < 0)
        depth = 0;
      const Point3 q = mulv(f.n, depth);

      /* The face may be one triangle of a coplanar patch; search the patch for
       * the triangle containing q so the witness vector stays along the
       * normal instead of clamping q onto this triangle's edge. */
      const Face* pick = &f;
      iREAL tw[3];
      auto residual = [&](const Face& g, iREAL w[3]) -> iREAL {
        closestOnTriangle(q, verts[g.a].w, verts[g.b].w, verts[g.c].w, w);
        const Point3 c =
            addv(addv(mulv(verts[g.a].w, w[0]), mulv(verts[g.b].w, w[1])),
                 mulv(verts[g.c].w, w[2]));
        return lenv(subv(c, q));
      };
      const iREAL planeTol = 2 * tol + 1e-9 * scale;
      iREAL bestRes = residual(f, tw);
      for (const Face& g : faces)
      {
        if (dotv(g.n, f.n) < 1 - 1e-9)
          continue;
        if (std::fabs(g.dist - f.dist) > planeTol)
          continue;
        iREAL gw[3];
        const iREAL res = residual(g, gw);
        if (res < bestRes)
        {
          bestRes = res;
          pick = &g;
          tw[0] = gw[0];
          tw[1] = gw[1];
          tw[2] = gw[2];
        }
      }

      Point3 pa = {{0, 0, 0}};
      Point3 pb = {{0, 0, 0}};
      const int ids[3] = {pick->a, pick->b, pick->c};
      for (int i = 0; i < 3; ++i)
      {
        pa = addv(pa, mulv(verts[ids[i]].a, tw[i]));
        pb = addv(pb, mulv(verts[ids[i]].b, tw[i]));
      }
      out = ConvexContact();
      out.intersecting = true;
      out.touching = depth <= tol;
      out.distance = 0;
      out.depth = depth;
      out.pointA = pa;
      out.pointB = pb;
      out.normal = negv(f.n); /* from B toward A */
      return true;
    };

    if (ext <= epaTol)
    {
      const iREAL depth = std::max<iREAL>(supportDist, bf.dist);
      return finish(bf, depth);
    }

    if (iter == 95)
      return finish(bf, bf.dist);

    std::vector<char> visible(faces.size(), 0);
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
      if (dotv(faces[i].n, sp.w) - faces[i].dist > visTol)
        visible[i] = 1;

    if (!visible[best])
      return finish(bf, bf.dist);

    if (verts.size() >= 160)
      return finish(bf, bf.dist);

    std::unordered_map<long long, int> dirCount;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
    {
      if (!visible[i])
        continue;
      const Face& f = faces[i];
      dirCount[edgeKey(f.a, f.b)]++;
      dirCount[edgeKey(f.b, f.c)]++;
      dirCount[edgeKey(f.c, f.a)]++;
    }

    std::vector<std::pair<int, int>> horizon;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
    {
      if (!visible[i])
        continue;
      const Face& f = faces[i];
      const std::pair<int, int> edges[3] = {
          {f.a, f.b}, {f.b, f.c}, {f.c, f.a}};
      for (const auto& e : edges)
      {
        if (dirCount.find(edgeKey(e.second, e.first)) == dirCount.end())
          horizon.push_back(e);
      }
    }

    if (horizon.empty())
      return finish(bf, bf.dist);

    const int newIdx = static_cast<int>(verts.size());
    verts.push_back(sp);

    std::vector<Face> next;
    next.reserve(faces.size() + horizon.size());
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
      if (!visible[i])
        next.push_back(faces[i]);

    for (const auto& e : horizon)
    {
      Face f;
      if (makeFace(verts, e.first, e.second, newIdx, interior, f))
        next.push_back(f);
    }

    faces.swap(next);
  }

  return false;
}

}  // namespace

ConvexBody makeConvexBody(const std::vector<iREAL>& xyz)
{
  ConvexBody body;
  body.vertices.reserve(xyz.size() / 3);
  for (std::size_t i = 0; i + 2 < xyz.size(); i += 3)
    body.vertices.push_back({{xyz[i], xyz[i + 1], xyz[i + 2]}});
  return body;
}

ConvexBody makeConvexBody(const iREAL* x, const iREAL* y, const iREAL* z, int count)
{
  ConvexBody body;
  if (count <= 0 || !x || !y || !z)
    return body;
  body.vertices.reserve(count);
  for (int i = 0; i < count; ++i)
    body.vertices.push_back({{x[i], y[i], z[i]}});
  return body;
}

ConvexBody makeConvexBodyFromTriangles(const iREAL* x, const iREAL* y,
                                       const iREAL* z, int numTriangles)
{
  if (numTriangles <= 0)
    return ConvexBody();
  return makeConvexBody(x, y, z, numTriangles * 3);
}

Point3 supportPoint(const ConvexBody& body, const Point3& direction)
{
  if (body.vertices.empty())
    return {{0, 0, 0}};

  std::size_t best = 0;
  iREAL bestDot = dotv(body.vertices[0], direction);
  for (std::size_t i = 1; i < body.vertices.size(); ++i)
  {
    const iREAL d = dotv(body.vertices[i], direction);
    if (d > bestDot)
    {
      bestDot = d;
      best = i;
    }
  }
  return body.vertices[best];
}

ConvexContact gjkDistance(const ConvexBody& a, const ConvexBody& b)
{
  if (a.vertices.empty() || b.vertices.empty())
    return ConvexContact();

  const iREAL scale = pairScale(a, b);
  const iREAL tol = solveTolerance(a, b, scale);
  Simplex s;
  ConvexContact out;
  const bool hit = gjkSolve(a, b, scale, tol, s, out);
  if (hit)
  {
    /* GJK cannot distinguish touching from penetration; that is reported by
     * convexContact once EPA has measured the depth. */
    out.touching = false;
    out.depth = 0;
    out.normal = fallbackNormal(s, a, b);
  }
  return out;
}

ConvexContact convexContact(const ConvexBody& a, const ConvexBody& b)
{
  if (a.vertices.empty() || b.vertices.empty())
    return ConvexContact();

  const iREAL scale = pairScale(a, b);
  const iREAL tol = solveTolerance(a, b, scale);
  Simplex s;
  ConvexContact out;
  const bool hit = gjkSolve(a, b, scale, tol, s, out);
  if (!hit)
    return out;

  fillWitness(s, out);

  if (s.n >= 2 && buildInitialTetra(a, b, scale, s))
  {
    ConvexContact epa;
    if (epaSolve(a, b, scale, tol, s, epa))
      return epa;
  }

  /* Touching or degenerate (coplanar/collinear) configuration: zero depth,
   * but always a unit normal for the force path. */
  out = ConvexContact();
  fillWitness(s, out);
  out.intersecting = true;
  out.touching = true;
  out.distance = 0;
  out.depth = 0;
  out.normal = fallbackNormal(s, a, b);
  return out;
}

}  // namespace detection
}  // namespace contact
}  // namespace delta
