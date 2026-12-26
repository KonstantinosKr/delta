/*
 The MIT License (MIT)

 Copyright (c) 2015 Konstantinos Krestenitis

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in all
 copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 SOFTWARE.
 */

#include "penalty_boundary_aware.h"
#include "dim3/contact/detection/penalty.h"
#include "dim3/contact/detection/hardennormal.h"
#include "dim3/contact/detection/simd2.h"

#include <cmath>
#include <vector>

namespace {

using delta::contact::contactpoint;

const iREAL kDegenerateSin2Tol = 1e-24;
const iREAL kParallelNormalTol = 1e-12;
const iREAL kParallelOffsetTol = 1e-12;
const iREAL kBoundaryBaryTol   = 1e-9;
const iREAL kNearZeroDistanceTol = 1e-12;
const iREAL kSegmentSmall      = 1e-30;

struct ClosestPair
{
  iREAL pa[3];
  iREAL pb[3];
  iREAL dist;
};

inline iREAL dot3(const iREAL a[3], const iREAL b[3])
{
  return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

inline void cross3(const iREAL a[3], const iREAL b[3], iREAL out[3])
{
  out[0] = a[1]*b[2] - a[2]*b[1];
  out[1] = a[2]*b[0] - a[0]*b[2];
  out[2] = a[0]*b[1] - a[1]*b[0];
}

inline void sub3(const iREAL a[3], const iREAL b[3], iREAL out[3])
{
  out[0] = a[0] - b[0];
  out[1] = a[1] - b[1];
  out[2] = a[2] - b[2];
}

inline iREAL length3(const iREAL a[3])
{
  return std::sqrt(dot3(a, a));
}

bool isDegenerateTriangle(const iREAL A[3][3])
{
  iREAL BA[3], CA[3];
  sub3(A[1], A[0], BA);
  sub3(A[2], A[0], CA);
  const iREAL la = length3(BA);
  const iREAL lc = length3(CA);
  if (!(la > 0.0) || !(lc > 0.0)) return true;
  iREAL u[3] = {BA[0]/la, BA[1]/la, BA[2]/la};
  iREAL v[3] = {CA[0]/lc, CA[1]/lc, CA[2]/lc};
  iREAL n[3];
  cross3(u, v, n);
  return dot3(n, n) <= kDegenerateSin2Tol;
}

/* Closest points between two segments. Mirrors the segment-segment formula in
 * brute force (which in turn follows the standard Eberly derivation), so when
 * this primitive is the selected witness the result is bit-identical to bf. */
void closestEdgeEdge(const iREAL A1[3], const iREAL A2[3],
                     const iREAL B1[3], const iREAL B2[3],
                     iREAL pa[3], iREAL pb[3], iREAL& dist)
{
  iREAL u[3], v[3], w[3];
  sub3(A1, A2, u);
  sub3(B1, B2, v);
  sub3(A2, B2, w);

  const iREAL a = dot3(u, u);
  const iREAL b = dot3(u, v);
  const iREAL c = dot3(v, v);
  const iREAL d = dot3(u, w);
  const iREAL e = dot3(v, w);

  iREAL D = a*c - b*b;
  iREAL sD = D;
  iREAL tD = D;
  iREAL sN = 0.0;
  iREAL tN = 0.0;

  if (D < kSegmentSmall)
  {
    sN = 0.0;
    sD = 1.0;
    tN = e;
    tD = c;
  }
  else
  {
    sN = b*e - c*d;
    tN = a*e - b*d;
    if (sN < 0.0)
    {
      sN = 0.0;
      tN = e;
      tD = c;
    }
    else if (sN > sD)
    {
      sN = sD;
      tN = e + b;
      tD = c;
    }
  }

  if (tN < 0.0)
  {
    tN = 0.0;
    if (-d < 0.0)
    {
      sN = 0.0;
    }
    else if (-d > a)
    {
      sN = sD;
    }
    else
    {
      sN = -d;
      sD = a;
    }
  }
  else if (tN > tD)
  {
    tN = tD;
    if ((-d + b) < 0.0)
    {
      sN = 0.0;
    }
    else if ((-d + b) > a)
    {
      sN = sD;
    }
    else
    {
      sN = -d + b;
      sD = a;
    }
  }

  iREAL sc = 0.0, tc = 0.0;
  if (!(std::abs(sN) < kSegmentSmall)) sc = sN / sD;
  if (!(std::abs(tN) < kSegmentSmall)) tc = tN / tD;

  iREAL dP[3];
  dP[0] = w[0] + sc*u[0] - tc*v[0];
  dP[1] = w[1] + sc*u[1] - tc*v[1];
  dP[2] = w[2] + sc*u[2] - tc*v[2];
  dist = std::sqrt(dot3(dP, dP));

  pa[0] = A2[0] + u[0]*sc;
  pa[1] = A2[1] + u[1]*sc;
  pa[2] = A2[2] + u[2]*sc;
  pb[0] = B2[0] + v[0]*tc;
  pb[1] = B2[1] + v[1]*tc;
  pb[2] = B2[2] + v[2]*tc;
}

/* Closest point on triangle (V0,V1,V2) to P. The Voronoi-region branch order
 * and barycentric output formula mirror bf so the same primitive wins with the
 * same witness. */
void closestPointOnTriangle(const iREAL V0[3], const iREAL V1[3],
                            const iREAL V2[3], const iREAL P[3],
                            iREAL out[3], iREAL& dist)
{
  iREAL e0[3], e1[3], w[3];
  sub3(V1, V0, e0);
  sub3(V2, V0, e1);
  sub3(V0, P, w);

  const iREAL a = dot3(e0, e0);
  const iREAL b = dot3(e0, e1);
  const iREAL c = dot3(e1, e1);
  const iREAL d = dot3(e0, w);
  const iREAL e = dot3(e1, w);
  const iREAL f = dot3(w, w);

  const iREAL det = a*c - b*b;
  iREAL s = b*e - c*d;
  iREAL t = b*d - a*e;
  iREAL sqrDistance = 0.0;

  if ((s + t) <= det)
  {
    if (s < 0.0)
    {
      if (t < 0.0)
      {
        /* region 4 */
        if (d < 0.0)
        {
          t = 0.0;
          if (-d >= a)
          {
            s = 1.0;
            sqrDistance = a + 2.0*d + f;
          }
          else
          {
            s = -d / a;
            sqrDistance = d*s + f;
          }
        }
        else
        {
          s = 0.0;
          if (e >= 0.0)
          {
            t = 0.0;
            sqrDistance = f;
          }
          else
          {
            if (-e >= c)
            {
              t = 1.0;
              sqrDistance = c + 2.0*e + f;
            }
            else
            {
              t = -e / c;
              sqrDistance = e*t + f;
            }
          }
        }
      }
      else
      {
        /* region 3 */
        s = 0.0;
        if (e >= 0.0)
        {
          t = 0.0;
          sqrDistance = f;
        }
        else
        {
          if (-e >= c)
          {
            t = 1.0;
            sqrDistance = c + 2.0*e + f;
          }
          else
          {
            t = -e / c;
            sqrDistance = e*t + f;
          }
        }
      }
    }
    else
    {
      if (t < 0.0)
      {
        /* region 5 */
        t = 0.0;
        if (d >= 0.0)
        {
          s = 0.0;
          sqrDistance = f;
        }
        else
        {
          if (-d >= a)
          {
            s = 1.0;
            sqrDistance = a + 2.0*d + f;
          }
          else
          {
            s = -d / a;
            sqrDistance = d*s + f;
          }
        }
      }
      else
      {
        /* region 0 */
        const iREAL invDet = 1.0 / det;
        s = s * invDet;
        t = t * invDet;
        sqrDistance = s*(a*s + b*t + 2.0*d) +
                      t*(b*s + c*t + 2.0*e) + f;
      }
    }
  }
  else
  {
    if (s < 0.0)
    {
      /* region 2 */
      const iREAL tmp0 = b + d;
      const iREAL tmp1 = c + e;
      if (tmp1 > tmp0)
      {
        const iREAL numer = tmp1 - tmp0;
        const iREAL denom = a - 2.0*b + c;
        if (numer >= denom)
        {
          s = 1.0;
          t = 0.0;
          sqrDistance = a + 2.0*d + f;
        }
        else
        {
          s = numer / denom;
          t = 1.0 - s;
          sqrDistance = s*(a*s + b*t + 2.0*d) +
                        t*(b*s + c*t + 2.0*e) + f;
        }
      }
      else
      {
        s = 0.0;
        if (tmp1 <= 0.0)
        {
          t = 1.0;
          sqrDistance = c + 2.0*e + f;
        }
        else
        {
          if (e >= 0.0)
          {
            t = 0.0;
            sqrDistance = f;
          }
          else
          {
            t = -e / c;
            sqrDistance = e*t + f;
          }
        }
      }
    }
    else
    {
      if (t < 0.0)
      {
        /* region 6 */
        const iREAL tmp0 = b + e;
        const iREAL tmp1 = a + d;
        if (tmp1 > tmp0)
        {
          const iREAL numer = tmp1 - tmp0;
          const iREAL denom = a - 2.0*b + c;
          if (numer >= denom)
          {
            t = 1.0;
            s = 0.0;
            sqrDistance = c + 2.0*e + f;
          }
          else
          {
            t = numer / denom;
            s = 1.0 - t;
            sqrDistance = s*(a*s + b*t + 2.0*d) +
                          t*(b*s + c*t + 2.0*e) + f;
          }
        }
        else
        {
          t = 0.0;
          if (tmp1 <= 0.0)
          {
            s = 1.0;
            sqrDistance = a + 2.0*d + f;
          }
          else
          {
            if (d >= 0.0)
            {
              s = 0.0;
              sqrDistance = f;
            }
            else
            {
              s = -d / a;
              sqrDistance = d*s + f;
            }
          }
        }
      }
      else
      {
        /* region 1 */
        const iREAL numer = c + e - b - d;
        if (numer <= 0.0)
        {
          s = 0.0;
          t = 1.0;
          sqrDistance = c + 2.0*e + f;
        }
        else
        {
          const iREAL denom = a - 2.0*b + c;
          if (numer >= denom)
          {
            s = 1.0;
            t = 0.0;
            sqrDistance = a + 2.0*d + f;
          }
          else
          {
            s = numer / denom;
            t = 1.0 - s;
            sqrDistance = s*(a*s + b*t + 2.0*d) +
                          t*(b*s + c*t + 2.0*e) + f;
          }
        }
      }
    }
  }

  if (sqrDistance <= 0.0) sqrDistance = 0.0;
  dist = std::sqrt(sqrDistance);
  out[0] = V0[0] + (V2[0] - V0[0])*t + (V1[0] - V0[0])*s;
  out[1] = V0[1] + (V2[1] - V0[1])*t + (V1[1] - V0[1])*s;
  out[2] = V0[2] + (V2[2] - V0[2])*t + (V1[2] - V0[2])*s;
}

/* Exact feature solve over all vertex-face and edge-edge candidates, with the
 * tie order used by brute force: earlier candidate wins, and a vertex-face tie
 * overrides the edge-edge minimum. */
void exactFeatureSolver(const iREAL A[3][3], const iREAL B[3][3],
                        ClosestPair& out)
{
  static const int edges[3][2] = {{0,1}, {1,2}, {2,0}};

  iREAL edgeMin = 1e30;
  iREAL edgePA[3] = {0,0,0}, edgePB[3] = {0,0,0};

  for (int i = 0; i < 3; ++i)
  {
    for (int j = 0; j < 3; ++j)
    {
      iREAL pa[3], pb[3], dist = 0.0;
      closestEdgeEdge(A[edges[i][0]], A[edges[i][1]],
                      B[edges[j][0]], B[edges[j][1]],
                      pa, pb, dist);
      if (dist < edgeMin)
      {
        edgeMin = dist;
        edgePA[0] = pa[0]; edgePA[1] = pa[1]; edgePA[2] = pa[2];
        edgePB[0] = pb[0]; edgePB[1] = pb[1]; edgePB[2] = pb[2];
      }
    }
  }

  iREAL vertexMin = 1e30;
  iREAL vertexPA[3] = {0,0,0}, vertexPB[3] = {0,0,0};

  for (int j = 0; j < 3; ++j)
  {
    iREAL q[3], dist = 0.0;
    closestPointOnTriangle(A[0], A[1], A[2], B[j], q, dist);
    if (dist < vertexMin)
    {
      vertexMin = dist;
      vertexPA[0] = q[0]; vertexPA[1] = q[1]; vertexPA[2] = q[2];
      vertexPB[0] = B[j][0]; vertexPB[1] = B[j][1]; vertexPB[2] = B[j][2];
    }
  }
  for (int j = 0; j < 3; ++j)
  {
    iREAL q[3], dist = 0.0;
    closestPointOnTriangle(B[0], B[1], B[2], A[j], q, dist);
    if (dist < vertexMin)
    {
      vertexMin = dist;
      vertexPA[0] = A[j][0]; vertexPA[1] = A[j][1]; vertexPA[2] = A[j][2];
      vertexPB[0] = q[0]; vertexPB[1] = q[1]; vertexPB[2] = q[2];
    }
  }

  if (vertexMin > edgeMin)
  {
    out.pa[0] = edgePA[0]; out.pa[1] = edgePA[1]; out.pa[2] = edgePA[2];
    out.pb[0] = edgePB[0]; out.pb[1] = edgePB[1]; out.pb[2] = edgePB[2];
    out.dist = edgeMin;
  }
  else
  {
    out.pa[0] = vertexPA[0]; out.pa[1] = vertexPA[1]; out.pa[2] = vertexPA[2];
    out.pb[0] = vertexPB[0]; out.pb[1] = vertexPB[1]; out.pb[2] = vertexPB[2];
    out.dist = vertexMin;
  }

  if (!(out.dist == out.dist) || out.dist > 1e20)
  {
    /* All candidates degenerated to NaN (both triangles without a usable
     * feature); keep a finite deterministic witness. */
    out.pa[0] = A[0][0]; out.pa[1] = A[0][1]; out.pa[2] = A[0][2];
    out.pb[0] = B[0][0]; out.pb[1] = B[0][1]; out.pb[2] = B[0][2];
    iREAL d[3] = {out.pa[0]-out.pb[0], out.pa[1]-out.pb[1], out.pa[2]-out.pb[2]};
    out.dist = length3(d);
  }
}

/* Coplanar / parallel-face exact solve in a 2D orthonormal basis on A's plane.
 * Both planes share the same projected triangle pair; the 3D separation of a
 * projected point from B's plane is the constant plane offset, so the 3D
 * squared distance is the 2D squared distance plus offset^2. Lifting each
 * witness back to its own plane keeps PA on A and PB on B. */
void parallelFaceSolver(const iREAL A[3][3], const iREAL B[3][3],
                        const iREAL normalA[3], const iREAL normalB[3],
                        ClosestPair& out)
{
  iREAL edge[3];
  sub3(A[1], A[0], edge);
  const iREAL elen = length3(edge);
  iREAL e1[3];
  if (elen > 0.0)
  {
    e1[0] = edge[0]/elen; e1[1] = edge[1]/elen; e1[2] = edge[2]/elen;
  }
  else
  {
    e1[0] = 1.0; e1[1] = 0.0; e1[2] = 0.0;
  }
  iREAL e2[3];
  cross3(normalA, e1, e2);
  const iREAL e2len = length3(e2);
  if (e2len > 0.0)
  {
    e2[0] /= e2len; e2[1] /= e2len; e2[2] /= e2len;
  }

  iREAL A2[3][3], B2[3][3];
  for (int i = 0; i < 3; ++i)
  {
    for (int k = 0; k < 3; ++k)
    {
      iREAL d[3];
      sub3(A[i], A[0], d);
      A2[i][0] = dot3(d, e1);
      A2[i][1] = dot3(d, e2);
      A2[i][2] = 0.0;

      sub3(B[i], A[0], d);
      B2[i][0] = dot3(d, e1);
      B2[i][1] = dot3(d, e2);
      B2[i][2] = 0.0;
    }
  }

  ClosestPair projected;
  exactFeatureSolver(A2, B2, projected);

  /* Lift the 2D witnesses to the 3D A and B planes. */
  iREAL pa[3], pb[3];
  pa[0] = A[0][0] + e1[0]*projected.pa[0] + e2[0]*projected.pa[1];
  pa[1] = A[0][1] + e1[1]*projected.pa[0] + e2[1]*projected.pa[1];
  pa[2] = A[0][2] + e1[2]*projected.pa[0] + e2[2]*projected.pa[1];

  iREAL base[3];
  base[0] = A[0][0] + e1[0]*projected.pb[0] + e2[0]*projected.pb[1];
  base[1] = A[0][1] + e1[1]*projected.pb[0] + e2[1]*projected.pb[1];
  base[2] = A[0][2] + e1[2]*projected.pb[0] + e2[2]*projected.pb[1];

  /* Project base along B's normal onto B's plane (identical to the plane
   * offset lift for exactly parallel planes, and robust when they are parallel
   * only up to tolerance). */
  iREAL bd[3];
  sub3(B[0], base, bd);
  const iREAL h = dot3(bd, normalB);
  pb[0] = base[0] + normalB[0]*h;
  pb[1] = base[1] + normalB[1]*h;
  pb[2] = base[2] + normalB[2]*h;

  iREAL d[3];
  sub3(pa, pb, d);
  out.pa[0] = pa[0]; out.pa[1] = pa[1]; out.pa[2] = pa[2];
  out.pb[0] = pb[0]; out.pb[1] = pb[1]; out.pb[2] = pb[2];
  out.dist = length3(d);
}

bool interiorBarycentric(const iREAL V0[3], const iREAL V1[3],
                         const iREAL V2[3], const iREAL P[3],
                         iREAL tol)
{
  iREAL e0[3], e1[3], w[3];
  sub3(V1, V0, e0);
  sub3(V2, V0, e1);
  sub3(P, V0, w);
  const iREAL d00 = dot3(e0, e0);
  const iREAL d01 = dot3(e0, e1);
  const iREAL d11 = dot3(e1, e1);
  const iREAL det = d00*d11 - d01*d01;
  if (!(det > 0.0)) return false;
  const iREAL r0 = dot3(w, e0);
  const iREAL r1 = dot3(w, e1);
  const iREAL s = (r0*d11 - d01*r1) / det;
  const iREAL t = (d00*r1 - d01*r0) / det;
  if (!(s == s) || !(t == t)) return false;
  return s > tol && t > tol && (s + t) < 1.0 - tol;
}

} /* namespace */

/* 2D helpers for the branchless lane version below. All operate on v2df
 * lanes with 2D vectors packed as (x-lane-vector, y-lane-vector) pairs of
 * v2df registers. */
namespace {

namespace simd = delta::contact::detection::simd;

using simd::v2df;
using simd::v2di;
using simd::v2splat;
using simd::v2sel;
using simd::v2true;
using simd::v2false;
using simd::kSimdLanes;

static inline v2df v2clamp01(v2df x)
{
  const v2df zero = v2splat(0.0), one = v2splat(1.0);
  return v2sel((x < zero), zero, v2sel((x > one), one, x));
}

/* Closest point on 2D segment (px,py)-(qx,qy) to point (wx,wy): clamped
 * projection. Returns the distance; witness via out pointers. */
static inline v2df v2PointSegment2D(
  v2df px, v2df py, v2df qx, v2df qy, v2df wx, v2df wy,
  v2df& ox, v2df& oy)
{
  const v2df ex = qx - px, ey = qy - py;
  const v2df len2 = ex*ex + ey*ey;
  const v2df zero = v2splat(0.0);
  const v2di safe = len2 > zero;
  const v2df t = v2sel(safe,
      v2clamp01(((wx - px)*ex + (wy - py)*ey) / len2), zero);
  ox = px + ex*t;
  oy = py + ey*t;
  const v2df dx = wx - ox, dy = wy - oy;
  return dx*dx + dy*dy;
}

/* Squared distance from point to 2D triangle with barycentric interior
 * test; witness is the point itself when inside (distance 0). */
static inline v2df v2PointTriangle2D(
  v2df ax, v2df ay, v2df bx, v2df by, v2df cx, v2df cy,
  v2df wx, v2df wy,
  v2df& ox, v2df& oy, v2df& dist2)
{
  v2df b0x, b0y, b1x, b1y, b2x, b2y;
  v2df d0 = v2PointSegment2D(ax, ay, bx, by, wx, wy, b0x, b0y);
  v2df d1 = v2PointSegment2D(bx, by, cx, cy, wx, wy, b1x, b1y);
  v2df d2 = v2PointSegment2D(cx, cy, ax, ay, wx, wy, b2x, b2y);
  (void)d0; (void)d1; (void)d2;

  /* interior projection */
  const v2df e0x = bx - ax, e0y = by - ay;
  const v2df e1x = cx - ax, e1y = cy - ay;
  const v2df w0x = wx - ax, w0y = wy - ay;
  const v2df d00 = e0x*e0x + e0y*e0y;
  const v2df d01 = e0x*e1x + e0y*e1y;
  const v2df d11 = e1x*e1x + e1y*e1y;
  const v2df den = d00*d11 - d01*d01;
  const v2df tiny = v2splat(1e-300);
  const v2di safe = den > tiny;
  const v2df inv = v2sel(safe, 1.0/den, v2splat(0.0));
  const v2df r0 = w0x*e0x + w0y*e0y;
  const v2df r1 = w0x*e1x + w0y*e1y;
  const v2df s = (r0*d11 - d01*r1) * inv;
  const v2df t = (d00*r1 - d01*r0) * inv;
  const v2df zero = v2splat(0.0), one = v2splat(1.0);
  const v2di inside = (s >= zero) & (t >= zero) & (s + t <= one) & safe;

  /* interior projection: witness is the point itself (distance 0 in 2D) */
  v2df d01best = v2sel((d1 < d0), d1, d0);
  v2df x01best = v2sel((d1 < d0), b1x, b0x);
  v2df y01best = v2sel((d1 < d0), b1y, b0y);
  v2df dEbest = v2sel((d2 < d01best), d2, d01best);
  v2df xEbest = v2sel((d2 < d01best), b2x, x01best);
  v2df yEbest = v2sel((d2 < d01best), b2y, y01best);

  v2df bestD = v2sel(inside, v2splat(0.0), dEbest);
  v2df bestX = v2sel(inside, wx, xEbest);
  v2df bestY = v2sel(inside, wy, yEbest);
  dist2 = bestD;
  ox = bestX; oy = bestY;
  return bestD;
}

}  // namespace

namespace delta { namespace contact { namespace detection {

void coplanarParallelSolverBlock(
  const iREAL* xCoordinatesOfTriangleA,
  const iREAL* yCoordinatesOfTriangleA,
  const iREAL* zCoordinatesOfTriangleA,
  const iREAL* xCoordinatesOfTrianglesB,
  const iREAL* yCoordinatesOfTrianglesB,
  const iREAL* zCoordinatesOfTrianglesB,
  int b0,
  int lanes,
  iREAL* xPA,
  iREAL* yPA,
  iREAL* zPA,
  iREAL* xPB,
  iREAL* yPB,
  iREAL* zPB,
  bool* ok)
{
  for (int l = 0; l < simd::kSimdLanes; ++l) ok[l] = false;

  iREAL A[3][3];
  for (int i = 0; i < 3; ++i)
  {
    A[i][0] = xCoordinatesOfTriangleA[i];
    A[i][1] = yCoordinatesOfTriangleA[i];
    A[i][2] = zCoordinatesOfTriangleA[i];
  }

  iREAL BA[3], CA[3], BC[3];
  sub3(A[1], A[0], BA);
  sub3(A[2], A[0], CA);
  sub3(CA, BA, BC);
  const iREAL s2 = (dot3(BA,BA) + dot3(CA,CA) + dot3(BC,BC)) / 3.0;
  if (isDegenerateTriangle(A) || !(s2 > 0.0) || !(s2 == s2)) return;

  iREAL nA[3];
  cross3(BA, CA, nA);
  const iREAL lenA = length3(nA);
  if (!(lenA > 0.0)) return;
  for (int k = 0; k < 3; ++k) nA[k] /= lenA;

  /* 2D orthonormal basis on A's plane, shared by all lanes */
  iREAL e1[3];
  const iREAL elen = length3(BA);
  for (int k = 0; k < 3; ++k) e1[k] = BA[k] / elen;
  iREAL e2[3];
  cross3(nA, e1, e2);

  /* A's 2D vertices (A0 maps to origin) */
  iREAL ax2[3], ay2[3];
  for (int v = 0; v < 3; ++v)
  {
    iREAL d[3];
    sub3(A[v], A[0], d);
    ax2[v] = dot3(d, e1);
    ay2[v] = dot3(d, e2);
  }

  using simd::v2load;
  using simd::v2splat;
  using simd::v2dot3;
  using simd::v2sqrt;
  using simd::v2sel;
  using simd::v2true;
  using simd::v2false;

  const v2df zero = v2splat(0.0);
  const v2df huge = v2splat(1e30);
  const v2df A0x = v2splat(A[0][0]), A0y = v2splat(A[0][1]), A0z = v2splat(A[0][2]);

  /* per-lane B geometry (axis-indexed component arrays, like penalty-block) */
  const v2df B0x = v2load(xCoordinatesOfTrianglesB + b0*3);
  const v2df B0y = v2load(yCoordinatesOfTrianglesB + b0*3);
  const v2df B0z = v2load(zCoordinatesOfTrianglesB + b0*3);
  const v2df E1x = v2load(xCoordinatesOfTrianglesB + b0*3 + 1) - B0x;
  const v2df E1y = v2load(yCoordinatesOfTrianglesB + b0*3 + 1) - B0y;
  const v2df E1z = v2load(zCoordinatesOfTrianglesB + b0*3 + 1) - B0z;
  const v2df F1x = v2load(xCoordinatesOfTrianglesB + b0*3 + 2) - B0x;
  const v2df F1y = v2load(yCoordinatesOfTrianglesB + b0*3 + 2) - B0y;
  const v2df F1z = v2load(zCoordinatesOfTrianglesB + b0*3 + 2) - B0z;

  const v2df NBx = E1y*F1z - E1z*F1y;
  const v2df NBy = E1z*F1x - E1x*F1z;
  const v2df NBz = E1x*F1y - E1y*F1x;
  const v2df lenB = v2sqrt(E1x*E1x + E1y*E1y + E1z*E1z);
  const v2df lenNB = v2sqrt(NBx*NBx + NBy*NBy + NBz*NBz);
  const v2df nBx = NBx / lenNB, nBy = NBy / lenNB, nBz = NBz / lenNB;

  const v2df nAx = v2splat(nA[0]), nAy = v2splat(nA[1]), nAz = v2splat(nA[2]);
  const v2df nCx = nAy*nBz - nAz*nBy;
  const v2df nCy = nAz*nBx - nAx*nBz;
  const v2df nCz = nAx*nBy - nAy*nBx;
  const v2df parTol2 = v2splat(kParallelNormalTol * kParallelNormalTol);
  const v2di lenBok = lenB > zero;
  const v2di finiteB = (lenNB == lenNB);
  const v2di valid = lenBok & finiteB & ((nCx*nCx + nCy*nCy + nCz*nCz) <= parTol2);

  /* project B's vertices into the 2D basis (per lane) */
  const v2df e1v[3] = {v2splat(e1[0]), v2splat(e1[1]), v2splat(e1[2])};
  const v2df e2v[3] = {v2splat(e2[0]), v2splat(e2[1]), v2splat(e2[2])};
  v2df bx2[3], by2[3];
  const v2df Bvx[3] = {v2load(xCoordinatesOfTrianglesB + b0*3),
                       v2load(xCoordinatesOfTrianglesB + b0*3 + 1),
                       v2load(xCoordinatesOfTrianglesB + b0*3 + 2)};
  const v2df Bvy[3] = {v2load(yCoordinatesOfTrianglesB + b0*3),
                       v2load(yCoordinatesOfTrianglesB + b0*3 + 1),
                       v2load(yCoordinatesOfTrianglesB + b0*3 + 2)};
  const v2df Bvz[3] = {v2load(zCoordinatesOfTrianglesB + b0*3),
                       v2load(zCoordinatesOfTrianglesB + b0*3 + 1),
                       v2load(zCoordinatesOfTrianglesB + b0*3 + 2)};
  for (int v = 0; v < 3; ++v)
  {
    const v2df dv[3] = {Bvx[v] - A0x, Bvy[v] - A0y, Bvz[v] - A0z};
    bx2[v] = v2dot3(dv, e1v);
    by2[v] = v2dot3(dv, e2v);
  }

  /* branchless candidate sweep, mirroring exactFeatureSolver's tie order:
   * 9 edge-edge (A edge i outer, B edge j inner, strict <), then 6
   * vertex-face, vertex wins ties. */
  v2df bestEdge = huge;
  v2df ePax, ePay, ePbx, ePby;
  v2df bestVert = huge;
  v2df vPax, vPay, vPbx, vPby;

  for (int i = 0; i < 3; ++i)
  {
    const int i1 = (i + 1) % 3;
    const iREAL px = ax2[i], py = ay2[i];
    const iREAL ux = ax2[i1] - px, uy = ay2[i1] - py;
    const v2df auu = v2splat(ux*ux + uy*uy);
    for (int j = 0; j < 3; ++j)
    {
      const int j1 = (j + 1) % 3;
      const v2df qx = bx2[j], qy = by2[j];
      const v2df vx = bx2[j1] - qx, vy = by2[j1] - qy;
      const v2df wx = qx - px, wy = qy - py;   /* B start minus A start */
      const v2df b = ux*vx + uy*vy;
      const v2df c = vx*vx + vy*vy;
      const v2df d = ux*wx + uy*wy;
      const v2df e = vx*wx + vy*wy;
      const v2df D = auu*c - b*b;
      const v2df tinyD = v2splat(1e-300) * (auu * c);
      const v2di safe = (D > tinyD) | (D < -tinyD);
      const v2df invD = v2sel(safe, 1.0/D, zero);
      v2df t = v2sel(safe, (b*e - c*d) * invD, zero);
      v2df s = v2sel(safe, (auu*e - b*d) * invD, zero);
      /* clamped zigzag: clamp t, recompute s, clamp; one more round for
       * corner cases; every round stays feasible so the final distance is
       * always a true upper bound of the segment-pair minimum */
      t = v2clamp01(t);
      s = v2clamp01((b*t + e) / v2sel(c > zero, c, v2splat(1.0)));
      t = v2clamp01((b*s + d) / v2sel(auu > zero, auu, v2splat(1.0)));
      s = v2clamp01((b*t + e) / v2sel(c > zero, c, v2splat(1.0)));

      const v2df pax = v2splat(px) + ux*t;
      const v2df pay = v2splat(py) + uy*t;
      const v2df pbx = qx + vx*s;
      const v2df pby = qy + vy*s;
      const v2df ddx = pax - pbx, ddy = pay - pby;
      const v2df dist = ddx*ddx + ddy*ddy;
      const v2di better = dist < bestEdge;
      bestEdge = v2sel(better, dist, bestEdge);
      ePax = v2sel(better, pax, ePax);
      ePay = v2sel(better, pay, ePay);
      ePbx = v2sel(better, pbx, ePbx);
      ePby = v2sel(better, pby, ePby);
    }
  }

  /* vertex-face: B vertices onto A (triangle = A, query = B vertex) */
  for (int v = 0; v < 3; ++v)
  {
    v2df ox, oy, dist;
    v2PointTriangle2D(v2splat(ax2[0]), v2splat(ay2[0]),
                      v2splat(ax2[1]), v2splat(ay2[1]),
                      v2splat(ax2[2]), v2splat(ay2[2]),
                      bx2[v], by2[v], ox, oy, dist);
    const v2di better = dist < bestVert;
    bestVert = v2sel(better, dist, bestVert);
    vPax = v2sel(better, ox, vPax);
    vPay = v2sel(better, oy, vPay);
    vPbx = v2sel(better, bx2[v], vPbx);
    vPby = v2sel(better, by2[v], vPby);
  }
  /* vertex-face: A vertices onto B (triangle = B lanes, query = A vertex) */
  for (int v = 0; v < 3; ++v)
  {
    v2df ox, oy, dist;
    v2PointTriangle2D(bx2[0], by2[0], bx2[1], by2[1], bx2[2], by2[2],
                      v2splat(ax2[v]), v2splat(ay2[v]), ox, oy, dist);
    const v2di better = dist < bestVert;
    bestVert = v2sel(better, dist, bestVert);
    vPax = v2sel(better, v2splat(ax2[v]), vPax);
    vPay = v2sel(better, v2splat(ay2[v]), vPay);
    vPbx = v2sel(better, ox, vPbx);
    vPby = v2sel(better, oy, vPby);
  }

  /* scalar tie rule: vertex wins unless the edge is strictly closer */
  const v2di useEdge = bestVert > bestEdge;
  const v2df Pax = v2sel(useEdge, ePax, vPax);
  const v2df Pay = v2sel(useEdge, ePay, vPay);
  const v2df Pbx = v2sel(useEdge, ePbx, vPbx);
  const v2df Pby = v2sel(useEdge, ePby, vPby);

  /* lift the 2D witnesses back to the 3D planes */
  for (int l = 0; l < lanes; ++l)
  {
    if (!valid[l]) { ok[l] = false; continue; }
    ok[l] = true;
    const iREAL pax2 = Pax[l], pay2 = Pay[l];
    const iREAL pbx2 = Pbx[l], pby2 = Pby[l];
    xPA[l] = A[0][0] + e1[0]*pax2 + e2[0]*pay2;
    yPA[l] = A[0][1] + e1[1]*pax2 + e2[1]*pay2;
    zPA[l] = A[0][2] + e1[2]*pax2 + e2[2]*pay2;
    /* base point on A's plane, lifted along B's normal onto B's plane */
    const iREAL basex = A[0][0] + e1[0]*pbx2 + e2[0]*pby2;
    const iREAL basey = A[0][1] + e1[1]*pbx2 + e2[1]*pby2;
    const iREAL basez = A[0][2] + e1[2]*pbx2 + e2[2]*pby2;
    const iREAL h = (B0x[l] - basex)*nBx[l] + (B0y[l] - basey)*nBy[l]
                  + (B0z[l] - basez)*nBz[l];
    xPB[l] = basex + nBx[l]*h;
    yPB[l] = basey + nBy[l]*h;
    zPB[l] = basez + nBz[l]*h;
  }
}

} } }  // namespace delta::contact::detection

bool delta::contact::detection::coplanarParallelSolver(
  const iREAL*    xCoordinatesOfTriangleA,
  const iREAL*    yCoordinatesOfTriangleA,
  const iREAL*    zCoordinatesOfTriangleA,
  const iREAL*    xCoordinatesOfTriangleB,
  const iREAL*    yCoordinatesOfTriangleB,
  const iREAL*    zCoordinatesOfTriangleB,
  iREAL&          xPA,
  iREAL&          yPA,
  iREAL&          zPA,
  iREAL&          xPB,
  iREAL&          yPB,
  iREAL&          zPB)
{
  iREAL A[3][3], B[3][3];
  for (int i = 0; i < 3; ++i)
  {
    A[i][0] = xCoordinatesOfTriangleA[i];
    A[i][1] = yCoordinatesOfTriangleA[i];
    A[i][2] = zCoordinatesOfTriangleA[i];
    B[i][0] = xCoordinatesOfTriangleB[i];
    B[i][1] = yCoordinatesOfTriangleB[i];
    B[i][2] = zCoordinatesOfTriangleB[i];
  }

  iREAL BA[3], CA[3], ED[3], FD[3], BC[3], FG[3];
  sub3(A[1], A[0], BA);
  sub3(A[2], A[0], CA);
  sub3(B[1], B[0], ED);
  sub3(B[2], B[0], FD);
  sub3(CA, BA, BC);
  sub3(FD, ED, FG);
  const iREAL s2 = (dot3(BA,BA) + dot3(CA,CA) + dot3(BC,BC) +
                    dot3(ED,ED) + dot3(FD,FD) + dot3(FG,FG)) / 6.0;

  if (isDegenerateTriangle(A) || isDegenerateTriangle(B) || !(s2 > 0.0) ||
      !(s2 == s2))
    return false;

  iREAL nA[3], nB[3];
  cross3(BA, CA, nA);
  cross3(ED, FD, nB);
  const iREAL lenA = length3(nA);
  const iREAL lenB = length3(nB);
  if (!(lenA > 0.0) || !(lenB > 0.0)) return false;
  for (int k = 0; k < 3; ++k) { nA[k] /= lenA; nB[k] /= lenB; }
  iREAL nC[3];
  cross3(nA, nB, nC);
  if (dot3(nC, nC) > kParallelNormalTol * kParallelNormalTol) return false;

  ClosestPair res;
  parallelFaceSolver(A, B, nA, nB, res);
  xPA = res.pa[0]; yPA = res.pa[1]; zPA = res.pa[2];
  xPB = res.pb[0]; yPB = res.pb[1]; zPB = res.pb[2];
  return true;
}

bool delta::contact::detection::penaltyBoundaryAwareSolver(
  const iREAL*    xCoordinatesOfTriangleA,
  const iREAL*    yCoordinatesOfTriangleA,
  const iREAL*    zCoordinatesOfTriangleA,

  const iREAL*    xCoordinatesOfTriangleB,
  const iREAL*    yCoordinatesOfTriangleB,
  const iREAL*    zCoordinatesOfTriangleB,

  iREAL&          xPA,
  iREAL&          yPA,
  iREAL&          zPA,
  iREAL&          xPB,
  iREAL&          yPB,
  iREAL&          zPB)
{
  iREAL A[3][3], B[3][3];
  for (int i = 0; i < 3; ++i)
  {
    A[i][0] = xCoordinatesOfTriangleA[i];
    A[i][1] = yCoordinatesOfTriangleA[i];
    A[i][2] = zCoordinatesOfTriangleA[i];
    B[i][0] = xCoordinatesOfTriangleB[i];
    B[i][1] = yCoordinatesOfTriangleB[i];
    B[i][2] = zCoordinatesOfTriangleB[i];
  }

  iREAL BA[3], CA[3], ED[3], FD[3], BC[3], FG[3];
  sub3(A[1], A[0], BA);
  sub3(A[2], A[0], CA);
  sub3(B[1], B[0], ED);
  sub3(B[2], B[0], FD);
  sub3(CA, BA, BC);
  sub3(FD, ED, FG);
  const iREAL s2 = (dot3(BA,BA) + dot3(CA,CA) + dot3(BC,BC) +
                    dot3(ED,ED) + dot3(FD,FD) + dot3(FG,FG)) / 6.0;

  const bool degenerate =
      !(s2 > 0.0) || !(s2 == s2) ||
      isDegenerateTriangle(A) || isDegenerateTriangle(B);

  iREAL normalA[3] = {0,0,0}, normalB[3] = {0,0,0};
  bool parallel = false;
  bool coplanar = false;
  if (!degenerate)
  {
    iREAL nA[3], nB[3];
    cross3(BA, CA, nA);
    cross3(ED, FD, nB);
    const iREAL lenA = length3(nA);
    const iREAL lenB = length3(nB);
    if (lenA > 0.0 && lenB > 0.0)
    {
      normalA[0] = nA[0]/lenA; normalA[1] = nA[1]/lenA; normalA[2] = nA[2]/lenA;
      normalB[0] = nB[0]/lenB; normalB[1] = nB[1]/lenB; normalB[2] = nB[2]/lenB;
      iREAL nC[3];
      cross3(normalA, normalB, nC);
      parallel = dot3(nC, nC) <= kParallelNormalTol * kParallelNormalTol;
      if (parallel)
      {
        iREAL ab[3];
        sub3(B[0], A[0], ab);
        const iREAL offset = dot3(ab, normalA);
        coplanar = offset*offset <=
                   kParallelOffsetTol * kParallelOffsetTol * s2;
      }
    }
  }

  /* Use the iterative interior solve only when it certifies an interior,
   * separated solution. Degenerate, coplanar and boundary pairs go straight to
   * the exact feature solver. */
  if (!degenerate && !coplanar)
  {
    iREAL pxPA = 0.0, pyPA = 0.0, pzPA = 0.0;
    iREAL pxPB = 0.0, pyPB = 0.0, pzPB = 0.0;
    bool failed = true;
    penaltySolver(xCoordinatesOfTriangleA, yCoordinatesOfTriangleA, zCoordinatesOfTriangleA,
                  xCoordinatesOfTriangleB, yCoordinatesOfTriangleB, zCoordinatesOfTriangleB,
                  pxPA, pyPA, pzPA, pxPB, pyPB, pzPB, 0.0, failed);
    if (!failed)
    {
      const iREAL pa[3] = {pxPA, pyPA, pzPA};
      const iREAL pb[3] = {pxPB, pyPB, pzPB};
      const iREAL d[3] = {pxPA - pxPB, pyPA - pyPB, pzPA - pzPB};
      const iREAL dist2 = dot3(d, d);
      const bool nearZero =
          dist2 <= kNearZeroDistanceTol * kNearZeroDistanceTol * s2;
      const bool boundary =
          !interiorBarycentric(A[0], A[1], A[2], pa, kBoundaryBaryTol) ||
          !interiorBarycentric(B[0], B[1], B[2], pb, kBoundaryBaryTol);
      if (!nearZero && !boundary)
      {
        xPA = pxPA; yPA = pyPA; zPA = pzPA;
        xPB = pxPB; yPB = pyPB; zPB = pzPB;
        return true;
      }
    }
  }

  ClosestPair res;
  if (!degenerate && (coplanar || parallel))
    parallelFaceSolver(A, B, normalA, normalB, res);
  else
    exactFeatureSolver(A, B, res);

  xPA = res.pa[0]; yPA = res.pa[1]; zPA = res.pa[2];
  xPB = res.pb[0]; yPB = res.pb[1]; zPB = res.pb[2];
  return false;
}

std::vector<contactpoint> delta::contact::detection::penaltyBoundaryAware(
  const iREAL*    xCoordinatesOfPointsOfGeometryA,
  const iREAL*    yCoordinatesOfPointsOfGeometryA,
  const iREAL*    zCoordinatesOfPointsOfGeometryA,
  const int       numberOfTrianglesOfGeometryA,
  const iREAL     epsilonA,
  const bool      frictionA,
  const int       particleA,

  const iREAL*    xCoordinatesOfPointsOfGeometryB,
  const iREAL*    yCoordinatesOfPointsOfGeometryB,
  const iREAL*    zCoordinatesOfPointsOfGeometryB,
  const int       numberOfTrianglesOfGeometryB,
  const iREAL     epsilonB,
  const bool      frictionB,
  const int       particleB)
{
  std::vector<contactpoint> result;
  const iREAL epsilonMargin = epsilonA + epsilonB;

  for (int iA = 0; iA < numberOfTrianglesOfGeometryA * 3; iA += 3)
  {
    for (int iB = 0; iB < numberOfTrianglesOfGeometryB * 3; iB += 3)
    {
      iREAL xPA = 0.0, yPA = 0.0, zPA = 0.0;
      iREAL xPB = 0.0, yPB = 0.0, zPB = 0.0;
      penaltyBoundaryAwareSolver(
          xCoordinatesOfPointsOfGeometryA + iA,
          yCoordinatesOfPointsOfGeometryA + iA,
          zCoordinatesOfPointsOfGeometryA + iA,
          xCoordinatesOfPointsOfGeometryB + iB,
          yCoordinatesOfPointsOfGeometryB + iB,
          zCoordinatesOfPointsOfGeometryB + iB,
          xPA, yPA, zPA, xPB, yPB, zPB);

      const iREAL dx = xPB - xPA;
      const iREAL dy = yPB - yPA;
      const iREAL dz = zPB - zPA;
      const iREAL d = std::sqrt(dx*dx + dy*dy + dz*dz);

      if (d <= epsilonMargin)
      {
        contactpoint cp(xPA, yPA, zPA, epsilonA, particleA,
                        xPB, yPB, zPB, epsilonB, particleB,
                        frictionA && frictionB);
        hardenNormal(cp,
                     xCoordinatesOfPointsOfGeometryA + iA,
                     yCoordinatesOfPointsOfGeometryA + iA,
                     zCoordinatesOfPointsOfGeometryA + iA,
                     xCoordinatesOfPointsOfGeometryB + iB,
                     yCoordinatesOfPointsOfGeometryB + iB,
                     zCoordinatesOfPointsOfGeometryB + iB,
                     d);
        cp.triangleA = iA / 3;
        cp.triangleB = iB / 3;
        result.push_back(cp);
      }
    }
  }
  return result;
}
