/*
 * Narrowphase between convex vertex sets: support mapping, GJK distance and
 * EPA penetration depth.
 *
 * Points are plain std::array<iREAL,3> values; bodies are vertex sets, so any
 * convex polyhedron (tetrahedron, box, icosahedron, ...) is supported without
 * topology. The normal convention matches delta::contact::contactpoint: it
 * points from body B toward body A, i.e. translating A along +normal by `depth`
 * resolves an overlap.
 *
 * This file is part of Delta and is distributed under the MIT license.
 */

#ifndef delta_dim3_contact_detection_convex_narrowphase_h
#define delta_dim3_contact_detection_convex_narrowphase_h

#include "core/algo.h"

#include <array>
#include <vector>

namespace delta {
namespace contact {
namespace detection {

using Point3 = std::array<iREAL, 3>;

struct ConvexBody
{
  std::vector<Point3> vertices;
};

/* Interleaved xyz with stride 3. */
ConvexBody makeConvexBody(const std::vector<iREAL>& xyz);

/* Structure-of-arrays geometry. `count` is the number of vertices pointed to
 * by each array, NOT the number of triangles (a triangle soup has 3 vertices
 * per triangle). */
ConvexBody makeConvexBody(const iREAL* x, const iREAL* y, const iREAL* z, int count);

/* Triangle-soup convenience: x, y, z each contain `numTriangles * 3` vertices
 * (three corners per triangle, e.g. straight from the triangle kernels). */
ConvexBody makeConvexBodyFromTriangles(const iREAL* x, const iREAL* y,
                                       const iREAL* z, int numTriangles);

/* Vertex of `body` maximising dot(vertex, direction). Returns zero for an
 * empty body. */
Point3 supportPoint(const ConvexBody& body, const Point3& direction);

struct ConvexContact
{
  bool intersecting = false;  /* touching or overlapping (GJK reached the origin) */
  bool touching = false;      /* intersecting with zero penetration depth */
  iREAL distance = 0;         /* closest-point distance when separated, 0 otherwise */
  iREAL depth = 0;            /* nonnegative penetration depth, 0 when separated/touching */
  Point3 pointA = {{0, 0, 0}}; /* witness point on A */
  Point3 pointB = {{0, 0, 0}}; /* witness point on B */
  Point3 normal = {{0, 0, 0}}; /* unit vector from B toward A */
};

/* GJK only: closest points and distance. When the bodies touch or overlap,
 * intersecting is set, distance is zero, touching stays false (GJK cannot
 * measure penetration) and normal is a best-effort unit direction (EPA is not
 * run here). */
ConvexContact gjkDistance(const ConvexBody& a, const ConvexBody& b);

/* GJK followed by EPA when the bodies intersect: closest points and distance
 * for separated bodies, signed depth and unit normal for overlapping ones.
 * Touching and degenerate configurations report depth == 0 with a unit normal.
 *
 * Contact/touch classification has an offset-relative floor: a body-relative
 * term (1e-10 * characteristic body diameter, independent of world offset)
 * plus a coordinate-cancellation term (8 * epsilon * max vertex distance from
 * the origin, ~3e-7 at offset 1e8 and ~3e-6 at offset 1e9 for doubles). Gaps
 * below this floor are reported as touching; the floor is not scaled by the
 * world offset itself, so representable small gaps (e.g. 1e-5 at 1e9) remain
 * separated. */
ConvexContact convexContact(const ConvexBody& a, const ConvexBody& b);

}  // namespace detection
}  // namespace contact
}  // namespace delta

#endif  // delta_dim3_contact_detection_convex_narrowphase_h
