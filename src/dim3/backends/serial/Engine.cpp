/*
 The MIT License (MIT)

 Copyright (c) 2018 Konstantinos Krestenitis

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


#include "Engine.h"

#include "core/Parallel.h"
#include "dim3/contact/detection/convexity.h"
#include "dim3/contact/detection/hardennormal.h"
#include "dim3/contact/detection/manifold.h"
#include "dim3/contact/detection/penalty_boundary_aware.h"
#include "dim3/backends/amrex/GridHierarchy.h"

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

/* Cap on materialized triangle-pair candidates for one non-convex pair. Above
 * this the streaming bf() kernel is used so a large epsilon cannot allocate an
 * ntA*ntB pair vector; bf() produces the same (triangleA, triangleB) order. */
const std::size_t kExpandedPairBudget = 65536;

/* Broad-phase reach predicate, matching isSphereOverlayInContact but taking the
 * two records directly and adding an optional skin to the sum of their halos. */
inline bool haloOverlap(
  delta::core::data::ParticleRecord& a,
  delta::core::data::ParticleRecord& b,
  iREAL extra)
{
  const iREAL reach = 0.5 * (a.getHaloDiameter() + b.getHaloDiameter()) + extra;
  if(!(reach >= 0.0)) {return false;}
  const iREAL dx = a._centre[0] - b._centre[0];
  const iREAL dy = a._centre[1] - b._centre[1];
  const iREAL dz = a._centre[2] - b._centre[2];
  return dx*dx + dy*dy + dz*dz <= reach*reach;
}

inline uint64_t mixCellHash(uint64_t x)
{
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

inline size_t hashCell(const std::array<int,3>& cell)
{
  const uint64_t h =
    (uint64_t)(uint32_t)cell[0] * 73856093ull ^
    (uint64_t)(uint32_t)cell[1] * 19349663ull ^
    (uint64_t)(uint32_t)cell[2] * 83492791ull;
  return (size_t)mixCellHash(h);
}

/* The driver's own parallel region already fills the machine; a kernel region
 * nested inside it (the detection kernels keep their own pragmas) would fork
 * again and oversubscribe. One active level makes those inner regions run with
 * a single thread. */
inline double nowSeconds()
{
  return std::chrono::duration<double>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

void limitActiveLevelsToDriverLevel()
{
#if DELTA_OMP
  static const bool once = (omp_set_max_active_levels(1), true);
  (void)once;
#endif
}

/* Reconstruct unique vertices and triangle indices from the per-triangle soup
 * stored on a ParticleRecord. Vertices are welded by exact coordinates; a
 * triangle keeps its position in the soup so the classification winding check
 * sees the mesh as stored. firstPoint[v] is an index into the coordinate arrays
 * (3*triangle + corner) of a point that welded to vertex v. */
void dedupeTriangleSoup(delta::core::data::ParticleRecord& particle,
                        std::vector<iREAL>& vertices,
                        std::vector<int>& triangles,
                        std::vector<int>* firstPoint)
{
  vertices.clear();
  triangles.clear();
  if (firstPoint != nullptr) {firstPoint->clear();}
  const int nt = particle.getNumberOfTriangles();
  if (nt <= 0) {return;}

  std::map<std::array<iREAL, 3>, int> vertexIds;
  const std::vector<iREAL>& xs = particle._xCoordinates;
  const std::vector<iREAL>& ys = particle._yCoordinates;
  const std::vector<iREAL>& zs = particle._zCoordinates;
  for (int t = 0; t < nt; ++t)
  {
    int tri[3];
    for (int k = 0; k < 3; ++k)
    {
      const int point = 3 * t + k;
      const std::array<iREAL, 3> key = {{xs[point], ys[point], zs[point]}};
      std::map<std::array<iREAL, 3>, int>::iterator it = vertexIds.find(key);
      int id;
      if (it == vertexIds.end())
      {
        id = (int)(vertices.size() / 3);
        vertexIds.insert(std::make_pair(key, id));
        vertices.push_back(key[0]);
        vertices.push_back(key[1]);
        vertices.push_back(key[2]);
        if (firstPoint != nullptr) {firstPoint->push_back(point);}
      }
      else
      {
        id = it->second;
      }
      tri[k] = id;
    }
    triangles.push_back(tri[0]);
    triangles.push_back(tri[1]);
    triangles.push_back(tri[2]);
  }
}

/* Keep only strict convex-hull vertices (corners) from the boundary vertex list
 * returned by classifyConvexMesh: points lying in the interior of a face or an
 * edge are redundant for support mapping. For a convex manifold, a vertex is a
 * corner exactly when its incident face normals span three dimensions. */
void extremeHullSoupPoints(const std::vector<iREAL>& vertices,
                           const std::vector<int>& triangles,
                           const std::vector<int>& hullVertices,
                           const std::vector<int>& firstPoint,
                           std::vector<int>& out)
{
  out.clear();
  const int nv = (int)(vertices.size() / 3);
  const int nt = (int)(triangles.size() / 3);
  if (nv <= 0 || nt <= 0) {return;}

  typedef std::array<iREAL, 3> P3;
  std::vector<std::vector<P3> > incidentNormals(nv);
  for (int t = 0; t < nt; ++t)
  {
    const P3 a = {{vertices[3 * triangles[3 * t]],
                   vertices[3 * triangles[3 * t] + 1],
                   vertices[3 * triangles[3 * t] + 2]}};
    const P3 b = {{vertices[3 * triangles[3 * t + 1]],
                   vertices[3 * triangles[3 * t + 1] + 1],
                   vertices[3 * triangles[3 * t + 1] + 2]}};
    const P3 c = {{vertices[3 * triangles[3 * t + 2]],
                   vertices[3 * triangles[3 * t + 2] + 1],
                   vertices[3 * triangles[3 * t + 2] + 2]}};
    const P3 u = {{b[0] - a[0], b[1] - a[1], b[2] - a[2]}};
    const P3 v = {{c[0] - a[0], c[1] - a[1], c[2] - a[2]}};
    P3 n = {{u[1] * v[2] - u[2] * v[1],
             u[2] * v[0] - u[0] * v[2],
             u[0] * v[1] - u[1] * v[0]}};
    const iREAL len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(len > 1e-300)) {continue;}
    for (int d = 0; d < 3; ++d) {n[d] /= len;}
    for (int k = 0; k < 3; ++k)
    {
      std::vector<P3>& list = incidentNormals[triangles[3 * t + k]];
      bool duplicate = false;
      for (std::size_t i = 0; i < list.size(); ++i)
      {
        const iREAL dot = list[i][0] * n[0] + list[i][1] * n[1] + list[i][2] * n[2];
        if (dot > 1.0 - 1e-9) {duplicate = true; break;}
      }
      if (!duplicate) {list.push_back(n);}
    }
  }

  for (std::size_t hi = 0; hi < hullVertices.size(); ++hi)
  {
    const int v = hullVertices[hi];
    if (v < 0 || v >= nv) {continue;}
    const std::vector<P3>& ns = incidentNormals[v];
    if (ns.size() < 3) {continue;}
    bool rank3 = false;
    for (std::size_t i = 0; i < ns.size() && !rank3; ++i)
      for (std::size_t j = i + 1; j < ns.size() && !rank3; ++j)
      {
        const P3 cross = {{ns[i][1] * ns[j][2] - ns[i][2] * ns[j][1],
                           ns[i][2] * ns[j][0] - ns[i][0] * ns[j][2],
                           ns[i][0] * ns[j][1] - ns[i][1] * ns[j][0]}};
        const iREAL area = cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2];
        if (!(area > 1e-18)) {continue;}
        for (std::size_t k = 0; k < ns.size(); ++k)
        {
          const iREAL triple = cross[0] * ns[k][0] + cross[1] * ns[k][1] + cross[2] * ns[k][2];
          if (std::fabs(triple) > 1e-9) {rank3 = true; break;}
        }
      }
    if (rank3 && v < (int)firstPoint.size()) {out.push_back(firstPoint[v]);}
  }
  if (out.empty())
  {
    /* Degenerate fallback: keep every welded boundary vertex so the support set
     * stays non-empty for a mesh classified convex. */
    for (std::size_t i = 0; i < hullVertices.size(); ++i)
    {
      const int v = hullVertices[i];
      if (v >= 0 && v < (int)firstPoint.size()) {out.push_back(firstPoint[v]);}
    }
  }
}

inline unsigned long long hashCoordinates(const std::vector<iREAL>& x,
                                          const std::vector<iREAL>& y,
                                          const std::vector<iREAL>& z)
{
  unsigned long long h = 14695981039346656037ull;
  const std::vector<iREAL>* arrays[3] = {&x, &y, &z};
  for (int a = 0; a < 3; ++a)
  {
    const std::vector<iREAL>& values = *arrays[a];
    h = (h ^ (unsigned long long)values.size()) * 1099511628211ull;
    for (std::size_t k = 0; k < values.size(); ++k)
    {
      unsigned long long bits = 0;
      std::memcpy(&bits, &values[k], sizeof(bits));
      h = (h ^ bits) * 1099511628211ull;
    }
  }
  return h;
}

/* A few ulps outward: the pad only has to cover the roundoff of subtracting or
 * adding the query margin, so scaling it by the endpoint coordinate keeps it
 * tight at large coordinates instead of adding a fixed relative slack. */
inline void padAabbOutward(delta::contact::detection::BvhAabb& box, int ulps)
{
  const iREAL negInf = -std::numeric_limits<iREAL>::infinity();
  const iREAL posInf = std::numeric_limits<iREAL>::infinity();
  for (int d = 0; d < 3; ++d)
  {
    for (int u = 0; u < ulps; ++u)
    {
      box.lo[d] = std::nextafter(box.lo[d], negInf);
      box.hi[d] = std::nextafter(box.hi[d], posInf);
    }
  }
}

inline delta::contact::detection::BvhAabb meshBounds(
  delta::core::data::ParticleRecord& particle)
{
  delta::contact::detection::BvhAabb box;
  const int count = 3 * particle.getNumberOfTriangles();
  if (count <= 0)
  {
    for (int d = 0; d < 3; ++d) {box.lo[d] = box.hi[d] = particle._centre[d];}
    return box;
  }
  box.lo[0] = box.hi[0] = particle._xCoordinates[0];
  box.lo[1] = box.hi[1] = particle._yCoordinates[0];
  box.lo[2] = box.hi[2] = particle._zCoordinates[0];
  for (int i = 1; i < count; ++i)
  {
    const iREAL x = particle._xCoordinates[i];
    const iREAL y = particle._yCoordinates[i];
    const iREAL z = particle._zCoordinates[i];
    if (x < box.lo[0]) box.lo[0] = x;
    if (x > box.hi[0]) box.hi[0] = x;
    if (y < box.lo[1]) box.lo[1] = y;
    if (y > box.hi[1]) box.hi[1] = y;
    if (z < box.lo[2]) box.lo[2] = z;
    if (z > box.hi[2]) box.hi[2] = z;
  }
  return box;
}

/* True when the minimum distance between two AABBs is strictly larger than
 * margin, with a few ulps of outward slack on the boxes. */
inline bool aabbsSeparatedBeyond(delta::contact::detection::BvhAabb a,
                                 delta::contact::detection::BvhAabb b,
                                 iREAL margin)
{
  padAabbOutward(a, 2);
  padAabbOutward(b, 2);
  if (!(margin >= 0.0)) {margin = 0.0;}
  const iREAL pad = 4.0 * std::numeric_limits<iREAL>::epsilon() *
                    std::max<iREAL>(1.0, margin);
  const iREAL effective = margin + pad;
  iREAL gap2 = 0.0;
  for (int d = 0; d < 3; ++d)
  {
    iREAL gap = 0.0;
    if (a.lo[d] > b.hi[d]) {gap = a.lo[d] - b.hi[d];}
    else if (b.lo[d] > a.hi[d]) {gap = b.lo[d] - a.hi[d];}
    gap2 += gap * gap;
  }
  return gap2 > effective * effective;
}

inline delta::contact::detection::BvhAabb expandedTriangleAabb(
  const delta::core::data::ParticleRecord& particle, int triangle, iREAL margin)
{
  delta::contact::detection::BvhAabb box;
  const int base = 3 * triangle;
  for (int d = 0; d < 3; ++d)
    box.lo[d] = box.hi[d] = d == 0 ? particle._xCoordinates[base]
                               : (d == 1 ? particle._yCoordinates[base]
                                         : particle._zCoordinates[base]);
  for (int k = 1; k < 3; ++k)
  {
    const iREAL x = particle._xCoordinates[base + k];
    const iREAL y = particle._yCoordinates[base + k];
    const iREAL z = particle._zCoordinates[base + k];
    if (x < box.lo[0]) box.lo[0] = x;
    if (x > box.hi[0]) box.hi[0] = x;
    if (y < box.lo[1]) box.lo[1] = y;
    if (y > box.hi[1]) box.hi[1] = y;
    if (z < box.lo[2]) box.lo[2] = z;
    if (z > box.hi[2]) box.hi[2] = z;
  }
  for (int d = 0; d < 3; ++d)
  {
    box.lo[d] -= margin;
    box.hi[d] += margin;
  }
  padAabbOutward(box, 2);
  return box;
}

void remapFilteredTriangleIndices(
  std::vector<delta::contact::contactpoint>& contacts,
  const std::vector<int>& mapA,
  const std::vector<int>& mapB);

/* Sphere against a mesh, optionally restricted to the obstacle triangles whose
 * AABB overlaps the sphere's expanded AABB. The filtered arrays are passed to
 * the existing sphereWithBarrierAB/BA kernels in ascending triangle order, so
 * the contacts are exactly those of the full-mesh scan. */
std::vector<delta::contact::contactpoint> sphereMeshContacts(
  delta::core::data::ParticleRecord& sphere,
  delta::core::data::ParticleRecord& mesh,
  bool sphereIsA,
  const delta::contact::detection::ObstacleBvh* obstacleBvh,
  int meshId)
{
  std::vector<delta::contact::contactpoint> empty;
  const int numTriangles = mesh.getNumberOfTriangles();
  if (numTriangles <= 0) {return empty;}

  const iREAL* mx = mesh._xCoordinates.data();
  const iREAL* my = mesh._yCoordinates.data();
  const iREAL* mz = mesh._zCoordinates.data();
  int count = numTriangles;
  std::vector<iREAL> fx, fy, fz;
  std::vector<int> filteredToOriginal;

  if (obstacleBvh != nullptr && meshId >= 0 && !obstacleBvh->empty())
  {
    const iREAL radius = sphere.getDiameter() * 0.5;
    const iREAL epsTotal = sphere.getEpsilon() + mesh.getEpsilon();
    iREAL queryRadius = radius + epsTotal;
    if (!(queryRadius >= 0.0)) {queryRadius = 0.0;}
    const iREAL centre[3] = {sphere._centre[0], sphere._centre[1], sphere._centre[2]};

    delta::contact::detection::BvhAabb queryBox =
      delta::contact::detection::bvhSphereAabb(centre, queryRadius);
    padAabbOutward(queryBox, 2);

    std::vector<int> hits;
    obstacleBvh->queryAabb(queryBox, hits);
    std::vector<int> local;
    local.reserve(hits.size());
    for (std::size_t i = 0; i < hits.size(); ++i)
    {
      if (obstacleBvh->meshOf(hits[i]) != meshId) {continue;}
      const int t = obstacleBvh->localTriangleOf(hits[i]);
      if (t >= 0 && t < numTriangles) {local.push_back(t);}
    }
    if (local.empty()) {return empty;}
    std::sort(local.begin(), local.end());
    local.erase(std::unique(local.begin(), local.end()), local.end());

    filteredToOriginal = local;
    fx.reserve(3 * local.size());
    fy.reserve(3 * local.size());
    fz.reserve(3 * local.size());
    for (std::size_t i = 0; i < local.size(); ++i)
    {
      const int base = 3 * local[i];
      for (int k = 0; k < 3; ++k)
      {
        fx.push_back(mesh._xCoordinates[base + k]);
        fy.push_back(mesh._yCoordinates[base + k]);
        fz.push_back(mesh._zCoordinates[base + k]);
      }
    }
    mx = fx.data();
    my = fy.data();
    mz = fz.data();
    count = (int)local.size();
  }

  std::vector<delta::contact::contactpoint> result;
  if (sphereIsA)
  {
    result = delta::contact::detection::sphereWithBarrierAB(
      sphere._centre[0], sphere._centre[1], sphere._centre[2],
      sphere.getDiameter(), sphere.getEpsilon(),
      sphere.getIsFriction(), sphere.getGlobalParticleID(),
      mx, my, mz, count,
      mesh.getEpsilon(), mesh.getIsFriction(), mesh.getGlobalParticleID());
    if (!filteredToOriginal.empty())
    {
      const std::vector<int> emptyMap;
      remapFilteredTriangleIndices(result, emptyMap, filteredToOriginal);
    }
  }
  else
  {
    result = delta::contact::detection::sphereWithBarrierBA(
      sphere._centre[0], sphere._centre[1], sphere._centre[2],
      sphere.getDiameter(), sphere.getEpsilon(),
      sphere.getIsFriction(), sphere.getGlobalParticleID(),
      mx, my, mz, count,
      mesh.getEpsilon(), mesh.getIsFriction(), mesh.getGlobalParticleID());
    if (!filteredToOriginal.empty())
    {
      const std::vector<int> emptyMap;
      remapFilteredTriangleIndices(result, filteredToOriginal, emptyMap);
    }
  }
  return result;
}

/* Rewrite triangle-derived contact metadata from compacted filtered-kernel
 * indices back to the original full-mesh triangle indices. Only triangleA/B
 * and a Face featureIndex that mirrors the triangle index are remapped;
 * vertex/edge feature indexes are local to the triangle and stay unchanged. */
void remapFilteredTriangleIndices(
  std::vector<delta::contact::contactpoint>& contacts,
  const std::vector<int>& mapA,
  const std::vector<int>& mapB)
{
  for (std::size_t i = 0; i < contacts.size(); ++i)
  {
    delta::contact::contactpoint& cp = contacts[i];
    if (!mapA.empty() && cp.triangleA >= 0 &&
        cp.triangleA < (int)mapA.size())
    {
      const int local = cp.triangleA;
      if (cp.featureTypeA == delta::contact::ContactFeatureFace &&
          cp.featureIndexA == local)
        cp.featureIndexA = mapA[local];
      cp.triangleA = mapA[local];
    }
    if (!mapB.empty() && cp.triangleB >= 0 &&
        cp.triangleB < (int)mapB.size())
    {
      const int local = cp.triangleB;
      if (cp.featureTypeB == delta::contact::ContactFeatureFace &&
          cp.featureIndexB == local)
        cp.featureIndexB = mapB[local];
      cp.triangleB = mapB[local];
    }
  }
}

/* Filter an obstacle mesh's triangles to those whose AABB overlaps the other
 * body's mesh AABB expanded by the contact margin. Keeps ascending local
 * triangle order, matching sphereMeshContacts and the full-scan kernel order.
 * `original` maps each compacted local triangle index back to the full mesh. */
struct FilteredTriangles
{
  std::vector<iREAL> x, y, z;
  std::vector<int> original;
  int count = 0;
};

void filterObstacleTriangles(
  delta::core::data::ParticleRecord& obstacle,
  delta::core::data::ParticleRecord& other,
  const delta::contact::detection::ObstacleBvh& bvh,
  int meshId,
  iREAL epsTotal,
  FilteredTriangles& out)
{
  out.x.clear(); out.y.clear(); out.z.clear(); out.original.clear();
  out.count = 0;
  const int numTriangles = obstacle.getNumberOfTriangles();
  if (meshId < 0 || numTriangles <= 0 || bvh.empty()) {
    out.x = obstacle._xCoordinates;
    out.y = obstacle._yCoordinates;
    out.z = obstacle._zCoordinates;
    out.original.resize(numTriangles);
    for (int t = 0; t < numTriangles; ++t) out.original[t] = t;
    out.count = numTriangles;
    return;
  }
  delta::contact::detection::BvhAabb box = meshBounds(other);
  const iREAL pad = (epsTotal > 0.0) ? epsTotal : 0.0;
  for (int d = 0; d < 3; ++d) { box.lo[d] -= pad; box.hi[d] += pad; }
  padAabbOutward(box, 2);
  std::vector<int> hits;
  bvh.queryAabb(box, hits);
  std::vector<int> local;
  local.reserve(hits.size());
  for (std::size_t i = 0; i < hits.size(); ++i) {
    if (bvh.meshOf(hits[i]) != meshId) {continue;}
    const int t = bvh.localTriangleOf(hits[i]);
    if (t >= 0 && t < numTriangles) {local.push_back(t);}
  }
  if (local.empty()) {return;}
  std::sort(local.begin(), local.end());
  local.erase(std::unique(local.begin(), local.end()), local.end());
  out.original = local;
  out.x.reserve(3 * local.size());
  out.y.reserve(3 * local.size());
  out.z.reserve(3 * local.size());
  for (std::size_t i = 0; i < local.size(); ++i) {
    const int base = 3 * local[i];
    for (int k = 0; k < 3; ++k) {
      out.x.push_back(obstacle._xCoordinates[base + k]);
      out.y.push_back(obstacle._yCoordinates[base + k]);
      out.z.push_back(obstacle._zCoordinates[base + k]);
    }
  }
  out.count = static_cast<int>(local.size());
}

}  // namespace

	delta::core::Engine::Engine()
{
  _gridMode          = (int)delta::core::data::Meta::GridBinned;
  _overlapCheck      = false;
  _resolveContacts   = false;
  _maxForceMagnitude = 0.0;
	_gravity           = {0.0, 0.0, 0.0};
  _broadphaseRebuildCount = 0;
  _obstacleBvhReady = false;
  _obstacleBvhParticleCount = 0;
  _obstacleBvhObstacleCount = 0;
  _obstacleBvhTriangleCount = 0;
  _obstacleMetaHash = 0;
  _configuredDt = 0.0;
}

delta::core::Engine::Engine(
	delta::world::World	world,
	delta::core::data::Meta::Simulation	meta)
{
  _gridMode         = (int)meta.gridMode;
  _overlapCheck		= meta.overlapPreCheck;
  _collisionModel	= meta.modelScheme;
  _plot				= meta.plotScheme;
  // Same source as the AMReX backend and the explicit-boundary constructor:
  // the scenario meta decides whether gravity is on and its direction.
  _gravity			= {0.0, 0.0, 0.0};
  if(meta.gravity) {_gravity = meta.gravityVector;}
  (void)world;
  _resolveContacts	= meta.resolveContacts;
  _maxForceMagnitude = 0.0;
  _broadphaseRebuildCount = 0;
  _obstacleBvhReady = false;
  _obstacleBvhParticleCount = 0;
  _obstacleBvhObstacleCount = 0;
  _obstacleBvhTriangleCount = 0;
  _obstacleMetaHash = 0;
  _configuredDt = meta.dt;
  _boundary			= world.getBoundary();
  _data				= delta::core::data::Structure(world.getObjects());
  _state			= delta::core::State(_data, meta);
}

delta::core::Engine::Engine(
	std::vector<delta::world::structure::Object>    	particles,
	std::array<iREAL, 6>								boundary,
	delta::core::data::Meta::Simulation					meta)
{
  _gridMode         = (int)meta.gridMode;
  _overlapCheck     = meta.overlapPreCheck;
  _collisionModel   = meta.modelScheme;
  _plot             = meta.plotScheme;
  // Gravity vector comes from the scenario meta (the mbfcp GRAVITY block for
  // the hopper); zero vector when gravity is switched off.
  _gravity          = {0.0, 0.0, 0.0};
  if(meta.gravity) {_gravity = meta.gravityVector;}
  _resolveContacts  = meta.resolveContacts;
  _maxForceMagnitude = 0.0;
  _broadphaseRebuildCount = 0;
  _obstacleBvhReady = false;
  _obstacleBvhParticleCount = 0;
  _obstacleBvhObstacleCount = 0;
  _obstacleBvhTriangleCount = 0;
  _obstacleMetaHash = 0;
  _configuredDt     = meta.dt;
  _boundary         = boundary;

  if(meta.maxPrescribedRefinement > 0.0) {
    _data = delta::core::data::Structure(
			particles,
			meta.maxPrescribedRefinement,
			true
			);
  } else {
    _data = delta::core::data::Structure(particles);
  }

  // _data must exist before State reads its particle/triangle counts.
  _state            = delta::core::State(_data, meta);
}

delta::core::Engine::~Engine()
{

}

const delta::core::parallel::GridHierarchy*
delta::core::Engine::gridHierarchy() const
{
  return _gridHierarchy.get();
}

void delta::core::Engine::iterate()
{
  /* Start from the configured step; deriveForces() applies the contact-law
   * stability cap for the active pairs before integrating. */
  if(_configuredDt > 0.0) {_state.setStepSize(_configuredDt);}
  delta::core::Engine::plot("../output/");
  double t0 = nowSeconds();
  if(_resolveContacts)
  {
	delta::core::Engine::contactDetection();
  }
  double tMid = nowSeconds();
  if(_resolveContacts)
  {
	delta::core::Engine::deriveForces();
  }
  double t1 = nowSeconds();
  delta::core::Engine::updatePosition();
  double t2 = nowSeconds();
  _state.update();
  double t3 = nowSeconds();
  _sectionTimes.forces += t1 - tMid;
  _sectionTimes.position += t2 - t1;
  _sectionTimes.state += t3 - t2;
}

namespace {
delta::core::data::Meta::CollisionPartner makePartnerSnapshot(
    delta::core::data::ParticleRecord& p, int localIndex)
{
  delta::core::data::Meta::CollisionPartner c;
  c.globalParticleID = p.getGlobalParticleID();
  c.localParticleIndex = localIndex;
  c.mass = p.getMass();
  c.centreOfMass = p._centreOfMass;
  c.refCentreOfMass = p._refCentreOfMass;
  c.linearVelocity = p._linearVelocity;
  c.angularVelocity = p._angularVelocity;
  c.refAngularVelocity = p._refAngularVelocity;
  c.orientation = p._orientation;
  c.inverse = p.getInverse();
  c.material = int(p.getMaterial());
  return c;
}
}  // namespace

void delta::core::Engine::addCollision(
	std::vector<delta::contact::contactpoint>& 		newContactPoints,
	delta::core::data::ParticleRecord&				particleA,
	delta::core::data::ParticleRecord&          	particleB,
	bool sphere
) {

  const int localA = static_cast<int>(&particleA - _data.getAll().data());
  const int localB = static_cast<int>(&particleB - _data.getAll().data());
  if (localA < 0 || localB < 0 ||
      localA >= (int)_collisionsOfNextTraversal.size() ||
      localB >= (int)_collisionsOfNextTraversal.size())
  {
    newContactPoints.clear();
    return;
  }
  const int idA = particleA.getGlobalParticleID();
  const int idB = particleB.getGlobalParticleID();

  Collisions* dataSetA = nullptr;
  Collisions* dataSetB = nullptr;
  for (std::vector<delta::core::data::Meta::Collisions>::iterator p =
         _collisionsOfNextTraversal[localA].begin();
       p != _collisionsOfNextTraversal[localA].end(); p++)
  {
    if (p->_partner.globalParticleID == idB &&
        p->_partner.localParticleIndex == localB) { dataSetA = &(*p); }
  }
  for (std::vector<delta::core::data::Meta::Collisions>::iterator p =
         _collisionsOfNextTraversal[localB].begin();
       p != _collisionsOfNextTraversal[localB].end(); p++)
  {
    if (p->_partner.globalParticleID == idA &&
        p->_partner.localParticleIndex == localA) { dataSetB = &(*p); }
  }

  if((dataSetA!=nullptr && dataSetB!=nullptr)) {
	newContactPoints.clear();
	return;
  }
  //END

  /* Create each missing endpoint entry independently. Matching by both global
   * ID and local index means partners with duplicate global IDs stay distinct;
   * handling the two sides separately avoids a null pointer when one side was
   * already staged earlier in the candidate replay. */
  const bool needA = (dataSetA == nullptr);
  const bool needB = (dataSetB == nullptr);
  if(needA)
  {
	delta::core::data::Meta::Collisions collisionA;
	collisionA._partner = makePartnerSnapshot(particleB, localB);
	_collisionsOfNextTraversal[localA].push_back(collisionA);
  }
  if(needB)
  {
	delta::core::data::Meta::Collisions collisionB;
	collisionB._partner = makePartnerSnapshot(particleA, localA);
	_collisionsOfNextTraversal[localB].push_back(collisionB);
  }
  if(needA) {dataSetA = &(_collisionsOfNextTraversal[localA].back());}
  if(needB) {dataSetB = &(_collisionsOfNextTraversal[localB].back());}

  /*
   * Problem here was:
   * Although all normals were pointing to opposite direction for each particle due to how we loop particles
   * A. at each vertex or grid initial contact direction is interchangeable depending on what is A and B
   * B. we always want to have the normal for particles to the position update direction (inner-direction)
   * C. we always want to ensure that normal of particle point away from obstacle
   * D. we don't care about normal of obstacle.
   */

  /* Serial replay is already the only place new contacts are merged, so the
   * persistent history is matched here in deterministic candidate order. */
  _contactCache.preparePair(localA, localB, particleA, particleB,
                            newContactPoints, _state.getStepSize());

  dataSetA->_contactPoints.insert(dataSetA->_contactPoints.end(), newContactPoints.begin(), newContactPoints.end());

  for (std::vector<delta::contact::contactpoint>::iterator p = newContactPoints.begin(); p != newContactPoints.end(); p++)
  {
	//invert normal for particle B
	p->normal[0] = -1.0 * p->normal[0];
	p->normal[1] = -1.0 * p->normal[1];
	p->normal[2] = -1.0 * p->normal[2];
	p->persistent.canonicalSign = -p->persistent.canonicalSign;
  }

  dataSetB->_contactPoints.insert(dataSetB->_contactPoints.end(), newContactPoints.begin(), newContactPoints.end());
}

delta::core::State delta::core::Engine::getState()
{
  return _state;
}

const std::vector<std::vector<delta::core::data::Meta::Collisions> >&
delta::core::Engine::getActiveCollisions() const
{
  return _activeCollisions;
}

void delta::core::Engine::clearContactCache()
{
  _contactCache.clear();
}

std::size_t delta::core::Engine::getContactCacheSize() const
{
  return _contactCache.size();
}

const delta::contact::ContactCache& delta::core::Engine::getContactCache() const
{
  return _contactCache;
}

int delta::core::Engine::getNumberOfCollisions()
{
  int count = 0;
  for (std::size_t i = 0; i < _activeCollisions.size(); ++i)
    if (!_activeCollisions[i].empty()) ++count;
  return count;
}

void delta::core::Engine::prepareConvexCache()
{
  const int n = _data.getNumberOfParticles();
  if ((int)_convexCache.size() != n)
  {
    _convexCache.clear();
    _convexCache.resize(n);
  }

  for (int i = 0; i < n; ++i)
  {
    ConvexMeshCache& cache = _convexCache[i];
    delta::core::data::ParticleRecord& particle = _data.getParticle(i);
    const int nt = particle.getIsMesh() ? particle.getNumberOfTriangles() : 0;
    if (nt <= 0)
    {
      /* Not a mesh (or an empty soup): leave the entry unprepared so a mesh
       * that appears later is classified instead of reusing stale state. */
      const bool hadState = cache.prepared || cache.hasSnapshot || cache.bvhValid ||
                            !cache.body.vertices.empty() || !cache.bvh.empty();
      if (hadState) {cache = ConvexMeshCache();}
      continue;
    }

    const unsigned long long refHash = hashCoordinates(
      particle._refxCoordinates, particle._refyCoordinates, particle._refzCoordinates);
    const unsigned long long worldHash = hashCoordinates(
      particle._xCoordinates, particle._yCoordinates, particle._zCoordinates);

    bool poseSame = cache.hasSnapshot && cache.numTriangles == nt;
    if (poseSame)
    {
      for (int d = 0; d < 3; ++d)
        if (cache.snapCentre[d] != particle._centre[d] ||
            cache.snapCentreOfMass[d] != particle._centreOfMass[d])
          poseSame = false;
      for (int k = 0; k < 9; ++k)
        if (cache.snapOrientation[k] != particle._orientation[k])
          poseSame = false;
    }

    /* Classification depends on the local mesh shape. Direct edits of the world
     * vertex arrays at an unchanged pose also invalidate it; edits through the
     * reference arrays invalidate it at any pose. */
    const bool geometryEdited = cache.prepared &&
      (cache.refGeometryHash != refHash ||
       (poseSame && cache.worldGeometryHash != worldHash));
    const bool reclassify = !cache.prepared || cache.numTriangles != nt || geometryEdited;

    if (reclassify)
    {
      std::vector<iREAL> vertices;
      std::vector<int> triangles;
      std::vector<int> firstPoint;
      dedupeTriangleSoup(particle, vertices, triangles, &firstPoint);
      const delta::contact::detection::ConvexMeshInfo info =
        delta::contact::detection::classifyConvexMesh(vertices, triangles);
      cache.convex = info.convex && !info.degenerate && !info.hullVertices.empty();
      cache.prepared = true;
      cache.numTriangles = nt;
      cache.refGeometryHash = refHash;
      cache.hullSoupPoints.clear();
      if (cache.convex)
      {
        extremeHullSoupPoints(vertices, triangles, info.hullVertices, firstPoint,
                              cache.hullSoupPoints);
        if (cache.hullSoupPoints.empty()) {cache.convex = false;}
      }
    }

    const bool changed = reclassify || !poseSame ||
                         cache.worldGeometryHash != worldHash;
    if (changed)
    {
      /* Support set is the strict convex-hull vertex points, one per corner;
       * duplicates, interior points and coplanar face/edge points are dropped.
       * The narrowphase centroid (meanVertex) is therefore the hull-vertex
       * centroid. The full triangle soup stays only in the TriBvh tree below. */
      cache.body = delta::contact::detection::ConvexBody();
      if (cache.convex)
      {
        cache.body.vertices.reserve(cache.hullSoupPoints.size());
        for (std::size_t h = 0; h < cache.hullSoupPoints.size(); ++h)
        {
          const int point = cache.hullSoupPoints[h];
          cache.body.vertices.push_back({{particle._xCoordinates[point],
                                          particle._yCoordinates[point],
                                          particle._zCoordinates[point]}});
        }
      }
      /* TriBvh is built lazily before the parallel pass only for pairs that
       * actually take the non-convex/mixed path. */
      cache.bvh.clear();
      cache.bvhValid = false;
      cache.numTriangles = nt;
      cache.snapCentre = particle._centre;
      cache.snapCentreOfMass = particle._centreOfMass;
      cache.snapOrientation = particle._orientation;
      cache.worldGeometryHash = worldHash;
      cache.hasSnapshot = true;
    }
  }
}

void delta::core::Engine::ensureConvexBvh(
  int index, delta::core::data::ParticleRecord& particle)
{
  if (index < 0 || index >= (int)_convexCache.size()) {return;}
  ConvexMeshCache& cache = _convexCache[index];
  if (cache.bvhValid) {return;}
  const int nt = particle.getIsMesh() ? particle.getNumberOfTriangles() : 0;
  if (nt <= 0)
  {
    cache.bvh.clear();
    cache.bvhValid = false;
    return;
  }
  cache.bvh.build(particle._xCoordinates.data(), particle._yCoordinates.data(),
                  particle._zCoordinates.data(), nt);
  cache.bvhValid = true;
}

void delta::core::Engine::invalidateObstacleBvh()
{
  _obstacleBvhReady = false;
  _obstacleBvh.clear();
  _obstacleMeshOfParticle.clear();
  _obstacleBvhParticleCount = 0;
  _obstacleBvhObstacleCount = 0;
  _obstacleBvhTriangleCount = 0;
  _obstacleMetaHash = 0;
}

void delta::core::Engine::ensureObstacleBvh()
{
  const int n = _data.getNumberOfParticles();

  /* Cheap snapshot: obstacle set, triangle counts and obstacle metadata
   * (centre/centreOfMass/id). Per-vertex geometry is static during normal
   * steps, so it is not re-hashed here; call invalidateObstacleBvh() after
   * mutating obstacle vertices in place. A moved obstacle (centre edit), a
   * changed obstacle set or a changed triangle count triggers a rebuild. */
  int obstacleMeshes = 0;
  unsigned long long triangleCount = 0;
  unsigned long long metaHash = 14695981039346656037ull;
  for (int i = 0; i < n; ++i)
  {
    delta::core::data::ParticleRecord& particle = _data.getParticle(i);
    if (!particle.getIsObstacle() || !particle.getIsMesh()) {continue;}
    const int nt = particle.getNumberOfTriangles();
    if (nt <= 0) {continue;}
    obstacleMeshes++;
    triangleCount += (unsigned long long)nt;
    const iREAL fields[6] = {
      (iREAL)particle.getGlobalParticleID(), (iREAL)nt,
      particle._centre[0], particle._centre[1], particle._centre[2],
      particle._centreOfMass[0] + particle._centreOfMass[1] +
        particle._centreOfMass[2]
    };
    for (int k = 0; k < 6; ++k)
    {
      unsigned long long bits = 0;
      std::memcpy(&bits, &fields[k], sizeof(bits));
      metaHash = (metaHash ^ bits) * 1099511628211ull;
    }
  }

  if (_obstacleBvhReady && _obstacleBvhParticleCount == n &&
      _obstacleBvhObstacleCount == obstacleMeshes &&
      _obstacleBvhTriangleCount == triangleCount &&
      _obstacleMetaHash == metaHash) {return;}

  _obstacleBvh.clear();
  _obstacleMeshOfParticle.assign(n, -1);
  for (int i = 0; i < n; ++i)
  {
    delta::core::data::ParticleRecord& particle = _data.getParticle(i);
    if (!particle.getIsObstacle() || !particle.getIsMesh()) {continue;}
    const int nt = particle.getNumberOfTriangles();
    if (nt <= 0) {continue;}
    const int meshId = _obstacleBvh.addMesh(
      particle._xCoordinates.data(), particle._yCoordinates.data(),
      particle._zCoordinates.data(), nt);
    _obstacleMeshOfParticle[i] = meshId;
  }
  _obstacleBvh.build();
  _obstacleBvhReady = true;
  _obstacleBvhParticleCount = n;
  _obstacleBvhObstacleCount = obstacleMeshes;
  _obstacleBvhTriangleCount = triangleCount;
  _obstacleMetaHash = metaHash;
}

void delta::core::Engine::evaluateCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  limitActiveLevelsToDriverLevel();

  {
    const int n = _data.getNumberOfParticles();
    if ((int)_activeCollisions.size() != n) _activeCollisions.resize(n);
    if ((int)_collisionsOfNextTraversal.size() != n) _collisionsOfNextTraversal.resize(n);
    for (int i = 0; i < n; ++i) _collisionsOfNextTraversal[i].clear();
  }

  /* The pair loop runs in parallel, but the region touches nothing shared: one
   * slot per candidate holds that pair's result, and the serial pass at the end
   * replays the slots in candidate order through addCollision(). The map, the
   * per-particle lists and the contact order are therefore the serial ones,
   * whatever the thread count. */
  const unsigned numberOfCandidates = candidates.size();
  std::vector<ResolvedCandidate>& resolved = _resolvedCandidates;
  resolved.resize(numberOfCandidates);
  for (unsigned p = 0; p < numberOfCandidates; ++p)
  {
    resolved[p].evaluated = false;
    resolved[p].unsupportedModel = false;
    resolved[p].triangleComparisons = 0;
    resolved[p].contactPoints.clear();
  }

  /* Cache whole-body mesh AABBs once per pass for whole-body separation skips. */
  const int totalParticles = _data.getNumberOfParticles();
  std::vector<delta::contact::detection::BvhAabb> stepMeshBounds(totalParticles);
  std::vector<unsigned char> stepMeshBoundsValid(totalParticles, 0);
  for (int i = 0; i < totalParticles; ++i)
  {
    delta::core::data::ParticleRecord& p = _data.getParticle(i);
    if (p.getIsMesh() && p.getNumberOfTriangles() > 0)
    {
      stepMeshBounds[i] = meshBounds(p);
      stepMeshBoundsValid[i] = 1;
    }
  }

  /* Obstacle BVH depends only on obstacle meshes existing, not on the solver;
   * every model can then query it lazily for candidate obstacle triangles. */
  {
    const int n = _data.getNumberOfParticles();
    bool hasObstacleMesh = false;
    for (int i = 0; i < n; ++i)
    {
      delta::core::data::ParticleRecord& r = _data.getParticle(i);
      if (r.getIsObstacle() && r.getIsMesh() && r.getNumberOfTriangles() > 0)
      {
        hasObstacleMesh = true;
        break;
      }
    }
    if (hasObstacleMesh) {ensureObstacleBvh();}
  }
  if (_collisionModel == CollisionModel::Convex)
  {
    prepareConvexCache();
    /* Build the triangle trees lazily and only for mesh-mesh candidate pairs
     * that cannot use the convex-convex GJK/EPA body path. */
    for (unsigned p = 0; p < numberOfCandidates; ++p)
    {
      delta::core::data::ParticleRecord& a = _data.getParticle(candidates[p].first);
      delta::core::data::ParticleRecord& b = _data.getParticle(candidates[p].second);
      const bool aMesh = a.getIsMesh() && a.getNumberOfTriangles() > 0;
      const bool bMesh = b.getIsMesh() && b.getNumberOfTriangles() > 0;
      if (!(aMesh && bMesh)) {continue;}
      const int indexA = candidates[p].first;
      const int indexB = candidates[p].second;
      if (indexA < 0 || indexA >= (int)_convexCache.size() ||
          indexB < 0 || indexB >= (int)_convexCache.size()) {continue;}
      const ConvexMeshCache& cacheA = _convexCache[indexA];
      const ConvexMeshCache& cacheB = _convexCache[indexB];
      const bool convexPair = cacheA.convex && cacheB.convex &&
        !cacheA.body.vertices.empty() && !cacheB.body.vertices.empty();
      if (!convexPair)
      {
        ensureConvexBvh(indexA, a);
        ensureConvexBvh(indexB, b);
      }
    }
  }

  DELTA_OMP_PARALLEL_FOR_DYNAMIC_IF(numberOfCandidates >= delta::core::parallel::kForkJoinGrainPairs)
  for(unsigned p=0; p<numberOfCandidates; p++)
  {
		const int indexA = candidates[p].first;
		const int indexB = candidates[p].second;
		delta::core::data::ParticleRecord& particleA = _data.getParticle(indexA);
		delta::core::data::ParticleRecord& particleB = _data.getParticle(indexB);

		/* Convex-decomposition seam guard: mesh pieces belonging to the same
		 * rigid body share its assigned nonzero global ID. They must not generate
		 * self-contact across the internal seam. ID 0 is the unassigned default,
		 * so distinct default-ID mesh bodies still collide normally. */
		if(particleA.getIsMesh() && particleB.getIsMesh() &&
		   particleA.getGlobalParticleID() != 0 &&
		   particleA.getGlobalParticleID() == particleB.getGlobalParticleID()) {
			continue;
		}

			if(_overlapCheck)
			{
				bool overlap = delta::contact::detection::isSphereOverlayInContact(
				particleA._centre[0],
				particleA._centre[1],
				particleA._centre[2],
				0.5 * particleA.getHaloDiameter(),

				particleB._centre[0],
				particleB._centre[1],
				particleB._centre[2],
				0.5 * particleB.getHaloDiameter());

				if (!overlap) continue;
			}

			resolved[p].evaluated = true;

			std::vector<delta::contact::contactpoint> newContactPoints;
			delta::contact::detection::ManifoldSource manifoldSource =
				delta::contact::detection::ManifoldSource::MeshTriangles;
			const delta::contact::detection::ConvexBody* convexA = nullptr;
			const delta::contact::detection::ConvexBody* convexB = nullptr;
			switch (_collisionModel)
			{
			case CollisionModel::Sphere:
			if(	particleA.getIsObstacle() &&
				!particleB.getIsObstacle())
			{
				const int meshId =
					(particleA.getIsMesh() && (int)_obstacleMeshOfParticle.size() > indexA)
					? _obstacleMeshOfParticle[indexA] : -1;
				newContactPoints = sphereMeshContacts(
					particleB, particleA, false, &_obstacleBvh, meshId);
			} else if (
				!particleA.getIsObstacle() &&
				 particleB.getIsObstacle()
			) {
				const int meshId =
					(particleB.getIsMesh() && (int)_obstacleMeshOfParticle.size() > indexB)
					? _obstacleMeshOfParticle[indexB] : -1;
				newContactPoints = sphereMeshContacts(
					particleA, particleB, true, &_obstacleBvh, meshId);
			}
			else {
				newContactPoints = delta::contact::detection::sphere(
						particleA._centre[0],
						particleA._centre[1],
						particleA._centre[2],
						particleA.getDiameter(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._centre[0],
						particleB._centre[1],
						particleB._centre[2],
						particleB.getDiameter(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());
			}
			break;
			case CollisionModel::BruteForce:

			newContactPoints = delta::contact::detection::bf(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::Penalty:

			newContactPoints = delta::contact::detection::penalty(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::PenaltyBoundaryAware:

			newContactPoints = delta::contact::detection::penaltyBoundaryAware(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::HybridOnBatches:

			newContactPoints = delta::contact::detection::hybridWithPerBatchFallBack(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::HybridOnTrianglePairs:
			{
				const bool aMesh = particleA.getIsMesh() && particleA.getNumberOfTriangles() > 0;
				const bool bMesh = particleB.getIsMesh() && particleB.getNumberOfTriangles() > 0;
				const iREAL epsTotal = particleA.getEpsilon() + particleB.getEpsilon();
				if (aMesh && bMesh)
				{
					bool wholeSeparated = false;
					if (stepMeshBoundsValid[indexA] && stepMeshBoundsValid[indexB])
					{
						wholeSeparated = aabbsSeparatedBeyond(
							stepMeshBounds[indexA], stepMeshBounds[indexB], epsTotal);
					}
					if (!wholeSeparated)
					{
					const int aMeshId =
						(particleA.getIsObstacle() && (int)_obstacleMeshOfParticle.size() > indexA)
						? _obstacleMeshOfParticle[indexA] : -1;
					const int bMeshId =
						(particleB.getIsObstacle() && (int)_obstacleMeshOfParticle.size() > indexB)
						? _obstacleMeshOfParticle[indexB] : -1;
					const iREAL* ax = particleA._xCoordinates.data();
					const iREAL* ay = particleA._yCoordinates.data();
					const iREAL* az = particleA._zCoordinates.data();
					const iREAL* bx = particleB._xCoordinates.data();
					const iREAL* by = particleB._yCoordinates.data();
					const iREAL* bz = particleB._zCoordinates.data();
					int ntA = particleA.getNumberOfTriangles();
					int ntB = particleB.getNumberOfTriangles();
					FilteredTriangles fa, fb;
					if (aMeshId >= 0 && bMeshId < 0)
					{
						filterObstacleTriangles(particleA, particleB, _obstacleBvh,
						                        aMeshId, epsTotal, fa);
						ax = fa.x.data(); ay = fa.y.data(); az = fa.z.data();
						ntA = fa.count;
					}
					else if (bMeshId >= 0 && aMeshId < 0)
					{
						filterObstacleTriangles(particleB, particleA, _obstacleBvh,
						                        bMeshId, epsTotal, fb);
						bx = fb.x.data(); by = fb.y.data(); bz = fb.z.data();
						ntB = fb.count;
					}
					if (ntA > 0 && ntB > 0)
					{
						newContactPoints = delta::contact::detection::hybridWithPerTriangleFallBack(
							ax, ay, az, ntA,
							particleA.getEpsilon(),
							particleA.getIsFriction(),
							particleA.getGlobalParticleID(),
							bx, by, bz, ntB,
							particleB.getEpsilon(),
							particleB.getIsFriction(),
							particleB.getGlobalParticleID());
						remapFilteredTriangleIndices(newContactPoints,
						                            fa.original, fb.original);
					}
					}
				}
				else if (aMesh && !bMesh)
				{
					const int aMeshId =
						(particleA.getIsObstacle() && (int)_obstacleMeshOfParticle.size() > indexA)
						? _obstacleMeshOfParticle[indexA] : -1;
					newContactPoints = sphereMeshContacts(particleB, particleA, false,
						&_obstacleBvh, aMeshId);
				}
				else if (!aMesh && bMesh)
				{
					const int bMeshId =
						(particleB.getIsObstacle() && (int)_obstacleMeshOfParticle.size() > indexB)
						? _obstacleMeshOfParticle[indexB] : -1;
					newContactPoints = sphereMeshContacts(particleA, particleB, true,
						&_obstacleBvh, bMeshId);
				}
				else
				{
					newContactPoints = delta::contact::detection::sphere(
						particleA._centre[0], particleA._centre[1], particleA._centre[2],
						particleA.getDiameter(), particleA.getEpsilon(),
						particleA.getIsFriction(), particleA.getGlobalParticleID(),
						particleB._centre[0], particleB._centre[1], particleB._centre[2],
						particleB.getDiameter(), particleB.getEpsilon(),
						particleB.getIsFriction(), particleB.getGlobalParticleID());
				}
			}
			break;
			case CollisionModel::Hybrid2d:

			newContactPoints = delta::contact::detection::hybrid2dWithPerTriangleFallBack(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::Convex:
			{
				const bool aMesh = particleA.getIsMesh() && particleA.getNumberOfTriangles() > 0;
				const bool bMesh = particleB.getIsMesh() && particleB.getNumberOfTriangles() > 0;
				if (aMesh && bMesh)
				{
					const ConvexMeshCache& cacheA = _convexCache[indexA];
					const ConvexMeshCache& cacheB = _convexCache[indexB];
					const iREAL epsTotal = particleA.getEpsilon() + particleB.getEpsilon();
					const bool friction = particleA.getIsFriction() && particleB.getIsFriction();
					if (cacheA.convex && cacheB.convex &&
					    !cacheA.body.vertices.empty() && !cacheB.body.vertices.empty())
					{
						convexA = &cacheA.body;
						convexB = &cacheB.body;
						manifoldSource = delta::contact::detection::ManifoldSource::ConvexSupport;
						const delta::contact::detection::ConvexContact r =
							delta::contact::detection::convexContact(cacheA.body, cacheB.body);
						if (r.intersecting || r.distance <= epsTotal)
						{
							delta::contact::contactpoint cp(
								r.pointA[0], r.pointA[1], r.pointA[2],
								particleA.getEpsilon(), particleA.getGlobalParticleID(),
								r.pointB[0], r.pointB[1], r.pointB[2],
								particleB.getEpsilon(), particleB.getGlobalParticleID(),
								friction);
							cp.normal[0] = r.normal[0];
							cp.normal[1] = r.normal[1];
							cp.normal[2] = r.normal[2];
							cp.depth = r.intersecting ? r.depth : 0.0;
							cp.penetration = 1;
							newContactPoints.push_back(cp);
						}
					}
					else if (!cacheA.bvh.empty() && !cacheB.bvh.empty())
					{
						/* Whole-body separation precheck: no triangle pair can be within
						 * epsTotal when the mesh AABBs are already farther apart. */
						const bool wholeSeparated =
							aabbsSeparatedBeyond(meshBounds(particleA), meshBounds(particleB), epsTotal);
						bool fallback = false;
						std::vector<delta::contact::detection::TriPair> pairs;
						if (!wholeSeparated)
						{
							cacheA.bvh.queryPairs(cacheB.bvh, pairs);
							if (pairs.size() > kExpandedPairBudget) {fallback = true;}
							/* queryPairs covers exact AABB overlap; also query the
							 * epsilon-expanded AABB of each A triangle so contacts inside
							 * the acceptance margin are not lost. */
							if (!fallback && epsTotal > 0.0)
							{
								const int ntA = particleA.getNumberOfTriangles();
								const delta::contact::detection::BvhAabb boundsB = meshBounds(particleB);
								std::vector<int> hitsB;
								for (int tA = 0; tA < ntA && !fallback; ++tA)
								{
									const delta::contact::detection::BvhAabb box =
										expandedTriangleAabb(particleA, tA, epsTotal);
									if (!delta::contact::detection::bvhAabbOverlap(box, boundsB)) {continue;}
									hitsB.clear();
									cacheB.bvh.queryAabb(box, hitsB);
									for (std::size_t k = 0; k < hitsB.size(); ++k)
									{
										delta::contact::detection::TriPair tp;
										tp.triangleA = tA;
										tp.triangleB = hitsB[k];
										pairs.push_back(tp);
										if (pairs.size() > kExpandedPairBudget) {fallback = true; break;}
									}
								}
							}
							if (!fallback)
							{
								std::sort(pairs.begin(), pairs.end(),
								  [](const delta::contact::detection::TriPair& a,
								     const delta::contact::detection::TriPair& b) {
								    if (a.triangleA != b.triangleA) return a.triangleA < b.triangleA;
								    return a.triangleB < b.triangleB;
								  });
								pairs.erase(std::unique(pairs.begin(), pairs.end(),
								  [](const delta::contact::detection::TriPair& a,
								     const delta::contact::detection::TriPair& b) {
								    return a.triangleA == b.triangleA && a.triangleB == b.triangleB;
								  }), pairs.end());

								for (std::size_t pi = 0; pi < pairs.size(); ++pi)
								{
									const int baseA = 3 * pairs[pi].triangleA;
									const int baseB = 3 * pairs[pi].triangleB;
									const iREAL* ax = particleA._xCoordinates.data() + baseA;
									const iREAL* ay = particleA._yCoordinates.data() + baseA;
									const iREAL* az = particleA._zCoordinates.data() + baseA;
									const iREAL* bx = particleB._xCoordinates.data() + baseB;
									const iREAL* by = particleB._yCoordinates.data() + baseB;
									const iREAL* bz = particleB._zCoordinates.data() + baseB;
									iREAL xPA, yPA, zPA, xPB, yPB, zPB;
									delta::contact::detection::bfSolver(
										ax, ay, az, bx, by, bz,
										xPA, yPA, zPA, xPB, yPB, zPB);
									const iREAL dx = xPB - xPA;
									const iREAL dy = yPB - yPA;
									const iREAL dz = zPB - zPA;
									const iREAL d = std::sqrt(dx*dx + dy*dy + dz*dz);
									if (d <= epsTotal)
									{
										delta::contact::contactpoint cp(
											xPA, yPA, zPA, particleA.getEpsilon(),
											particleA.getGlobalParticleID(),
											xPB, yPB, zPB, particleB.getEpsilon(),
											particleB.getGlobalParticleID(), friction);
										hardenNormal(cp, ax, ay, az, bx, by, bz, d);
										cp.triangleA = pairs[pi].triangleA;
										cp.triangleB = pairs[pi].triangleB;
										newContactPoints.push_back(cp);
									}
								}
							}
						}
						if (fallback)
						{
							newContactPoints = delta::contact::detection::bf(
								particleA._xCoordinates.data(), particleA._yCoordinates.data(),
								particleA._zCoordinates.data(), particleA.getNumberOfTriangles(),
								particleA.getEpsilon(), particleA.getIsFriction(),
								particleA.getGlobalParticleID(),
								particleB._xCoordinates.data(), particleB._yCoordinates.data(),
								particleB._zCoordinates.data(), particleB.getNumberOfTriangles(),
								particleB.getEpsilon(), particleB.getIsFriction(),
								particleB.getGlobalParticleID());
						}
					}
					else
					{
						// No decomposition/tree available: fall back to the full scan.
						newContactPoints = delta::contact::detection::bf(
							particleA._xCoordinates.data(), particleA._yCoordinates.data(),
							particleA._zCoordinates.data(), particleA.getNumberOfTriangles(),
							particleA.getEpsilon(), particleA.getIsFriction(),
							particleA.getGlobalParticleID(),
							particleB._xCoordinates.data(), particleB._yCoordinates.data(),
							particleB._zCoordinates.data(), particleB.getNumberOfTriangles(),
							particleB.getEpsilon(), particleB.getIsFriction(),
							particleB.getGlobalParticleID());
					}
				}
				else if (!aMesh && !bMesh)
				{
					newContactPoints = delta::contact::detection::sphere(
						particleA._centre[0], particleA._centre[1], particleA._centre[2],
						particleA.getDiameter(), particleA.getEpsilon(),
						particleA.getIsFriction(), particleA.getGlobalParticleID(),
						particleB._centre[0], particleB._centre[1], particleB._centre[2],
						particleB.getDiameter(), particleB.getEpsilon(),
						particleB.getIsFriction(), particleB.getGlobalParticleID());
				}
				else if (aMesh)
				{
					const int meshId =
						(particleA.getIsObstacle() && (int)_obstacleMeshOfParticle.size() > indexA)
						? _obstacleMeshOfParticle[indexA] : -1;
					newContactPoints = sphereMeshContacts(
						particleB, particleA, false, &_obstacleBvh, meshId);
				}
				else
				{
					const int meshId =
						(particleB.getIsObstacle() && (int)_obstacleMeshOfParticle.size() > indexB)
						? _obstacleMeshOfParticle[indexB] : -1;
					newContactPoints = sphereMeshContacts(
						particleA, particleB, true, &_obstacleBvh, meshId);
				}
			}
			break;
			case CollisionModel::none:
			break;
			default:
			// PenaltyStat/PenaltyTune/HybridTriangleStat/HybridBatchStat/GJK have no
			// implementation here. Without this the switch fell through, produced no
			// contacts, and a free-fall run looked like "no collisions today".
			// Flagged, not thrown: an exception must not unwind out of the region.
			// The replay below throws for the first such candidate.
			resolved[p].unsupportedModel = true;
			}
			if (!newContactPoints.empty())
			{
				delta::contact::detection::ContactBodyView viewA;
				viewA.x = particleA.getIsMesh() ? particleA._xCoordinates.data() : nullptr;
				viewA.y = particleA.getIsMesh() ? particleA._yCoordinates.data() : nullptr;
				viewA.z = particleA.getIsMesh() ? particleA._zCoordinates.data() : nullptr;
				viewA.numTriangles = particleA.getIsMesh() ? particleA.getNumberOfTriangles() : 0;
				viewA.globalId = particleA.getGlobalParticleID();
				viewA.convex = convexA;
				viewA.centreOfMass = particleA._centreOfMass.data();
				viewA.orientation = particleA._orientation.data();
				delta::contact::detection::ContactBodyView viewB;
				viewB.x = particleB.getIsMesh() ? particleB._xCoordinates.data() : nullptr;
				viewB.y = particleB.getIsMesh() ? particleB._yCoordinates.data() : nullptr;
				viewB.z = particleB.getIsMesh() ? particleB._zCoordinates.data() : nullptr;
				viewB.numTriangles = particleB.getIsMesh() ? particleB.getNumberOfTriangles() : 0;
				viewB.globalId = particleB.getGlobalParticleID();
				viewB.convex = convexB;
				viewB.centreOfMass = particleB._centreOfMass.data();
				viewB.orientation = particleB._orientation.data();
				delta::contact::detection::buildContactManifolds(
						newContactPoints, viewA, viewB, manifoldSource);
			}
			resolved[p].triangleComparisons = particleA.getNumberOfTriangles() * particleB.getNumberOfTriangles();
			resolved[p].contactPoints.swap(newContactPoints);
  }

  // Serial replay, in candidate order: the same calls in the same sequence the
  // loop above used to make inline.
  _contactCache.beginStep(_data.getNumberOfParticles());
  for(unsigned p=0; p<numberOfCandidates; p++)
  {
	if(resolved[p].unsupportedModel) {
	  throw std::logic_error(
		"Engine: collision model is not implemented by the serial engine");
	}
	if(!resolved[p].evaluated) {continue;}

	_state.incNumberOfTriangleComparisons(resolved[p].triangleComparisons);
	_state.incNumberOfParticleComparisons(1);

	if(!resolved[p].contactPoints.empty()) {
	  delta::core::data::ParticleRecord& particleA = _data.getParticle(candidates[p].first);
	  delta::core::data::ParticleRecord& particleB = _data.getParticle(candidates[p].second);
	  delta::core::Engine::addCollision(resolved[p].contactPoints, particleA, particleB, _collisionModel == CollisionModel::Sphere);
	}
  }
  _contactCache.finishStep();

  // Promote this pass' collisions to the active set consumed by deriveForces().
  _activeCollisions.swap(_collisionsOfNextTraversal);

  int storedEndpoints = 0;
  for (std::size_t i = 0; i < _activeCollisions.size(); ++i)
    storedEndpoints += (int)_activeCollisions[i].size();
  _state.setNumberOfCollisions(storedEndpoints / 2);
}

/* Uniform-cell (spatial bin) broad phase with a persistent Verlet-style pair
 * cache.
 *
 * Cell size is derived from the interaction range rather than guessed: a pair
 * of spheres can only be in contact when the centre distance is at most
 * haloDiameterA + haloDiameterB, and getHaloDiameter() already folds in
 * (diameter + 2*epsilon)*1.1. The cache adds a skin on top of that sum, so a
 * pair within reach at any point during reuse is guaranteed to have been within
 * reach+skin when the cache was built, provided no body moved more than skin/2
 * since then. Cached pairs are filtered against the current halo reach on every
 * step, which keeps the candidate set a superset of the current contact set and
 * its order identical whatever the thread count.
 *
 * Bins are stored in flat contiguous arrays (a counting-sorted particle list
 * plus a small flat hash from cell key to cell id), replacing the per-particle
 * std::map lookups of the old broad phase. Candidate generation walks the
 * forward half-stencil of cells, so every unordered pair is produced once.
 * Obstacles are paired during the cache build too (their halo sphere is tested
 * against the free-particle bins instead of rescanning every obstacle against
 * every particle each step). */
void delta::core::Engine::rebuildCandidateCache()
{
  CandidateCache& cache = _candidateCache;
  const int n = _data.getNumberOfParticles();

  _broadphaseRebuildCount++;
  cache.valid = true;
  cache.particleCount = n;
  cache.pairs.clear();
  cache.buildCentres.resize(n);

  std::vector<int> freeParticles;
  std::vector<int> obstacleParticles;
  freeParticles.reserve(n);
  obstacleParticles.reserve(n);

  iREAL haloSum = 0.0;
  iREAL maxHalo = 0.0;
  for(int i=0; i<n; i++)
  {
	delta::core::data::ParticleRecord& particle = _data.getParticle(i);
	cache.buildCentres[i] = particle._centre;
	if(particle.getIsObstacle()) {
	  obstacleParticles.push_back(i);
	} else {
	  freeParticles.push_back(i);
	  const iREAL halo = particle.getHaloDiameter();
	  haloSum += halo;
	  if(halo > maxHalo) {maxHalo = halo;}
	}
  }
  cache.obstacleCount = (int)obstacleParticles.size();

  const int freeCount = (int)freeParticles.size();
  /* Skin 0.25 * the mean free-particle halo: a hysteresis margin large enough
   * that the cache survives many steps of small motion, small enough that
   * rebuilt pair lists stay close to the engaged set. */
  iREAL skin = (freeCount > 0) ? 0.25 * (haloSum / (iREAL)freeCount) : 0.0;
  if(!(skin >= 0.0) || !std::isfinite(skin)) {skin = 0.0;}
  cache.skin = skin;

  if(freeCount == 0) {return;}

  /* Neighbour cells must differ by at most one index for any pair within the
   * cache reach; the small relative margin keeps an exact-boundary pair from
   * falling one cell outside due to floor rounding. */
  iREAL cellSize = (maxHalo + skin) * (1.0 + 1e-9);
  if(!(cellSize > 0.0) || !std::isfinite(cellSize)) {cellSize = 1.0;}

  std::vector<std::array<int,3> > particleCell(freeCount);
  DELTA_OMP_PARALLEL_FOR_IF(freeCount >= delta::core::parallel::kForkJoinGrain)
  for(int p=0; p<freeCount; p++)
  {
	const std::array<iREAL,3>& c = _data.getParticle(freeParticles[p])._centre;
	particleCell[p][0] = (int)std::floor(c[0] / cellSize);
	particleCell[p][1] = (int)std::floor(c[1] / cellSize);
	particleCell[p][2] = (int)std::floor(c[2] / cellSize);
  }

  /* Flat open-addressed cell table. Cell ids are assigned in particle order, so
   * they and every downstream list order are deterministic. */
  size_t tableCap = 8;
  while(tableCap < (size_t)freeCount * 2) {tableCap <<= 1;}
  std::vector<int> cellTable(tableCap, -1);
  std::vector<std::array<int,3> > cellKeys;
  cellKeys.reserve(freeCount);
  std::vector<int> cellOfParticle(freeCount);
  const size_t tableMask = tableCap - 1;

  for(int p=0; p<freeCount; p++)
  {
	const std::array<int,3>& k = particleCell[p];
	size_t slot = hashCell(k) & tableMask;
	int id = -1;
	while(true)
	{
	  const int entry = cellTable[slot];
	  if(entry < 0)
	  {
		id = (int)cellKeys.size();
		cellKeys.push_back(k);
		cellTable[slot] = id;
		break;
	  }
	  if(cellKeys[entry] == k) {id = entry; break;}
	  slot = (slot + 1) & tableMask;
	}
	cellOfParticle[p] = id;
  }

  const int numCells = (int)cellKeys.size();
  std::vector<int> cellStart(numCells + 1, 0);
  for(int p=0; p<freeCount; p++) {cellStart[cellOfParticle[p] + 1]++;}
  for(int c=0; c<numCells; c++) {cellStart[c + 1] += cellStart[c];}

  std::vector<int> cellParticles(freeCount);
  std::vector<int> cursor(cellStart.begin(), cellStart.end() - 1);
  for(int p=0; p<freeCount; p++)
  {
	const int c = cellOfParticle[p];
	cellParticles[cursor[c]++] = freeParticles[p];
  }

  auto findCell = [&](const std::array<int,3>& k) -> int
  {
	size_t slot = hashCell(k) & tableMask;
	while(true)
	{
	  const int entry = cellTable[slot];
	  if(entry < 0) {return -1;}
	  if(cellKeys[entry] == k) {return entry;}
	  slot = (slot + 1) & tableMask;
	}
  };

  if(numCells > 0)
  {
	/* Forward half-stencil: offsets lexicographically greater than (0,0,0).
	 * Each pair of adjacent cells is visited once, from its smaller cell. */
	static const int offsets[13][3] = {
	  {1,-1,-1}, {1,-1,0}, {1,-1,1},
	  {1, 0,-1}, {1, 0,0}, {1, 0,1},
	  {1, 1,-1}, {1, 1,0}, {1, 1,1},
	  {0, 1,-1}, {0, 1,0}, {0, 1,1},
	  {0, 0, 1}
	};

	/* Parallel over cells; each cell writes only its own vector, and the
	 * concatenation below replays them in cell-id order. */
	std::vector<std::vector<std::pair<int,int> > > pairsOfCell(numCells);
	DELTA_OMP_PARALLEL_FOR_IF(freeCount >= delta::core::parallel::kForkJoinGrain)
	for(int c=0; c<numCells; c++)
	{
	  std::vector<std::pair<int,int> >& out = pairsOfCell[c];
	  const int start = cellStart[c];
	  const int end = cellStart[c + 1];

	  for(int a=start; a<end; a++)
	  {
		const int ia = cellParticles[a];
		for(int b=a+1; b<end; b++)
		{
		  const int ib = cellParticles[b];
		  if(haloOverlap(_data.getParticle(ia), _data.getParticle(ib), skin))
		  {
			out.push_back(std::pair<int,int>(std::min(ia, ib), std::max(ia, ib)));
		  }
		}
	  }

	  for(int o=0; o<13; o++)
	  {
		const std::array<int,3> neighbour = {{
		  cellKeys[c][0] + offsets[o][0],
		  cellKeys[c][1] + offsets[o][1],
		  cellKeys[c][2] + offsets[o][2]
		}};
		const int nc = findCell(neighbour);
		if(nc < 0) {continue;}
		for(int a=start; a<end; a++)
		{
		  const int ia = cellParticles[a];
		  for(int b=cellStart[nc]; b<cellStart[nc + 1]; b++)
		  {
			const int ib = cellParticles[b];
			if(haloOverlap(_data.getParticle(ia), _data.getParticle(ib), skin))
			{
			  out.push_back(std::pair<int,int>(std::min(ia, ib), std::max(ia, ib)));
			}
		  }
		}
	  }
	}

	size_t totalPairs = 0;
	for(int c=0; c<numCells; c++) {totalPairs += pairsOfCell[c].size();}
	cache.pairs.reserve(totalPairs + cache.pairs.size());
	for(int c=0; c<numCells; c++)
	{
	  cache.pairs.insert(cache.pairs.end(), pairsOfCell[c].begin(), pairsOfCell[c].end());
	}
	std::sort(cache.pairs.begin(), cache.pairs.end());
  }

  /* Static obstacles vs free particles. Obstacles are paired only when the
   * cache is built; each obstacle queries the free-particle bins over its
   * bounding cell range (falling back to a full scan when that range covers
   * more cells than the grid actually holds), then applies the exact reach
   * predicate with skin. */
  if(!obstacleParticles.empty())
  {
	std::vector<std::pair<int,int> > obstaclePairs;
	const double gridCells = (double)(numCells > 0 ? numCells : 1);
	for(std::size_t oi=0; oi<obstacleParticles.size(); oi++)
	{
	  const int obstacleIndex = obstacleParticles[oi];
	  delta::core::data::ParticleRecord& obstacle = _data.getParticle(obstacleIndex);
	  const iREAL reach = 0.5 * (obstacle.getHaloDiameter() + maxHalo) + skin;
	  const iREAL queryReach = (reach > 0.0 ? reach : 0.0) * (1.0 + 1e-9);

	  const double fx0 = std::floor((obstacle._centre[0] - queryReach) / cellSize);
	  const double fy0 = std::floor((obstacle._centre[1] - queryReach) / cellSize);
	  const double fz0 = std::floor((obstacle._centre[2] - queryReach) / cellSize);
	  const double fx1 = std::floor((obstacle._centre[0] + queryReach) / cellSize);
	  const double fy1 = std::floor((obstacle._centre[1] + queryReach) / cellSize);
	  const double fz1 = std::floor((obstacle._centre[2] + queryReach) / cellSize);
	  const double nx = fx1 - fx0 + 1.0;
	  const double ny = fy1 - fy0 + 1.0;
	  const double nz = fz1 - fz0 + 1.0;
	  const double cellsInRange = nx * ny * nz;
	  const double minInt = (double)std::numeric_limits<int>::min();
	  const double maxInt = (double)std::numeric_limits<int>::max();

	  const bool useBins =
		numCells > 0 && std::isfinite(cellsInRange) &&
		fx0 >= minInt && fx1 <= maxInt &&
		fy0 >= minInt && fy1 <= maxInt &&
		fz0 >= minInt && fz1 <= maxInt &&
		cellsInRange <= 2.0 * gridCells;

	  if(useBins)
	  {
		const int loX = (int)fx0, hiX = (int)fx1;
		const int loY = (int)fy0, hiY = (int)fy1;
		const int loZ = (int)fz0, hiZ = (int)fz1;
		for(int x=loX; x<=hiX; x++)
		for(int y=loY; y<=hiY; y++)
		for(int z=loZ; z<=hiZ; z++)
		{
		  const std::array<int,3> k = {{x, y, z}};
		  const int c = findCell(k);
		  if(c < 0) {continue;}
		  for(int b=cellStart[c]; b<cellStart[c + 1]; b++)
		  {
			const int j = cellParticles[b];
			if(haloOverlap(obstacle, _data.getParticle(j), skin))
			{
			  obstaclePairs.push_back(std::pair<int,int>(obstacleIndex, j));
			}
		  }
		}
	  }
	  else
	  {
		for(int p=0; p<freeCount; p++)
		{
		  const int j = freeParticles[p];
		  if(haloOverlap(obstacle, _data.getParticle(j), skin))
		  {
			obstaclePairs.push_back(std::pair<int,int>(obstacleIndex, j));
		  }
		}
	  }
	}
	std::sort(obstaclePairs.begin(), obstaclePairs.end());
	cache.pairs.insert(cache.pairs.end(), obstaclePairs.begin(), obstaclePairs.end());
  }
}

void delta::core::Engine::binnedCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  const int n = _data.getNumberOfParticles();
  bool rebuild = !_candidateCache.valid ||
		_candidateCache.particleCount != n;

  /* Reuse the cached pair list while no body has moved more than skin/2 from
   * the snapshot (Euclidean, so relative displacement stays within skin). Count
   * obstacles live: Structure::getNumberOfObstacles() is fixed at construction
   * and would miss an obstacle appended/changed through getParticleRecords(). */
  if(!rebuild)
  {
	const iREAL halfSkin = 0.5 * _candidateCache.skin;
	const iREAL limit2 = halfSkin * halfSkin;
	const std::vector<std::array<iREAL,3> >& build = _candidateCache.buildCentres;
	int obstacleCount = 0;
	for(int i=0; i<n; i++)
	{
	  delta::core::data::ParticleRecord& particle = _data.getParticle(i);
	  if(particle.getIsObstacle()) {obstacleCount++;}
	  const std::array<iREAL,3>& c = particle._centre;
	  const iREAL dx = c[0] - build[i][0];
	  const iREAL dy = c[1] - build[i][1];
	  const iREAL dz = c[2] - build[i][2];
	  if(dx*dx + dy*dy + dz*dz > limit2) {rebuild = true; break;}
	}
	if(!rebuild && obstacleCount != _candidateCache.obstacleCount) {rebuild = true;}
  }

  if(rebuild) {rebuildCandidateCache();}

  const std::vector<std::pair<int,int> >& cached = _candidateCache.pairs;
  const std::size_t m = cached.size();
  if(m == 0) {return;}

  /* Filter the cached pairs against the current halo reach. The flag array and
   * serial compact keep the candidate order cache order at every thread count. */
  std::vector<unsigned char> keep(m, 0);
  DELTA_OMP_PARALLEL_FOR_IF(m >= delta::core::parallel::kForkJoinGrain)
  for(std::size_t p=0; p<m; p++)
  {
	keep[p] = haloOverlap(
	  _data.getParticle(cached[p].first),
	  _data.getParticle(cached[p].second),
	  0.0) ? 1 : 0;
  }

  candidates.reserve(candidates.size() + m);
  for(std::size_t p=0; p<m; p++)
  {
	if(keep[p]) {candidates.push_back(cached[p]);}
  }
}

/* Brute-force O(N^2) reference enumeration; same pairs as binnedCandidates(). */
void delta::core::Engine::bruteForceCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  const int n = _data.getNumberOfParticles();
  for(int i=0; i<n; i++)
  {
	for(int j=i+1; j<n; j++)
	{
	  candidates.push_back(std::pair<int,int>(i, j));
	}
  }
}

/* Uniform-cell broad phase (see binnedCandidates). */
void delta::core::Engine::contactDetection()
{
  const double t0 = nowSeconds();
  std::vector<std::pair<int,int> >& candidates = _candidateScratch;
  candidates.clear();
  if (_gridMode == (int)delta::core::data::Meta::GridRegular ||
      _gridMode == (int)delta::core::data::Meta::GridAdaptive ||
      _gridMode == (int)delta::core::data::Meta::GridReluctant)
  {
    gridCandidates(candidates);
  }
  else
  {
    /* GridBinned and GridNoGrid both use the uniform-cell grid: NoGrid is the
     * thesis name for the original uniform tiling that the AMReX --mode uses. */
    binnedCandidates(candidates);
  }
  const double t1 = nowSeconds();
  evaluateCandidates(candidates);
  const double t2 = nowSeconds();
  _sectionTimes.broadphase += t1 - t0;
  _sectionTimes.narrowphase += t2 - t1;
}

/* Candidate pairs for the GridHierarchy morphologies (Regular/Adaptive/
 * Reluctant). Obstacles are kept out of the hierarchy -- a single large floor
 * mesh would inflate maxReach and turn the finest stencil into a full scan --
 * and paired separately against every free body, exactly as the AMReX backend
 * does. Results are filtered with the same halo predicate as binnedCandidates
 * so every grid tests the same contact set. */
void delta::core::Engine::gridCandidates(
    std::vector<std::pair<int,int> >& candidates)
{
  const int n = _data.getNumberOfParticles();
  std::vector<int> freeParticles;
  std::vector<int> obstacleParticles;
  iREAL haloSum = 0.0;
  for (int i = 0; i < n; ++i)
  {
    delta::core::data::ParticleRecord& p = _data.getParticle(i);
    if (p.getIsObstacle()) { obstacleParticles.push_back(i); continue; }
    freeParticles.push_back(i);
    haloSum += p.getHaloDiameter();
  }

  GridCandidateCache& cache = _gridCandidateCache;
  const int freeCount = static_cast<int>(freeParticles.size());
  const int obstacleCount = static_cast<int>(obstacleParticles.size());
  bool rebuild = !cache.valid || cache.particleCount != n ||
                 cache.obstacleCount != obstacleCount ||
                 cache.freeParticles != freeParticles;
  if (!rebuild && freeCount > 0)
  {
    const iREAL halfSkin = 0.5 * cache.skin;
    const iREAL limit2 = halfSkin * halfSkin;
    const int ref = cache.referenceIndex;
    const std::array<iREAL, 3>& refPos = _data.getParticle(ref)._centre;
    for (int k = 0; k < freeCount; ++k)
    {
      const std::array<iREAL, 3>& pos = _data.getParticle(freeParticles[k])._centre;
      const iREAL ex = (pos[0] - refPos[0]) - cache.buildOffsets[k][0];
      const iREAL ey = (pos[1] - refPos[1]) - cache.buildOffsets[k][1];
      const iREAL ez = (pos[2] - refPos[2]) - cache.buildOffsets[k][2];
      if (ex*ex + ey*ey + ez*ez > limit2) { rebuild = true; break; }
    }
  }

  if (rebuild)
  {
    cache.valid = true;
    cache.particleCount = n;
    cache.obstacleCount = obstacleCount;
    cache.freeParticles = freeParticles;
    cache.pairs.clear();
    cache.skin = (freeCount > 0) ? 0.25 * (haloSum / static_cast<iREAL>(freeCount)) : 0.0;
    if (!(cache.skin >= 0.0) || !std::isfinite(cache.skin)) { cache.skin = 0.0; }
    cache.referenceIndex = (freeCount > 0) ? freeParticles[0] : -1;
    cache.buildOffsets.resize(freeCount);

    if (freeCount > 0)
    {
      const int ref = cache.referenceIndex;
      const std::array<iREAL, 3>& refPos = _data.getParticle(ref)._centre;
      std::vector<delta::core::parallel::GridBody> bodies;
      bodies.reserve(freeCount);
      iREAL maxReach = 0.0;
      for (int k = 0; k < freeCount; ++k)
      {
        const int idx = freeParticles[k];
        delta::core::data::ParticleRecord& p = _data.getParticle(idx);
        delta::core::parallel::GridBody b;
        b.pos = p._centre;
        b.vel = p._linearVelocity;
        b.diameter = p.getDiameter();
        b.reach = 0.5 * p.getHaloDiameter() + 0.5 * cache.skin;
        if (b.reach > maxReach) { maxReach = b.reach; }
        bodies.push_back(b);
        for (int d = 0; d < 3; ++d)
          cache.buildOffsets[k][d] = p._centre[d] - refPos[d];
      }

      std::array<iREAL, 3> lo, hi;
      bool validBounds = true;
      for (int d = 0; d < 3; ++d)
      {
        lo[d] = _boundary[d];
        hi[d] = _boundary[3 + d];
        if (!(hi[d] > lo[d])) { validBounds = false; }
      }
      if (!validBounds)
      {
        for (int d = 0; d < 3; ++d) { lo[d] = 1e30; hi[d] = -1e30; }
        for (int k = 0; k < freeCount; ++k)
        {
          delta::core::data::ParticleRecord& p = _data.getParticle(freeParticles[k]);
          for (int d = 0; d < 3; ++d)
          {
            lo[d] = std::min(lo[d], p._centre[d] - p.getRad());
            hi[d] = std::max(hi[d], p._centre[d] + p.getRad());
          }
        }
      }

      delta::core::parallel::GridParams params;
      if (_gridMode == (int)delta::core::data::Meta::GridRegular)
        params.mode = delta::core::parallel::HierarchyMode::Regular;
      else if (_gridMode == (int)delta::core::data::Meta::GridReluctant)
        params.mode = delta::core::parallel::HierarchyMode::Reluctant;
      else
        params.mode = delta::core::parallel::HierarchyMode::Adaptive;
      if (!_gridHierarchy) {
        _gridHierarchy.reset(new delta::core::parallel::GridHierarchy(params));
      }

      _gridHierarchy->build(bodies, lo, hi, 2.0 * maxReach);
      const std::vector<std::pair<int,int> >& hp = _gridHierarchy->candidatePairs();
      cache.pairs.reserve(hp.size());
      for (std::size_t k = 0; k < hp.size(); ++k)
        cache.pairs.push_back(std::pair<int,int>(freeParticles[hp[k].first],
                                                freeParticles[hp[k].second]));
    }
  }

  const std::size_t m = cache.pairs.size();
  if (m > 0)
  {
    std::vector<unsigned char> keep(m, 0);
    DELTA_OMP_PARALLEL_FOR_IF(m >= delta::core::parallel::kForkJoinGrain)
    for (std::size_t p = 0; p < m; ++p)
    {
      keep[p] = haloOverlap(_data.getParticle(cache.pairs[p].first),
                            _data.getParticle(cache.pairs[p].second), 0.0) ? 1 : 0;
    }
    for (std::size_t p = 0; p < m; ++p)
      if (keep[p]) { candidates.push_back(cache.pairs[p]); }
  }

  for (std::size_t oi = 0; oi < obstacleParticles.size(); ++oi)
  {
    const int obstacleIndex = obstacleParticles[oi];
    delta::core::data::ParticleRecord& obstacle = _data.getParticle(obstacleIndex);
    bool hasAabb = obstacle.getIsMesh() && obstacle.getNumberOfTriangles() > 0 &&
                   !obstacle._xCoordinates.empty();
    iREAL blo[3] = {0, 0, 0}, bhi[3] = {0, 0, 0};
    if (hasAabb)
    {
      const int nv = (int)obstacle._xCoordinates.size();
      blo[0] = bhi[0] = obstacle._xCoordinates[0];
      blo[1] = bhi[1] = obstacle._yCoordinates[0];
      blo[2] = bhi[2] = obstacle._zCoordinates[0];
      for (int i = 1; i < nv; ++i)
      {
        const iREAL x = obstacle._xCoordinates[i];
        const iREAL y = obstacle._yCoordinates[i];
        const iREAL z = obstacle._zCoordinates[i];
        if (x < blo[0]) blo[0] = x; if (x > bhi[0]) bhi[0] = x;
        if (y < blo[1]) blo[1] = y; if (y > bhi[1]) bhi[1] = y;
        if (z < blo[2]) blo[2] = z; if (z > bhi[2]) bhi[2] = z;
      }
    }
    const iREAL obsEps = obstacle.getEpsilon();
    for (std::size_t f = 0; f < freeParticles.size(); ++f)
    {
      const int j = freeParticles[f];
      delta::core::data::ParticleRecord& freeBody = _data.getParticle(j);
      if (hasAabb)
      {
        const iREAL reach = freeBody.getHaloDiameter() + obsEps;
        const iREAL dx = std::max((iREAL)0, std::max(blo[0] - freeBody._centre[0], freeBody._centre[0] - bhi[0]));
        const iREAL dy = std::max((iREAL)0, std::max(blo[1] - freeBody._centre[1], freeBody._centre[1] - bhi[1]));
        const iREAL dz = std::max((iREAL)0, std::max(blo[2] - freeBody._centre[2], freeBody._centre[2] - bhi[2]));
        if (dx*dx + dy*dy + dz*dz > reach*reach) continue;
      }
      if (haloOverlap(obstacle, freeBody, 0.0))
        candidates.push_back(std::pair<int,int>(obstacleIndex, j));
    }
  }
  std::sort(candidates.begin(), candidates.end());
}

void delta::core::Engine::refreshGridHierarchy()
{
  const int n = _data.getNumberOfParticles();
  std::vector<int> freeParticles;
  for (int i = 0; i < n; ++i)
  {
    delta::core::data::ParticleRecord& p = _data.getParticle(i);
    if (!p.getIsObstacle()) freeParticles.push_back(i);
  }
  if (freeParticles.empty()) return;
  std::vector<delta::core::parallel::GridBody> bodies;
  bodies.reserve(freeParticles.size());
  iREAL maxReach = 0.0;
  std::array<iREAL, 3> lo, hi;
  bool validBounds = true;
  for (int d = 0; d < 3; ++d)
  {
    lo[d] = _boundary[d];
    hi[d] = _boundary[3 + d];
    if (!(hi[d] > lo[d])) { validBounds = false; }
  }
  if (!validBounds)
    for (int d = 0; d < 3; ++d) { lo[d] = 1e30; hi[d] = -1e30; }
  for (std::size_t k = 0; k < freeParticles.size(); ++k)
  {
    delta::core::data::ParticleRecord& p = _data.getParticle(freeParticles[k]);
    delta::core::parallel::GridBody b;
    b.pos = p._centre;
    b.vel = p._linearVelocity;
    b.diameter = p.getDiameter();
    b.reach = 0.5 * p.getHaloDiameter();
    if (b.reach > maxReach) { maxReach = b.reach; }
    bodies.push_back(b);
    if (!validBounds)
    {
      for (int d = 0; d < 3; ++d)
      {
        lo[d] = std::min(lo[d], p._centre[d] - p.getRad());
        hi[d] = std::max(hi[d], p._centre[d] + p.getRad());
      }
    }
  }
  delta::core::parallel::GridParams params;
  if (_gridMode == (int)delta::core::data::Meta::GridRegular)
    params.mode = delta::core::parallel::HierarchyMode::Regular;
  else if (_gridMode == (int)delta::core::data::Meta::GridReluctant)
    params.mode = delta::core::parallel::HierarchyMode::Reluctant;
  else
    params.mode = delta::core::parallel::HierarchyMode::Adaptive;
  if (!_gridHierarchy)
    _gridHierarchy.reset(new delta::core::parallel::GridHierarchy(params));
  _gridHierarchy->build(bodies, lo, hi, 2.0 * maxReach);
}

/* Reference all-pairs broad phase. */
void delta::core::Engine::contactDetectionBruteForce()
{
  std::vector<std::pair<int,int> > candidates;
  bruteForceCandidates(candidates);
  evaluateCandidates(candidates);
}

/* Contacting particle-id pairs resolved by the last detection pass. */
std::vector<std::pair<int,int> > delta::core::Engine::getContactPairs()
{
  std::set<std::pair<int,int> > pairs;
  const int n = _data.getNumberOfParticles();
  for (int i = 0; i < n && i < (int)_activeCollisions.size(); ++i)
  {
    if (_activeCollisions[i].empty()) continue;
    const int a = _data.getParticle(i).getGlobalParticleID();
    const std::vector<Collisions>& list = _activeCollisions[i];
    for (std::vector<Collisions>::const_iterator p = list.begin(); p != list.end(); p++)
    {
      const int b = p->_partner.globalParticleID;
      pairs.insert(std::pair<int,int>(std::min(a,b), std::max(a,b)));
    }
  }
  return std::vector<std::pair<int,int> >(pairs.begin(), pairs.end());
}

iREAL delta::core::Engine::getMaxForceMagnitude()
{
  return _maxForceMagnitude;
}

int delta::core::Engine::getBroadphaseRebuildCount()
{
  return _broadphaseRebuildCount;
}

void delta::core::Engine::applyContactStabilityLimit()
{
  const delta::core::ContactParams& p = delta::contact::forces::params();
  iREAL dt = (_configuredDt > 0.0) ? _configuredDt : _state.getStepSize();
  const iREAL kn = p.resolvedNormalStiffness();
  const iREAL fraction = p.stabilityFraction;
  if(kn > 0.0 && fraction > 0.0)
  {
    iREAL bound = std::numeric_limits<iREAL>::infinity();
    for(int i=0; i<(int)_activeCollisions.size(); i++)
    {
      if(_activeCollisions[i].empty()) {continue;}
      const iREAL massA = _data.getParticle(i).getMass();
      const iREAL invA = (std::isfinite(massA) && massA > 0.0) ? 1.0 / massA : 0.0;
      for(std::size_t c=0; c<_activeCollisions[i].size(); c++)
      {
        const iREAL massB = _activeCollisions[i][c]._partner.mass;
        const iREAL invB = (std::isfinite(massB) && massB > 0.0) ? 1.0 / massB : 0.0;
        const iREAL invSum = invA + invB;
        if(!(invSum > 0.0)) {continue;}
        const iREAL mEff = 1.0 / invSum;
        const iREAL localBound = delta::core::contactStabilityStep(kn, mEff, fraction);
        if(std::isfinite(localBound) && localBound < bound) {bound = localBound;}
      }
    }
    if(std::isfinite(bound) && bound > 0.0 && bound < dt) {dt = bound;}
  }
  _state.setStepSize(dt);
}

void delta::core::Engine::deriveForces()
{
  //Reported max is per force pass, otherwise it stays at the widest value ever
  //seen and a diverging step is masked.
  _maxForceMagnitude = 0.0;

  applyContactStabilityLimit();

  const int numberOfParticles = _data.getNumberOfParticles();

  /* Persistent tangential history is advanced once per contact, serially in
   * cache order, before the parallel force loop reads it. The force loop then
   * never writes the cache, so thread count cannot affect the result. */
  if (delta::contact::forces::params().frictionLaw ==
      delta::core::ContactLaw::PersistentTangentialSpring)
  {
    _contactCache.updateHistory(_data.getAll(), _state.getStepSize());
    _contactCache.applyToActiveCollisions(_activeCollisions);
  }

  // Forces are parallel over particles: a thread writes only its own particle's
  // velocities, and the partner data it reads is the snapshot the collision
  // list stores (Collisions::_copyOfPartnerParticle), not the live record, so
  // no thread can observe another thread's update. Per-pass magnitudes are
  // collected and max'ed serially to keep the reduction exact.
  std::vector<iREAL> magnitudes(numberOfParticles, 0.0);

  DELTA_OMP_PARALLEL_FOR_IF(_data.getNumberOfParticles() >= delta::core::parallel::kForkJoinGrain)
  for(int i=0; i<numberOfParticles; i++)
  {
		delta::core::data::ParticleRecord& particle = _data.getParticle(i);

		//if value doesn't exist in map - no collision - skip particle
		//find() rather than operator[]: a default insertion here would race.
		if (i >= (int)_activeCollisions.size() || _activeCollisions[i].empty()) {continue;}

		iREAL force[3]  = {0.0,0.0,0.0};
		iREAL torque[3] = {0.0,0.0,0.0};

		//collisions with partner particles
		for(std::vector<Collisions>::iterator p = _activeCollisions[i].begin();
							p != _activeCollisions[i].end();
							p++)
		{
			iREAL rforce[3]  = {0.0,0.0,0.0};
			iREAL rtorque[3] = {0.0,0.0,0.0};

			delta::contact::forces::getContactsForces(
						 p->_contactPoints,
						 particle._centreOfMass.data(),
						 particle._refCentreOfMass.data(),
						 particle._angularVelocity.data(),
						 particle._refAngularVelocity.data(),
						 particle._linearVelocity.data(),
						 particle.getMass(),
						 particle.getInverse().data(),
						 particle._orientation.data(),
						 int(particle.getMaterial()),
						 p->_partner.centreOfMass.data(),
						 p->_partner.refCentreOfMass.data(),
						 p->_partner.angularVelocity.data(),
						 p->_partner.refAngularVelocity.data(),
						 p->_partner.linearVelocity.data(),
						 p->_partner.mass,
						 p->_partner.inverse.data(),
						 p->_partner.orientation.data(),
						 p->_partner.material,
						 rforce, rtorque,
						 (_collisionModel == CollisionModel::Sphere));

			force[0] += rforce[0];
			force[1] += rforce[1];
			force[2] += rforce[2];

			torque[0] += rtorque[0];
			torque[1] += rtorque[1];
			torque[2] += rtorque[2];
		}

		iREAL magnitude = std::sqrt(force[0]*force[0]+force[1]*force[1]+force[2]*force[2]);
		magnitudes[i] = magnitude;

		if(!particle.getIsObstacle())
		{
			particle._linearVelocity[0] += _state.getStepSize() * (force[0] / particle.getMass());
			particle._linearVelocity[1] += _state.getStepSize() * (force[1] / particle.getMass());
			particle._linearVelocity[2] += _state.getStepSize() * (force[2] / particle.getMass());

			delta::dynamics::updateAngular(
				particle._refAngularVelocity.data(),
				particle._orientation.data(),
				particle.getInertia().data(),
				particle.getInverse().data(),
				torque, _state.getStepSize()
			);
		}
  }

  for(int i=0; i<numberOfParticles; i++)
  {
	if(magnitudes[i] > _maxForceMagnitude) {_maxForceMagnitude = magnitudes[i];}
  }
}

void delta::core::Engine::updatePosition()
{
  /* A body held against a wall by gravity approaches at |g_axis|*dt every
   * step. Restitution on that approach would chatter and damp tangential
   * velocity by 0.9 per step, so an approach no faster than two gravity steps
   * along that wall's normal (or 1e-3 m/s when that axis has no gravity) is
   * treated as resting. Computing the threshold per axis matters for oblique
   * gravity: a wall with no gravity component must still treat a 5 mm/s
   * normal impact as an impact. */
  for(unsigned i=0; i<_data.getNumberOfParticles(); i++)
  {
		delta::core::data::ParticleRecord& particle = _data.getParticle(i);

		if(particle.getIsObstacle()) continue;

		particle._linearVelocity[0] += _state.getStepSize()*_gravity[0];
		particle._linearVelocity[1] += _state.getStepSize()*_gravity[1];
		particle._linearVelocity[2] += _state.getStepSize()*_gravity[2];

		particle._centre[0] += _state.getStepSize()*particle._linearVelocity[0];
		particle._centre[1] += _state.getStepSize()*particle._linearVelocity[1];
		particle._centre[2] += _state.getStepSize()*particle._linearVelocity[2];

		particle._centreOfMass[0] += _state.getStepSize()*particle._linearVelocity[0];
		particle._centreOfMass[1] += _state.getStepSize()*particle._linearVelocity[1];
		particle._centreOfMass[2] += _state.getStepSize()*particle._linearVelocity[2];

		/* AABB walls from _boundary: same repulsion rule as the thesis reference
		 * ContactDynamics::applyWalls (normal restitution, tangential damping).
		 * The position is clamped to the face on the bounding radius and the
		 * normal velocity is reflected, so a body cannot cross or be pulled into
		 * the wall. Approaches at or below wallRestSpeed are resting contacts:
		 * normal velocity zeroed, no impulse and no tangential damping; faster
		 * approaches are real impacts and keep the restitution, impulse and
		 * one-time tangential damping. */
		const iREAL wallRadius = particle.getRad();
		for(int axis=0; axis<3; axis++)
		{
		  const iREAL lo = _boundary[axis];
		  const iREAL hi = _boundary[3+axis];
		  if(!(hi > lo)) {continue;}
		  const iREAL rr = std::min(wallRadius, 0.5 * (hi - lo));
		  const iREAL wallRestSpeed = std::max(
		      1e-3, 2.0 * std::fabs(_gravity[axis]) * _state.getStepSize());
		  /* Tangential damping only when the normal velocity is actually
		   * reflected this step: a body resting or sliding along the wall must
		   * keep its tangential velocity instead of losing 10% of it every
		   * step. The wall response also acts as an impulse of magnitude
		   * m*|dv|/dt, tracked like contact forces. */
		  if(particle._centre[axis] - rr < lo)
		  {
		    const iREAL target = lo + rr;
		    const iREAL shift = target - particle._centre[axis];
		    particle._centre[axis] = target;
		    particle._centreOfMass[axis] += shift;
		    if(particle._linearVelocity[axis] < 0.0)
		    {
		      const iREAL vIn = particle._linearVelocity[axis];
		      if(-vIn <= wallRestSpeed)
		      {
		        particle._linearVelocity[axis] = 0.0;
		      }
		      else
		      {
		        // |(-0.5 v) - v| = 1.5|v| for v < 0.
		        const iREAL impulse = particle.getMass() * 1.5 * (-vIn) / _state.getStepSize();
		        particle._linearVelocity[axis] = -0.5 * vIn;
		        if(impulse > _maxForceMagnitude) {_maxForceMagnitude = impulse;}
		        for(int k=0; k<3; k++)
		          if(k != axis) {particle._linearVelocity[k] *= 0.9;}
		      }
		    }
		  }
		  else if(particle._centre[axis] + rr > hi)
		  {
		    const iREAL target = hi - rr;
		    const iREAL shift = target - particle._centre[axis];
		    particle._centre[axis] = target;
		    particle._centreOfMass[axis] += shift;
		    if(particle._linearVelocity[axis] > 0.0)
		    {
		      const iREAL vIn = particle._linearVelocity[axis];
		      if(vIn <= wallRestSpeed)
		      {
		        particle._linearVelocity[axis] = 0.0;
		      }
		      else
		      {
		        // |(-0.5 v) - v| = 1.5|v| for v > 0.
		        const iREAL impulse = particle.getMass() * 1.5 * vIn / _state.getStepSize();
		        particle._linearVelocity[axis] = -0.5 * vIn;
		        if(impulse > _maxForceMagnitude) {_maxForceMagnitude = impulse;}
		        for(int k=0; k<3; k++)
		          if(k != axis) {particle._linearVelocity[k] *= 0.9;}
		      }
		    }
		  }
		}

		const int numberOfVertices = particle.getNumberOfTriangles()*3;
		const bool hasAngular = particle._refAngularVelocity[0] != 0.0 ||
		                        particle._refAngularVelocity[1] != 0.0 ||
		                        particle._refAngularVelocity[2] != 0.0;
		if (numberOfVertices > 0 || hasAngular)
		{
			delta::dynamics::updateRotationMatrix(
				particle._angularVelocity.data(),
				particle._refAngularVelocity.data(),
				particle._orientation.data(), 
				_state.getStepSize()
			);
		}
		if (numberOfVertices > 0)
		{
			#if DELTA_OMP
			#pragma omp parallel for if(numberOfVertices > 1024)
			#endif
			for(int j=0; j<numberOfVertices; j++)
			{
				delta::dynamics::updateVertices(
					&particle._xCoordinates.data()[j],
					&particle._yCoordinates.data()[j],
					&particle._zCoordinates.data()[j],
					&particle._refxCoordinates.data()[j],
					&particle._refyCoordinates.data()[j],
					&particle._refzCoordinates.data()[j],
					particle._orientation.data(),
					particle._centreOfMass.data(),
					particle._refCentreOfMass.data()
				);
			}
		}
  }
}

std::vector<delta::core::data::ParticleRecord>& delta::core::Engine::getParticleRecords()
{
  return _data.getAll();
}

void delta::core::Engine::plot(std::string path)
{
  if(_plot == delta::core::data::Meta::Plot::EveryIteration)
  {
	delta::core::io::writeParticleGeometryToVTK(path, _state.getCurrentStepIteration(), _data.getAll());
  }
}
