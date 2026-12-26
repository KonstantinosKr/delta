/*
 * Shared post-narrowphase contact manifold builder.
 *
 * See manifold.h for the contract. All implementation state is local to the
 * call so the builder can run inside the engine's parallel candidate loop.
 */

#include "dim3/contact/detection/manifold.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <utility>

namespace {

using delta::contact::contactpoint;
using delta::contact::ContactFeatureFace;
using delta::contact::ContactFeatureEdge;
using delta::contact::ContactFeatureNone;
using delta::contact::ContactFeatureSphere;
using delta::contact::ContactFeatureVertex;
using delta::contact::ContactFeatureSupport;
using delta::contact::detection::ContactBodyView;
using delta::contact::detection::ConvexBody;
using delta::contact::detection::ManifoldSource;
using delta::contact::detection::Point3;

inline Point3 makeP(iREAL x, iREAL y, iREAL z)
{
  Point3 p = {{x, y, z}};
  return p;
}

inline Point3 addv(const Point3& a, const Point3& b)
{
  return makeP(a[0] + b[0], a[1] + b[1], a[2] + b[2]);
}

inline Point3 subv(const Point3& a, const Point3& b)
{
  return makeP(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

inline Point3 mulv(const Point3& a, iREAL s)
{
  return makeP(a[0] * s, a[1] * s, a[2] * s);
}

inline iREAL dotv(const Point3& a, const Point3& b)
{
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline Point3 crossv(const Point3& a, const Point3& b)
{
  return makeP(a[1] * b[2] - a[2] * b[1],
               a[2] * b[0] - a[0] * b[2],
               a[0] * b[1] - a[1] * b[0]);
}

inline iREAL len2v(const Point3& a)
{
  return dotv(a, a);
}

inline iREAL lenv(const Point3& a)
{
  return std::sqrt(len2v(a));
}

inline Point3 unitv(const Point3& a)
{
  const iREAL l = lenv(a);
  if (l > 0.0)
    return mulv(a, 1.0 / l);
  return makeP(0, 0, 0);
}

inline Point3 pointAt(const iREAL* p)
{
  return makeP(p[0], p[1], p[2]);
}

bool triGeometry(const ContactBodyView& body, int t, Point3 v[3], Point3& normal,
                 iREAL& area2)
{
  if (t < 0 || t >= body.numTriangles || body.x == nullptr ||
      body.y == nullptr || body.z == nullptr)
    return false;
  const int base = 3 * t;
  for (int k = 0; k < 3; ++k)
    v[k] = makeP(body.x[base + k], body.y[base + k], body.z[base + k]);
  const Point3 n = crossv(subv(v[1], v[0]), subv(v[2], v[0]));
  area2 = lenv(n);
  if (!(area2 > 0.0) || !(area2 == area2))
    return false;
  normal = mulv(n, 1.0 / area2);
  return true;
}

iREAL bodyScale(const ContactBodyView& body)
{
  iREAL lo[3] = {std::numeric_limits<iREAL>::max(),
                 std::numeric_limits<iREAL>::max(),
                 std::numeric_limits<iREAL>::max()};
  iREAL hi[3] = {std::numeric_limits<iREAL>::lowest(),
                 std::numeric_limits<iREAL>::lowest(),
                 std::numeric_limits<iREAL>::lowest()};
  bool any = false;
  if (body.numTriangles > 0 && body.x && body.y && body.z)
  {
    const int count = 3 * body.numTriangles;
    for (int i = 0; i < count; ++i)
    {
      const iREAL p[3] = {body.x[i], body.y[i], body.z[i]};
      for (int d = 0; d < 3; ++d)
      {
        lo[d] = std::min(lo[d], p[d]);
        hi[d] = std::max(hi[d], p[d]);
      }
      any = true;
    }
  }
  else if (body.convex != nullptr)
  {
    for (std::size_t i = 0; i < body.convex->vertices.size(); ++i)
    {
      const Point3& p = body.convex->vertices[i];
      for (int d = 0; d < 3; ++d)
      {
        lo[d] = std::min(lo[d], p[d]);
        hi[d] = std::max(hi[d], p[d]);
      }
      any = true;
    }
  }
  if (!any)
    return 1.0;
  iREAL span = 0.0;
  for (int d = 0; d < 3; ++d)
    span = std::max(span, hi[d] - lo[d]);
  return span > 1e-12 ? span : 1e-12;
}

Point3 bodyCentroid(const ContactBodyView& body)
{
  if (body.centreOfMass != nullptr)
    return pointAt(body.centreOfMass);
  Point3 sum = makeP(0, 0, 0);
  iREAL count = 0.0;
  if (body.numTriangles > 0 && body.x && body.y && body.z)
  {
    const int n = 3 * body.numTriangles;
    for (int i = 0; i < n; ++i)
    {
      sum = addv(sum, makeP(body.x[i], body.y[i], body.z[i]));
      count += 1.0;
    }
  }
  else if (body.convex != nullptr)
  {
    for (std::size_t i = 0; i < body.convex->vertices.size(); ++i)
    {
      sum = addv(sum, body.convex->vertices[i]);
      count += 1.0;
    }
  }
  if (count > 0.0)
    return mulv(sum, 1.0 / count);
  return makeP(0, 0, 0);
}

void planeBasis(const Point3& n, Point3& u, Point3& v)
{
  const Point3 ref = std::fabs(n[0]) <= 0.9 ? makeP(1, 0, 0) : makeP(0, 1, 0);
  u = unitv(crossv(n, ref));
  v = crossv(n, u);
}

struct P2
{
  iREAL x;
  iREAL y;
};

iREAL cross2(const P2& a, const P2& b, const P2& c)
{
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool near2(const P2& a, const P2& b, iREAL tol)
{
  return std::fabs(a.x - b.x) <= tol && std::fabs(a.y - b.y) <= tol;
}

std::vector<P2> dedupe2D(std::vector<P2> pts, iREAL tol)
{
  std::vector<P2> out;
  out.reserve(pts.size());
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    bool dup = false;
    for (std::size_t j = 0; j < out.size(); ++j)
      if (near2(pts[i], out[j], tol)) { dup = true; break; }
    if (!dup) out.push_back(pts[i]);
  }
  return out;
}

iREAL polygonArea2D(const std::vector<P2>& poly)
{
  if (poly.size() < 3) return 0.0;
  iREAL a = 0.0;
  for (std::size_t i = 0; i < poly.size(); ++i)
  {
    const P2& p = poly[i];
    const P2& q = poly[(i + 1) % poly.size()];
    a += p.x * q.y - q.x * p.y;
  }
  return 0.5 * a;
}

/* Andrew monotone-chain hull; returns CCW order. */
std::vector<P2> convexHull2D(std::vector<P2> pts, iREAL tol)
{
  pts = dedupe2D(pts, tol);
  if (pts.size() <= 2) return pts;
  std::sort(pts.begin(), pts.end(), [](const P2& a, const P2& b) {
    if (a.x != b.x) return a.x < b.x;
    return a.y < b.y;
  });
  pts = dedupe2D(pts, tol);
  if (pts.size() <= 2) return pts;
  std::vector<P2> hull;
  hull.reserve(2 * pts.size());
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    while (hull.size() >= 2 &&
           cross2(hull[hull.size() - 2], hull[hull.size() - 1], pts[i]) <= 0.0)
      hull.pop_back();
    hull.push_back(pts[i]);
  }
  const std::size_t lower = hull.size();
  for (std::size_t i = pts.size(); i-- > 0;)
  {
    while (hull.size() > lower &&
           cross2(hull[hull.size() - 2], hull[hull.size() - 1], pts[i]) <= 0.0)
      hull.pop_back();
    hull.push_back(pts[i]);
  }
  if (!hull.empty()) hull.pop_back();
  if (hull.size() >= 3 && polygonArea2D(hull) < 0.0)
    std::reverse(hull.begin(), hull.end());
  return hull;
}

/* Sutherland-Hodgman: clip convex subject against convex CCW clip polygon. */
std::vector<P2> clipPolygon2D(const std::vector<P2>& subject,
                              const std::vector<P2>& clip, iREAL eps)
{
  std::vector<P2> out = subject;
  if (clip.size() < 3) return std::vector<P2>();
  for (std::size_t e = 0; e < clip.size() && !out.empty(); ++e)
  {
    const P2 a = clip[e];
    const P2 b = clip[(e + 1) % clip.size()];
    const iREAL ex = b.x - a.x;
    const iREAL ey = b.y - a.y;
    auto side = [&](const P2& p) {
      return ex * (p.y - a.y) - ey * (p.x - a.x);
    };
    std::vector<P2> in = out;
    out.clear();
    P2 s = in[in.size() - 1];
    iREAL ds = side(s);
    bool inS = ds >= -eps;
    for (std::size_t i = 0; i < in.size(); ++i)
    {
      const P2 p = in[i];
      const iREAL dp = side(p);
      const bool inP = dp >= -eps;
      if (inP)
      {
        if (!inS)
        {
          const iREAL denom = ds - dp;
          if (std::fabs(denom) > 1e-30)
          {
            const iREAL t = ds / denom;
            out.push_back(P2{s.x + (p.x - s.x) * t, s.y + (p.y - s.y) * t});
          }
        }
        out.push_back(p);
      }
      else if (inS)
      {
        const iREAL denom = ds - dp;
        if (std::fabs(denom) > 1e-30)
        {
          const iREAL t = ds / denom;
          out.push_back(P2{s.x + (p.x - s.x) * t, s.y + (p.y - s.y) * t});
        }
      }
      s = p;
      ds = dp;
      inS = inP;
    }
  }
  return out;
}

std::vector<P2> reduceManifold2D(std::vector<P2> poly, iREAL tol)
{
  poly = dedupe2D(poly, tol);
  if (poly.size() <= 4) return poly;
  P2 c = P2{0.0, 0.0};
  for (std::size_t i = 0; i < poly.size(); ++i)
  {
    c.x += poly[i].x;
    c.y += poly[i].y;
  }
  c.x /= (iREAL)poly.size();
  c.y /= (iREAL)poly.size();
  auto dist2 = [](const P2& a, const P2& b) {
    const iREAL dx = a.x - b.x, dy = a.y - b.y;
    return dx * dx + dy * dy;
  };
  std::size_t i0 = 0;
  for (std::size_t i = 1; i < poly.size(); ++i)
    if (dist2(poly[i], c) > dist2(poly[i0], c)) i0 = i;
  std::size_t i1 = 0;
  for (std::size_t i = 1; i < poly.size(); ++i)
    if (i != i0 && dist2(poly[i], poly[i0]) > dist2(poly[i1], poly[i0])) i1 = i;
  const iREAL dx = poly[i1].x - poly[i0].x;
  const iREAL dy = poly[i1].y - poly[i0].y;
  iREAL bestPos = -1.0, bestNeg = 1.0;
  std::size_t iPos = poly.size(), iNeg = poly.size();
  for (std::size_t i = 0; i < poly.size(); ++i)
  {
    if (i == i0 || i == i1) continue;
    const iREAL side = dx * (poly[i].y - poly[i0].y) -
                       dy * (poly[i].x - poly[i0].x);
    if (side > bestPos)
    {
      bestPos = side;
      iPos = i;
    }
    if (side < bestNeg)
    {
      bestNeg = side;
      iNeg = i;
    }
  }
  std::vector<P2> out;
  out.push_back(poly[i0]);
  if (i1 != i0) out.push_back(poly[i1]);
  if (iPos < poly.size())
  {
    out.push_back(poly[iPos]);
    if (iNeg < poly.size() && iNeg != iPos)
      out.push_back(poly[iNeg]);
  }
  else if (iNeg < poly.size())
  {
    out.push_back(poly[iNeg]);
  }
  if (out.size() < 4)
  {
    for (std::size_t i = 0; i < poly.size() && out.size() < 4; ++i)
    {
      bool present = false;
      for (std::size_t j = 0; j < out.size(); ++j)
        if (near2(out[j], poly[i], tol)) { present = true; break; }
      if (!present) out.push_back(poly[i]);
    }
  }
  return out;
}

std::vector<Point3> hullPointsOnPlane(const std::vector<Point3>& pts,
                                      const Point3& normal, const Point3& origin,
                                      iREAL scale, iREAL& areaOut)
{
  Point3 u, v;
  planeBasis(normal, u, v);
  std::vector<P2> flat;
  flat.reserve(pts.size());
  for (std::size_t i = 0; i < pts.size(); ++i)
  {
    const Point3 d = subv(pts[i], origin);
    flat.push_back(P2{dotv(d, u), dotv(d, v)});
  }
  const iREAL tol = 1e-9 * std::max<iREAL>(1.0, scale);
  std::vector<P2> hull = convexHull2D(flat, tol);
  areaOut = std::fabs(polygonArea2D(hull));
  std::vector<Point3> out;
  out.reserve(hull.size());
  for (std::size_t i = 0; i < hull.size(); ++i)
  {
    out.push_back(addv(origin, addv(mulv(u, hull[i].x), mulv(v, hull[i].y))));
  }
  return out;
}

std::vector<Point3> facePolygonFromTriangles(const ContactBodyView& body,
                                             const std::vector<int>& tris,
                                             const Point3& normal,
                                             const Point3& planePoint,
                                             iREAL scale, iREAL& areaOut)
{
  std::vector<Point3> verts;
  verts.reserve(tris.size() * 3);
  for (std::size_t t = 0; t < tris.size(); ++t)
  {
    Point3 tv[3], tn;
    iREAL area2 = 0.0;
    if (!triGeometry(body, tris[t], tv, tn, area2)) continue;
    verts.push_back(tv[0]);
    verts.push_back(tv[1]);
    verts.push_back(tv[2]);
  }
  if (verts.size() < 3)
  {
    areaOut = 0.0;
    return std::vector<Point3>();
  }
  return hullPointsOnPlane(verts, normal, planePoint, scale, areaOut);
}

struct SupportFeature
{
  bool hasPolygon = false;
  std::vector<Point3> polygon;
  Point3 normal = {{0, 0, 0}};
  Point3 point = {{0, 0, 0}};
  iREAL area = 0.0;
  int featureType = ContactFeatureVertex;
  int featureIndex = -1;
};

SupportFeature extractSupportFeature(const ContactBodyView& body,
                                     const Point3& dirIn, iREAL scale)
{
  SupportFeature out;
  const Point3 dir = unitv(dirIn);
  if (len2v(dir) == 0.0)
    return out;
  const iREAL planeTol = 1e-4 * scale;

  /* Mesh-backed convex bodies: find the support triangles whose outward
   * normal matches the support direction and whose plane is farthest along
   * it. This keeps a slightly tilted EPA normal from collapsing a planar face
   * to a single vertex. */
  if (body.numTriangles > 0 && body.x && body.y && body.z)
  {
    /* classifyConvexMesh accepts both outward- and inward-wound closed meshes
     * (it uses the signed volume), so triangle winding alone cannot tell which
     * side of a face is the support side. Orient every triangle normal away
     * from the body interior first. The signed volume gives the winding sign;
     * the interior centroid is the fallback for degenerate/direct inputs. */
    iREAL vol6 = 0.0;
    for (int t = 0; t < body.numTriangles; ++t)
    {
      Point3 tv[3], tn;
      iREAL area2 = 0.0;
      if (!triGeometry(body, t, tv, tn, area2)) continue;
      vol6 += dotv(tv[0], crossv(tv[1], tv[2]));
    }
    const Point3 interior = bodyCentroid(body);
    iREAL windingSign = 0.0;
    if (std::fabs(vol6) > 1e-18 * scale * scale * scale)
      windingSign = (vol6 > 0.0) ? 1.0 : -1.0;
    auto outwardNormal = [&](const Point3 tv[3], Point3 tn) {
      if (windingSign != 0.0)
        return mulv(tn, windingSign);
      if (dotv(tn, subv(interior, tv[0])) > 0.0)
        return mulv(tn, -1.0);
      return tn;
    };

    iREAL bestCoord = std::numeric_limits<iREAL>::lowest();
    int bestTri = -1;
    Point3 bestNormal = {{0, 0, 0}};
    Point3 bestPoint = {{0, 0, 0}};
    for (int t = 0; t < body.numTriangles; ++t)
    {
      Point3 tv[3], tn;
      iREAL area2 = 0.0;
      if (!triGeometry(body, t, tv, tn, area2)) continue;
      tn = outwardNormal(tv, tn);
      if (dotv(tn, dir) < 0.995) continue;
      const iREAL coord = (dotv(tv[0], dir) + dotv(tv[1], dir) +
                           dotv(tv[2], dir)) / 3.0;
      if (coord > bestCoord)
      {
        bestCoord = coord;
        bestTri = t;
        bestNormal = tn;
        bestPoint = tv[0];
      }
    }
    if (bestTri >= 0)
    {
      std::vector<int> tris;
      std::vector<Point3> verts;
      for (int t = 0; t < body.numTriangles; ++t)
      {
        Point3 tv[3], tn;
        iREAL area2 = 0.0;
        if (!triGeometry(body, t, tv, tn, area2)) continue;
        tn = outwardNormal(tv, tn);
        /* Group by the selected face plane, not by the projected triangle
         * centroid: a support direction perturbed by roundoff otherwise drops
         * one of the two coplanar triangles of a flat face and flips the
         * feature identity of the same physical face. */
        if (dotv(tn, bestNormal) < 0.999) continue;
        const iREAL planeOffset =
          std::fabs(dotv(bestNormal, tv[0]) - dotv(bestNormal, bestPoint));
        if (planeOffset > planeTol) continue;
        tris.push_back(t);
        verts.push_back(tv[0]);
        verts.push_back(tv[1]);
        verts.push_back(tv[2]);
      }
      if (verts.size() >= 3)
      {
        out.polygon = hullPointsOnPlane(verts, bestNormal, bestPoint, scale,
                                        out.area);
        if (out.polygon.size() >= 3 && out.area > 1e-18 * scale * scale)
        {
          out.hasPolygon = true;
          out.normal = bestNormal;
          out.point = bestPoint;
          out.featureType = ContactFeatureFace;
          /* Identify the whole coplanar face by its smallest triangle index,
           * matching the mesh manifold cluster key. Picking bestTri alone
           * flips between the two triangles of a flat face when the contact
           * normal wobbles by roundoff, which breaks feature identity. */
          int faceTri = bestTri;
          for (std::size_t ti = 0; ti < tris.size(); ++ti)
            if (tris[ti] < faceTri) faceTri = tris[ti];
          out.featureIndex = faceTri;
          return out;
        }
      }
    }
  }

  /* Convex vertex set (or fallback when no mesh-backed face matched): collect
   * vertices on the support plane. */
  std::vector<Point3> verts;
  if (body.convex != nullptr && !body.convex->vertices.empty())
  {
    verts = body.convex->vertices;
  }
  else if (body.numTriangles > 0 && body.x && body.y && body.z)
  {
    const int n = 3 * body.numTriangles;
    verts.reserve(n);
    for (int i = 0; i < n; ++i)
      verts.push_back(makeP(body.x[i], body.y[i], body.z[i]));
  }
  if (!verts.empty())
  {
    iREAL maxDot = std::numeric_limits<iREAL>::lowest();
    for (std::size_t i = 0; i < verts.size(); ++i)
      maxDot = std::max(maxDot, dotv(verts[i], dir));
    const iREAL tol = 1e-3 * scale;
    std::vector<Point3> support;
    std::vector<int> supportIds;
    for (std::size_t i = 0; i < verts.size(); ++i)
    {
      if (maxDot - dotv(verts[i], dir) <= tol)
      {
        support.push_back(verts[i]);
        supportIds.push_back((int)i);
      }
    }
    /* Dedupe weld-duplicated soup vertices. */
    std::vector<Point3> unique;
    for (std::size_t i = 0; i < support.size(); ++i)
    {
      bool dup = false;
      for (std::size_t j = 0; j < unique.size(); ++j)
        if (len2v(subv(support[i], unique[j])) <= tol * tol) { dup = true; break; }
      if (!dup) unique.push_back(support[i]);
    }
    if (unique.size() >= 3)
    {
      out.polygon = hullPointsOnPlane(unique, dir, unique[0], scale, out.area);
      if (out.polygon.size() >= 3 && out.area > 1e-18 * scale * scale)
      {
        out.normal = unitv(crossv(subv(out.polygon[1], out.polygon[0]),
                                  subv(out.polygon[2], out.polygon[0])));
        if (dotv(out.normal, dir) < 0.0)
          out.normal = mulv(out.normal, -1.0);
        out.hasPolygon = true;
        out.point = out.polygon[0];
        out.featureType = ContactFeatureFace;
        out.featureIndex = supportIds.empty() ? 0 : supportIds[0];
        return out;
      }
    }
    if (unique.size() == 2)
    {
      out.featureType = ContactFeatureEdge;
      out.featureIndex = supportIds.empty() ? 0 : supportIds[0];
      out.point = unique[0];
      out.normal = dir;
    }
    else if (unique.size() == 1)
    {
      out.featureType = ContactFeatureVertex;
      out.featureIndex = supportIds.empty() ? 0 : supportIds[0];
      out.point = unique[0];
      out.normal = dir;
    }
  }
  return out;
}

struct ManifoldPointData
{
  iREAL P[3];
  iREAL Q[3];
  iREAL x[3];
  iREAL normal[3];
  iREAL depth;
};

bool chooseReferenceFace(iREAL areaA, iREAL areaB, int idA, int idB)
{
  const iREAL maxA = std::max(areaA, areaB);
  const iREAL tie = 1e-6 * std::max(maxA, 1e-30);
  if (std::fabs(areaA - areaB) > tie)
    return areaA > areaB;
  if (idA != idB)
    return idA < idB;
  return true;  /* deterministic side tie-break */
}

/* Clip the incident face polygon to the reference face polygon in the plane
 * perpendicular to the reference normal. Returns <=4 points. `givenDepth`:
 * use it when >0, otherwise derive the depth from the face-plane signed gap. */
bool buildFaceManifold(const std::vector<Point3>& polyA,
                       const Point3& normalA,
                       const std::vector<Point3>& polyB,
                       const Point3& normalB,
                       iREAL areaA, iREAL areaB,
                       int idA, int idB,
                       const Point3& inputNormal,
                       iREAL givenDepth,
                       iREAL scale,
                       std::vector<ManifoldPointData>& out,
                       Point3& outNormal)
{
  out.clear();
  if (polyA.size() < 3 || polyB.size() < 3) return false;
  const bool refIsA = chooseReferenceFace(areaA, areaB, idA, idB);
  const std::vector<Point3>& refPoly = refIsA ? polyA : polyB;
  const std::vector<Point3>& incPoly = refIsA ? polyB : polyA;
  const Point3 rawRefNormal = refIsA ? normalA : normalB;
  Point3 nRef = unitv(rawRefNormal);
  if (len2v(nRef) == 0.0) return false;
  const Point3 inN = unitv(inputNormal);
  if (len2v(inN) > 0.0)
  {
    if (refIsA)
    {
      /* Outward normal of A faces B, i.e. opposite the B->A contact normal. */
      if (dotv(nRef, inN) > 0.0) nRef = mulv(nRef, -1.0);
    }
    else
    {
      /* Outward normal of B faces A, i.e. along the B->A contact normal. */
      if (dotv(nRef, inN) < 0.0) nRef = mulv(nRef, -1.0);
    }
  }
  const Point3 nContact = refIsA ? mulv(nRef, -1.0) : nRef;

  Point3 refCenter = makeP(0, 0, 0);
  for (std::size_t i = 0; i < refPoly.size(); ++i)
    refCenter = addv(refCenter, refPoly[i]);
  refCenter = mulv(refCenter, 1.0 / (iREAL)refPoly.size());
  Point3 incCenter = makeP(0, 0, 0);
  for (std::size_t i = 0; i < incPoly.size(); ++i)
    incCenter = addv(incCenter, incPoly[i]);
  incCenter = mulv(incCenter, 1.0 / (iREAL)incPoly.size());

  Point3 u, v;
  planeBasis(nRef, u, v);
  const iREAL tol2 = 1e-9 * std::max<iREAL>(1.0, scale);
  auto project = [&](const std::vector<Point3>& poly) {
    std::vector<P2> flat;
    flat.reserve(poly.size());
    for (std::size_t i = 0; i < poly.size(); ++i)
    {
      const Point3 d = subv(poly[i], refCenter);
      flat.push_back(P2{dotv(d, u), dotv(d, v)});
    }
    return convexHull2D(flat, tol2);
  };
  std::vector<P2> ref2 = project(refPoly);
  if (ref2.size() < 3) return false;
  std::vector<P2> inc2 = project(incPoly);
  if (inc2.size() < 3) return false;

  const iREAL clipEps = 1e-12 * std::max<iREAL>(1.0, scale);
  std::vector<P2> clipped = clipPolygon2D(inc2, ref2, clipEps);
  if (clipped.empty()) return false;
  clipped = reduceManifold2D(clipped, tol2);
  if (clipped.empty()) return false;

  const iREAL h = dotv(subv(incCenter, refCenter), nRef);
  iREAL depth = 0.0;
  if (givenDepth > 0.0) depth = givenDepth;
  else if (h < 0.0) depth = -h;
  if (!(depth >= 0.0) || !(depth == depth)) depth = 0.0;

  out.reserve(clipped.size());
  for (std::size_t i = 0; i < clipped.size(); ++i)
  {
    const Point3 refPt = addv(refCenter,
                              addv(mulv(u, clipped[i].x), mulv(v, clipped[i].y)));
    const Point3 incPt = addv(refPt, mulv(nRef, h));
    const Point3 pA = refIsA ? refPt : incPt;
    const Point3 pB = refIsA ? incPt : refPt;
    const Point3 mid = mulv(addv(pA, pB), 0.5);
    ManifoldPointData d;
    d.P[0] = pA[0]; d.P[1] = pA[1]; d.P[2] = pA[2];
    d.Q[0] = pB[0]; d.Q[1] = pB[1]; d.Q[2] = pB[2];
    d.x[0] = mid[0]; d.x[1] = mid[1]; d.x[2] = mid[2];
    d.normal[0] = nContact[0];
    d.normal[1] = nContact[1];
    d.normal[2] = nContact[2];
    d.depth = depth;
    out.push_back(d);
  }
  outNormal = nContact;
  return !out.empty();
}

iREAL pointSegmentDist2(const Point3& p, const Point3& a, const Point3& b)
{
  const Point3 ab = subv(b, a);
  const iREAL d = len2v(ab);
  if (!(d > 0.0)) return len2v(subv(p, a));
  iREAL t = dotv(subv(p, a), ab) / d;
  if (t < 0.0) t = 0.0;
  else if (t > 1.0) t = 1.0;
  const Point3 q = addv(a, mulv(ab, t));
  return len2v(subv(p, q));
}

void classifyMeshFeature(const ContactBodyView& body, int tri,
                         const iREAL worldPoint[3], int& featureType,
                         int& featureIndex)
{
  Point3 tv[3], tn;
  iREAL area2 = 0.0;
  if (!triGeometry(body, tri, tv, tn, area2))
  {
    featureType = ContactFeatureNone;
    featureIndex = -1;
    return;
  }
  const Point3 p = pointAt(worldPoint);
  const iREAL l0 = lenv(subv(tv[1], tv[0]));
  const iREAL l1 = lenv(subv(tv[2], tv[1]));
  const iREAL l2 = lenv(subv(tv[0], tv[2]));
  const iREAL tol = 1e-5 * std::max(l0, std::max(l1, l2)) + 1e-12;
  for (int k = 0; k < 3; ++k)
  {
    if (len2v(subv(p, tv[k])) <= tol * tol)
    {
      featureType = ContactFeatureVertex;
      featureIndex = k;
      return;
    }
  }
  for (int k = 0; k < 3; ++k)
  {
    const int j = (k + 1) % 3;
    if (pointSegmentDist2(p, tv[k], tv[j]) <= tol * tol)
    {
      featureType = ContactFeatureEdge;
      featureIndex = k;
      return;
    }
  }
  featureType = ContactFeatureFace;
  featureIndex = tri;
}

void fillSingleFeature(contactpoint& cp, const ContactBodyView& bodyA,
                       const ContactBodyView& bodyB)
{
  if (cp.featureTypeA == ContactFeatureNone)
  {
    if (bodyA.numTriangles > 0 && cp.triangleA >= 0)
      classifyMeshFeature(bodyA, cp.triangleA, cp.P, cp.featureTypeA,
                          cp.featureIndexA);
    else if (bodyA.numTriangles == 0)
    {
      cp.featureTypeA = ContactFeatureSphere;
      cp.featureIndexA = 0;
    }
  }
  if (cp.featureTypeB == ContactFeatureNone)
  {
    if (bodyB.numTriangles > 0 && cp.triangleB >= 0)
      classifyMeshFeature(bodyB, cp.triangleB, cp.Q, cp.featureTypeB,
                          cp.featureIndexB);
    else if (bodyB.numTriangles == 0)
    {
      cp.featureTypeB = ContactFeatureSphere;
      cp.featureIndexB = 0;
    }
  }
}

void setLocalAnchors(contactpoint& cp, const ContactBodyView& bodyA,
                     const ContactBodyView& bodyB)
{
  const Point3 pA = pointAt(cp.P);
  const Point3 pB = pointAt(cp.Q);
  const Point3 dA = subv(pA, bodyCentroid(bodyA));
  const Point3 dB = subv(pB, bodyCentroid(bodyB));
  if (bodyA.orientation != nullptr)
  {
    const iREAL* R = bodyA.orientation;
    cp.localAnchorA[0] = R[0] * dA[0] + R[1] * dA[1] + R[2] * dA[2];
    cp.localAnchorA[1] = R[3] * dA[0] + R[4] * dA[1] + R[5] * dA[2];
    cp.localAnchorA[2] = R[6] * dA[0] + R[7] * dA[1] + R[8] * dA[2];
  }
  else
  {
    cp.localAnchorA[0] = dA[0];
    cp.localAnchorA[1] = dA[1];
    cp.localAnchorA[2] = dA[2];
  }
  if (bodyB.orientation != nullptr)
  {
    const iREAL* R = bodyB.orientation;
    cp.localAnchorB[0] = R[0] * dB[0] + R[1] * dB[1] + R[2] * dB[2];
    cp.localAnchorB[1] = R[3] * dB[0] + R[4] * dB[1] + R[5] * dB[2];
    cp.localAnchorB[2] = R[6] * dB[0] + R[7] * dB[1] + R[8] * dB[2];
  }
  else
  {
    cp.localAnchorB[0] = dB[0];
    cp.localAnchorB[1] = dB[1];
    cp.localAnchorB[2] = dB[2];
  }
}

struct Group
{
  std::size_t first = 0;
  std::vector<contactpoint> points;
};

struct FaceCluster
{
  std::vector<int> triangles;
  Point3 normal = {{0, 0, 0}};
  Point3 point = {{0, 0, 0}};
  int minTri = -1;
};

int addTriangleToCluster(const ContactBodyView& body, int tri,
                         std::vector<FaceCluster>& clusters,
                         std::vector<int>& triToCluster, iREAL planeTol)
{
  if (tri < 0 || tri >= (int)triToCluster.size()) return -1;
  if (triToCluster[tri] >= 0) return triToCluster[tri];
  Point3 tv[3], n;
  iREAL area2 = 0.0;
  if (!triGeometry(body, tri, tv, n, area2)) return -1;
  for (std::size_t c = 0; c < clusters.size(); ++c)
  {
    if (std::fabs(dotv(n, clusters[c].normal)) < 0.999) continue;
    if (std::fabs(dotv(subv(tv[0], clusters[c].point),
                       clusters[c].normal)) > planeTol)
      continue;
    clusters[c].triangles.push_back(tri);
    clusters[c].minTri = std::min(clusters[c].minTri, tri);
    triToCluster[tri] = (int)c;
    return (int)c;
  }
  FaceCluster fc;
  fc.triangles.push_back(tri);
  fc.normal = n;
  fc.point = tv[0];
  fc.minTri = tri;
  clusters.push_back(fc);
  triToCluster[tri] = (int)clusters.size() - 1;
  return (int)clusters.size() - 1;
}

contactpoint makeManifoldContact(const contactpoint& base,
                                 const ManifoldPointData& mp,
                                 int featureIndexA, int featureIndexB)
{
  contactpoint cp = base;
  for (int d = 0; d < 3; ++d)
  {
    cp.P[d] = mp.P[d];
    cp.Q[d] = mp.Q[d];
    cp.x[d] = mp.x[d];
    cp.normal[d] = mp.normal[d];
  }
  cp.depth = mp.depth;
  cp.featureTypeA = ContactFeatureFace;
  cp.featureTypeB = ContactFeatureFace;
  cp.featureIndexA = featureIndexA;
  cp.featureIndexB = featureIndexB;
  cp.triangleA = featureIndexA;
  cp.triangleB = featureIndexB;
  return cp;
}

void finishGroups(std::vector<Group>& groups,
                  const ContactBodyView& bodyA,
                  const ContactBodyView& bodyB,
                  std::vector<contactpoint>& out)
{
  std::stable_sort(groups.begin(), groups.end(),
                   [](const Group& a, const Group& b) {
                     return a.first < b.first;
                   });
  out.clear();
  std::size_t total = 0;
  for (std::size_t g = 0; g < groups.size(); ++g)
    total += groups[g].points.size();
  out.reserve(total);
  for (std::size_t g = 0; g < groups.size(); ++g)
  {
    const int manifoldId = (int)g;
    const int manifoldCount = (int)groups[g].points.size();
    for (std::size_t p = 0; p < groups[g].points.size(); ++p)
    {
      contactpoint cp = groups[g].points[p];
      cp.manifoldId = manifoldId;
      cp.manifoldCount = manifoldCount > 0 ? manifoldCount : 1;
      setLocalAnchors(cp, bodyA, bodyB);
      out.push_back(cp);
    }
  }
}

void buildMeshManifoldsImpl(std::vector<contactpoint>& contacts,
                            const ContactBodyView& bodyA,
                            const ContactBodyView& bodyB)
{
  const iREAL scale = std::max(bodyScale(bodyA), bodyScale(bodyB));
  const iREAL planeTol = 1e-4 * scale;
  std::vector<int> mapA(bodyA.numTriangles, -1);
  std::vector<int> mapB(bodyB.numTriangles, -1);
  std::vector<FaceCluster> clustersA, clustersB;

  struct FaceCandidate
  {
    std::size_t idx = 0;
    int ta = -1;
    int tb = -1;
    int ca = -1;
    int cb = -1;
  };
  std::vector<FaceCandidate> candidates;
  for (std::size_t i = 0; i < contacts.size(); ++i)
  {
    const contactpoint& cp = contacts[i];
    const int ta = cp.triangleA;
    const int tb = cp.triangleB;
    if (ta < 0 || tb < 0 || ta >= bodyA.numTriangles ||
        tb >= bodyB.numTriangles)
      continue;
    Point3 va[3], na, vb[3], nb;
    iREAL aa = 0.0, ab = 0.0;
    if (!triGeometry(bodyA, ta, va, na, aa) ||
        !triGeometry(bodyB, tb, vb, nb, ab))
      continue;
    if (std::fabs(dotv(na, nb)) < 0.95) continue;
    const Point3 cn = unitv(pointAt(cp.normal));
    if (len2v(cn) > 0.0 &&
        (std::fabs(dotv(cn, na)) < 0.95 || std::fabs(dotv(cn, nb)) < 0.95))
      continue;
    const int ca = addTriangleToCluster(bodyA, ta, clustersA, mapA, planeTol);
    const int cb = addTriangleToCluster(bodyB, tb, clustersB, mapB, planeTol);
    if (ca < 0 || cb < 0) continue;
    FaceCandidate fc;
    fc.idx = i;
    fc.ta = ta;
    fc.tb = tb;
    fc.ca = ca;
    fc.cb = cb;
    candidates.push_back(fc);
  }

  struct FacePair
  {
    int ca = -1;
    int cb = -1;
    std::size_t first = 0;
    std::vector<std::size_t> indices;
  };
  std::vector<FacePair> pairs;
  std::map<std::pair<int, int>, int> pairMap;
  for (std::size_t i = 0; i < candidates.size(); ++i)
  {
    const std::pair<int, int> key(candidates[i].ca, candidates[i].cb);
    std::map<std::pair<int, int>, int>::iterator it = pairMap.find(key);
    int pIdx;
    if (it == pairMap.end())
    {
      pIdx = (int)pairs.size();
      pairMap.insert(std::make_pair(key, pIdx));
      FacePair fp;
      fp.ca = candidates[i].ca;
      fp.cb = candidates[i].cb;
      fp.first = candidates[i].idx;
      pairs.push_back(fp);
    }
    else
    {
      pIdx = it->second;
    }
    pairs[pIdx].indices.push_back(candidates[i].idx);
    pairs[pIdx].first = std::min(pairs[pIdx].first, candidates[i].idx);
  }

  std::vector<char> consumed(contacts.size(), 0);
  std::vector<Group> groups;
  for (std::size_t pi = 0; pi < pairs.size(); ++pi)
  {
    const FacePair& fp = pairs[pi];
    const FaceCluster& fca = clustersA[fp.ca];
    const FaceCluster& fcb = clustersB[fp.cb];
    iREAL areaA = 0.0, areaB = 0.0;
    std::vector<Point3> polyA = facePolygonFromTriangles(
        bodyA, fca.triangles, fca.normal, fca.point, scale, areaA);
    std::vector<Point3> polyB = facePolygonFromTriangles(
        bodyB, fcb.triangles, fcb.normal, fcb.point, scale, areaB);
    if (polyA.size() < 3 || polyB.size() < 3 ||
        areaA <= 1e-18 * scale * scale || areaB <= 1e-18 * scale * scale)
      continue;
    /* Stable reference-face normals: orient each body's face outward toward
     * the other body using the body centres, not the raw closest-point vector
     * (which inverts on a penetrated plane). This keeps the face normal from
     * flipping as a flat contact oscillates around zero gap. */
    Point3 normalA = unitv(fca.normal);
    Point3 normalB = unitv(fcb.normal);
    const Point3 sep = subv(bodyCentroid(bodyB), bodyCentroid(bodyA));
    if (len2v(sep) > 0.0)
    {
      const Point3 sepU = unitv(sep);
      if (dotv(normalA, sepU) < 0.0) normalA = mulv(normalA, -1.0);
      if (dotv(normalB, sepU) > 0.0) normalB = mulv(normalB, -1.0);
    }
    if (std::fabs(dotv(normalA, normalB)) < 0.95)
      continue;
    const Point3 inputN = normalB;
    std::vector<ManifoldPointData> mps;
    Point3 outN;
    if (!buildFaceManifold(polyA, normalA, polyB, normalB, areaA, areaB,
                           bodyA.globalId, bodyB.globalId, inputN, -1.0, scale,
                           mps, outN))
      continue;
    const contactpoint base = contacts[fp.indices[0]];
    Group group;
    group.first = fp.first;
    group.points.reserve(mps.size());
    for (std::size_t k = 0; k < mps.size(); ++k)
      group.points.push_back(makeManifoldContact(base, mps[k],
                                                 fca.minTri, fcb.minTri));
    for (std::size_t k = 0; k < fp.indices.size(); ++k)
      consumed[fp.indices[k]] = 1;
    groups.push_back(group);
  }

  for (std::size_t i = 0; i < contacts.size(); ++i)
  {
    if (consumed[i]) continue;
    contactpoint cp = contacts[i];
    fillSingleFeature(cp, bodyA, bodyB);
    Group group;
    group.first = i;
    group.points.push_back(cp);
    groups.push_back(group);
  }
  finishGroups(groups, bodyA, bodyB, contacts);
}

void buildConvexManifoldsImpl(std::vector<contactpoint>& contacts,
                              const ContactBodyView& bodyA,
                              const ContactBodyView& bodyB)
{
  const iREAL scale = std::max(bodyScale(bodyA), bodyScale(bodyB));
  std::vector<char> consumed(contacts.size(), 0);
  std::vector<Group> groups;
  for (std::size_t i = 0; i < contacts.size(); ++i)
  {
    contactpoint cp = contacts[i];
    Point3 n = unitv(pointAt(cp.normal));
    if (len2v(n) == 0.0)
    {
      n = unitv(subv(bodyCentroid(bodyA), bodyCentroid(bodyB)));
      if (len2v(n) == 0.0) n = makeP(0, 0, 1);
    }
    const SupportFeature fa = extractSupportFeature(bodyA, mulv(n, -1.0), scale);
    const SupportFeature fb = extractSupportFeature(bodyB, n, scale);

    bool madeManifold = false;
    if (!consumed[i] && fa.hasPolygon && fb.hasPolygon)
    {
      std::vector<ManifoldPointData> mps;
      Point3 outN;
      if (buildFaceManifold(fa.polygon, fa.normal, fb.polygon, fb.normal,
                            fa.area, fb.area, bodyA.globalId, bodyB.globalId,
                            n, cp.depth, scale, mps, outN))
      {
        Group group;
        group.first = i;
        group.points.reserve(mps.size());
        for (std::size_t k = 0; k < mps.size(); ++k)
          group.points.push_back(makeManifoldContact(cp, mps[k],
                                                     fa.featureIndex,
                                                     fb.featureIndex));
        consumed[i] = 1;
        groups.push_back(group);
        madeManifold = true;
      }
    }
    if (!madeManifold)
    {
      cp.featureTypeA = fa.featureType;
      cp.featureIndexA = fa.featureIndex;
      if (cp.featureTypeA == ContactFeatureNone)
        cp.featureTypeA = ContactFeatureSupport;
      cp.featureTypeB = fb.featureType;
      cp.featureIndexB = fb.featureIndex;
      if (cp.featureTypeB == ContactFeatureNone)
        cp.featureTypeB = ContactFeatureSupport;
      Group group;
      group.first = i;
      group.points.push_back(cp);
      groups.push_back(group);
    }
  }
  finishGroups(groups, bodyA, bodyB, contacts);
}

}  // namespace

void delta::contact::detection::buildContactManifolds(
    std::vector<contactpoint>& contacts,
    const ContactBodyView& bodyA,
    const ContactBodyView& bodyB,
    ManifoldSource source)
{
  if (contacts.empty()) return;
  if (source == ManifoldSource::ConvexSupport &&
      bodyA.convex != nullptr && bodyB.convex != nullptr)
    buildConvexManifoldsImpl(contacts, bodyA, bodyB);
  else
    buildMeshManifoldsImpl(contacts, bodyA, bodyB);
}
