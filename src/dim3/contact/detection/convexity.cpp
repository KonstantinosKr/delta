/*
 * Load-time convexity classification for closed triangle meshes.
 *
 * This file is part of Delta and is distributed under the MIT license.
 */

#include "dim3/contact/detection/convexity.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <utility>
#include <vector>

namespace delta {
namespace contact {
namespace detection {

namespace {

using P3 = std::array<iREAL, 3>;

inline P3 addp(const P3& a, const P3& b)
{
  return {{a[0] + b[0], a[1] + b[1], a[2] + b[2]}};
}

inline P3 subp(const P3& a, const P3& b)
{
  return {{a[0] - b[0], a[1] - b[1], a[2] - b[2]}};
}

inline P3 mulp(const P3& a, iREAL s)
{
  return {{a[0] * s, a[1] * s, a[2] * s}};
}

inline iREAL dotp(const P3& a, const P3& b)
{
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline P3 crossp(const P3& a, const P3& b)
{
  return {{a[1] * b[2] - a[2] * b[1],
           a[2] * b[0] - a[0] * b[2],
           a[0] * b[1] - a[1] * b[0]}};
}

inline iREAL lenp(const P3& a)
{
  return std::sqrt(dotp(a, a));
}

inline long long edgeKey(int u, int v)
{
  return (static_cast<long long>(u) << 32) ^ static_cast<long long>(v);
}

struct EdgeInfo
{
  int count = 0;
  int dir = 0; /* +1 for min->max half-edge, -1 for max->min */
  int t0 = -1;
  int t1 = -1;
};

struct HFace
{
  int a = 0;
  int b = 0;
  int c = 0;
  P3 n = {{0, 0, 0}};
};

bool makeHullFace(const std::vector<P3>& pts, int a, int b, int c,
                  const P3& interior, HFace& f)
{
  P3 n = crossp(subp(pts[b], pts[a]), subp(pts[c], pts[a]));
  const iREAL l = lenp(n);
  if (!(l > 1e-300))
    return false;
  n = mulp(n, 1 / l);
  if (dotp(n, subp(interior, pts[a])) > 0)
  {
    std::swap(b, c);
    n = mulp(n, -1);
  }
  f.a = a; f.b = b; f.c = c;
  f.n = n;
  return true;
}

/* Incremental 3D convex hull; returns the vertex indices appearing on the hull
 * boundary. Empty for degenerate/coplanar inputs. */
std::vector<int> computeHullVertices(const std::vector<P3>& pts, iREAL scale)
{
  const int n = static_cast<int>(pts.size());
  if (n < 4)
    return {};

  const iREAL eps = std::max<iREAL>(1e-10 * scale, 1e-12);

  int i0 = 0;
  int i1 = -1;
  iREAL bestD2 = -1;
  for (int i = 0; i < n; ++i)
  {
    const iREAL d2 = dotp(subp(pts[i], pts[i0]), subp(pts[i], pts[i0]));
    if (d2 > bestD2)
    {
      bestD2 = d2;
      i1 = i;
    }
  }
  if (!(bestD2 > eps * eps))
    return {};
  if (i1 == i0)
    return {};

  const P3 e01 = subp(pts[i1], pts[i0]);
  int i2 = -1;
  iREAL bestA2 = 0;
  for (int i = 0; i < n; ++i)
  {
    const P3 c = crossp(e01, subp(pts[i], pts[i0]));
    const iREAL a2 = dotp(c, c);
    if (a2 > bestA2)
    {
      bestA2 = a2;
      i2 = i;
    }
  }
  if (!(bestA2 > eps * eps * dotp(e01, e01)))
    return {};
  if (i2 == i0 || i2 == i1)
    return {};

  const P3 n012 = crossp(e01, subp(pts[i2], pts[i0]));
  const iREAL n012Len = lenp(n012);
  int i3 = -1;
  iREAL bestH = 0;
  for (int i = 0; i < n; ++i)
  {
    const iREAL h = std::fabs(dotp(n012, subp(pts[i], pts[i0])) / n012Len);
    if (h > bestH)
    {
      bestH = h;
      i3 = i;
    }
  }
  if (!(bestH > eps))
    return {};
  if (i3 == i0 || i3 == i1 || i3 == i2)
    return {};

  const int tetra[4] = {i0, i1, i2, i3};
  P3 interior = {{0, 0, 0}};
  for (int k = 0; k < 4; ++k)
    interior = addp(interior, pts[tetra[k]]);
  interior = mulp(interior, 0.25);

  std::vector<HFace> faces;
  const int combos[4][3] = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};
  for (int k = 0; k < 4; ++k)
  {
    HFace f;
    if (!makeHullFace(pts, tetra[combos[k][0]], tetra[combos[k][1]],
                      tetra[combos[k][2]], interior, f))
      return {};
    faces.push_back(f);
  }

  std::vector<char> used(n, 0);
  for (int k = 0; k < 4; ++k)
    used[tetra[k]] = 1;

  for (int pidx = 0; pidx < n; ++pidx)
  {
    if (used[pidx])
      continue;
    const P3 p = pts[pidx];

    std::vector<char> visible(faces.size(), 0);
    int visibleCount = 0;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
    {
      if (dotp(faces[i].n, subp(p, pts[faces[i].a])) > eps)
      {
        visible[i] = 1;
        visibleCount++;
      }
    }
    if (visibleCount == 0)
      continue;

    std::unordered_map<long long, int> dirCount;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
    {
      if (!visible[i])
        continue;
      const HFace& f = faces[i];
      dirCount[edgeKey(f.a, f.b)]++;
      dirCount[edgeKey(f.b, f.c)]++;
      dirCount[edgeKey(f.c, f.a)]++;
    }

    std::vector<std::pair<int, int>> horizon;
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
    {
      if (!visible[i])
        continue;
      const HFace& f = faces[i];
      const std::pair<int, int> edges[3] = {
          {f.a, f.b}, {f.b, f.c}, {f.c, f.a}};
      for (const auto& e : edges)
        if (dirCount.find(edgeKey(e.second, e.first)) == dirCount.end())
          horizon.push_back(e);
    }

    std::vector<HFace> next;
    next.reserve(faces.size() + horizon.size());
    for (int i = 0; i < static_cast<int>(faces.size()); ++i)
      if (!visible[i])
        next.push_back(faces[i]);

    for (const auto& e : horizon)
    {
      HFace f;
      if (makeHullFace(pts, e.first, e.second, pidx, interior, f))
        next.push_back(f);
    }
    faces.swap(next);
    if (faces.size() > 4096)
      break; /* shortcut: bounded hull faces; upgrade if huge meshes are classified offline */
  }

  if (faces.empty())
    return {};

  /* Include every input vertex lying on the hull boundary, not just the
   * extreme vertices that happened to become face corners: coplanar points
   * inside a hull face are boundary vertices too. */
  std::vector<int> hull;
  for (int pidx = 0; pidx < n; ++pidx)
  {
    bool inside = true;
    bool onBoundary = false;
    for (const HFace& f : faces)
    {
      const iREAL d = dotp(f.n, subp(pts[pidx], pts[f.a]));
      if (d > eps)
      {
        inside = false;
        break;
      }
      if (std::fabs(d) <= eps)
        onBoundary = true;
    }
    if (inside && onBoundary)
      hull.push_back(pidx);
  }
  return hull;
}

}  // namespace

ConvexMeshInfo classifyConvexMesh(const std::vector<iREAL>& vertices,
                                  const std::vector<int>& triangles)
{
  ConvexMeshInfo info;

  if (vertices.size() % 3 != 0 || triangles.empty() || triangles.size() % 3 != 0)
    return info;

  const int nv = static_cast<int>(vertices.size() / 3);
  const int nt = static_cast<int>(triangles.size() / 3);
  if (nv < 4)
    return info;

  std::vector<P3> pts(nv);
  for (int i = 0; i < nv; ++i)
    pts[i] = {{vertices[3 * i], vertices[3 * i + 1], vertices[3 * i + 2]}};

  P3 lo = pts[0];
  P3 hi = pts[0];
  for (const P3& p : pts)
  {
    for (int d = 0; d < 3; ++d)
    {
      lo[d] = std::min(lo[d], p[d]);
      hi[d] = std::max(hi[d], p[d]);
    }
  }
  iREAL scale = lenp(subp(hi, lo));
  if (!(scale > 1e-12))
    scale = 1e-12;

  const iREAL areaTol2 = (1e-12 * scale * scale) * (1e-12 * scale * scale);

  std::unordered_map<long long, EdgeInfo> edges;
  edges.reserve(static_cast<std::size_t>(nt) * 3);

  bool badIndex = false;
  for (int t = 0; t < nt && !badIndex; ++t)
  {
    const int v[3] = {triangles[3 * t], triangles[3 * t + 1], triangles[3 * t + 2]};
    for (int k = 0; k < 3; ++k)
      if (v[k] < 0 || v[k] >= nv)
        badIndex = true;
    if (badIndex)
      break;
    if (v[0] == v[1] || v[1] == v[2] || v[2] == v[0])
      info.degenerate = true;

    const P3 n = crossp(subp(pts[v[1]], pts[v[0]]), subp(pts[v[2]], pts[v[0]]));
    if (!(dotp(n, n) > areaTol2))
      info.degenerate = true;

    for (int k = 0; k < 3; ++k)
    {
      const int a = v[k];
      const int b = v[(k + 1) % 3];
      if (a == b)
        continue;
      const int mn = std::min(a, b);
      const int mx = std::max(a, b);
      EdgeInfo& e = edges[edgeKey(mn, mx)];
      if (e.count == 0)
        e.t0 = t;
      else if (e.count == 1)
        e.t1 = t;
      e.count++;
      e.dir += (a < b) ? 1 : -1;
    }
  }

  if (badIndex)
  {
    info.degenerate = true;
    return info;
  }

  bool allTwo = true;
  bool allOpposite = true;
  for (const auto& kv : edges)
  {
    if (kv.second.count != 2)
      allTwo = false;
    if (kv.second.count != 2 || kv.second.dir != 0)
      allOpposite = false;
  }

  /* One connected shell through shared edges. */
  bool connected = false;
  if (allTwo)
  {
    std::vector<std::vector<int>> adj(nt);
    for (const auto& kv : edges)
    {
      const EdgeInfo& e = kv.second;
      if (e.t0 >= 0 && e.t1 >= 0)
      {
        adj[e.t0].push_back(e.t1);
        adj[e.t1].push_back(e.t0);
      }
    }
    std::vector<char> seen(nt, 0);
    std::vector<int> stack;
    stack.push_back(0);
    seen[0] = 1;
    int visited = 0;
    while (!stack.empty())
    {
      const int t = stack.back();
      stack.pop_back();
      visited++;
      for (int nb : adj[t])
        if (!seen[nb])
        {
          seen[nb] = 1;
          stack.push_back(nb);
        }
    }
    connected = (visited == nt);
  }

  info.closed = allTwo && connected && !info.degenerate && nt > 0;
  info.consistentWinding = info.closed && allOpposite;

  if (info.closed && info.consistentWinding)
  {
    iREAL vol6 = 0;
    for (int t = 0; t < nt; ++t)
    {
      const P3& a = pts[triangles[3 * t]];
      const P3& b = pts[triangles[3 * t + 1]];
      const P3& c = pts[triangles[3 * t + 2]];
      vol6 += dotp(a, crossp(b, c));
    }
    if (!(std::fabs(vol6) > 1e-12 * scale * scale * scale))
    {
      info.degenerate = true;
    }
    else
    {
      const iREAL sgn = vol6 > 0 ? 1 : -1;
      const iREAL planeTol = 1e-9 * scale;
      bool convex = true;
      for (int t = 0; t < nt && convex; ++t)
      {
        const P3& a = pts[triangles[3 * t]];
        const P3& b = pts[triangles[3 * t + 1]];
        const P3& c = pts[triangles[3 * t + 2]];
        P3 n = crossp(subp(b, a), subp(c, a));
        const iREAL l = lenp(n);
        if (!(l > 0))
        {
          convex = false;
          break;
        }
        n = mulp(n, sgn / l);
        for (int i = 0; i < nv; ++i)
        {
          if (dotp(n, subp(pts[i], a)) > planeTol)
          {
            convex = false;
            break;
          }
        }
      }
      info.convex = convex;
    }
  }

  info.hullVertices = computeHullVertices(pts, scale);
  return info;
}

}  // namespace detection
}  // namespace contact
}  // namespace delta
