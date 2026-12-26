/*
 * Shared post-narrowphase contact manifold builder.
 *
 * Narrowphase kernels emit one contact point per triangle pair (mesh paths) or
 * one convex GJK/EPA contact per body pair. Face-face contacts are expanded
 * here into a clipped polygon manifold of up to four points using
 * Sutherland-Hodgman clipping, while vertex/edge/sphere contacts stay
 * single-point. The same code also fills the per-contact manifold metadata:
 * body-local anchors, feature identity, manifold grouping and the active point
 * count used to normalise the contact law.
 *
 * This file is part of Delta and is distributed under the MIT license.
 */

#ifndef DELTA_CONTACT_MANIFOLD_H_
#define DELTA_CONTACT_MANIFOLD_H_

#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/convex_narrowphase.h"

#include <vector>

namespace delta {
namespace contact {
namespace detection {

/* Read-only view of one body for the manifold builder. Mesh triangle arrays are
 * optional (a sphere leaves them null); a convex body is set on the convex
 * GJK/EPA path; centre of mass and orientation are used to express the local
 * anchors in the body frame. */
struct ContactBodyView
{
  const iREAL* x = nullptr;
  const iREAL* y = nullptr;
  const iREAL* z = nullptr;
  int numTriangles = 0;
  int globalId = 0;
  const ConvexBody* convex = nullptr;
  const iREAL* centreOfMass = nullptr;  /* world-space COM */
  const iREAL* orientation = nullptr;   /* column-major world rotation */
};

enum class ManifoldSource
{
  MeshTriangles,
  ConvexSupport
};

/* Rebuild `contacts` (in place) into manifold groups. Safe to call for every
 * BodySpec pair: sphere/vertex/edge contacts pass through as single points with
 * metadata filled in. Deterministic: no shared state is touched. */
void buildContactManifolds(std::vector<contactpoint>& contacts,
                           const ContactBodyView& bodyA,
                           const ContactBodyView& bodyB,
                           ManifoldSource source = ManifoldSource::MeshTriangles);

}  // namespace detection
}  // namespace contact
}  // namespace delta

#endif  // DELTA_CONTACT_MANIFOLD_H_
