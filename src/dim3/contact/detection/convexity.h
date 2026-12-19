/*
 * Load-time convexity classification for a closed triangle mesh.
 *
 * A mesh is classified as convex when it is a closed, connected manifold with
 * consistently wound triangles (every undirected edge is shared by exactly two
 * triangles in opposite directions) and every vertex lies on the inner side of
 * every face plane. The latter is equivalent to the mesh being the convex hull
 * of its vertices, without requiring the hull to be built.
 *
 * This file is part of Delta and is distributed under the MIT license.
 */

#ifndef delta_dim3_contact_detection_convexity_h
#define delta_dim3_contact_detection_convexity_h

#include "core/algo.h"

#include <vector>

namespace delta {
namespace contact {
namespace detection {

struct ConvexMeshInfo
{
  bool closed = false;             /* every edge has exactly two half-edges and the mesh is one connected shell */
  bool consistentWinding = false;  /* the two half-edges of each edge run in opposite directions */
  bool degenerate = false;         /* repeated indices, zero-area face, or zero volume */
  bool convex = false;             /* closed + consistent + every face plane supports all vertices */
  std::vector<int> hullVertices;   /* indices of vertices on the convex hull boundary (sorted) */
};

/* Vertices are interleaved xyz with stride 3; triangles are 3 indices per face. */
ConvexMeshInfo classifyConvexMesh(const std::vector<iREAL>& vertices,
                                  const std::vector<int>& triangles);

}  // namespace detection
}  // namespace contact
}  // namespace delta

#endif  // delta_dim3_contact_detection_convexity_h
