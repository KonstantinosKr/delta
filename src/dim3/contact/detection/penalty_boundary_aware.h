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

#ifndef DELTA_DIM3_CONTACT_DETECTION_PENALTY_BOUNDARY_AWARE_H
#define DELTA_DIM3_CONTACT_DETECTION_PENALTY_BOUNDARY_AWARE_H

#include "dim3/contact/contactpoint.h"
#include <vector>

namespace delta {
  namespace contact {
	namespace detection {

	  /*
	   * Penalty contact detection with an exact boundary-feature fallback.
	   *
	   * The iterative penalty solver is used when its interior solution is
	   * certified. Otherwise the triangle pair is solved by exact closest
	   * features: vertex-face, edge-edge, and a 2D coplanar/parallel-face
	   * solver. The minimum is selected with deterministic witnesses.
	   */

	  // Per-pair helper. Returns true when the certified penalty/interior
	  // solution was used, false when the exact feature solver produced the
	  // closest points PA on triangle A and PB on triangle B.
	  bool penaltyBoundaryAwareSolver(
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
		iREAL&          zPB);

	  /**
	   * Exact closest points for coplanar / parallel triangle pairs: both
	   * triangles are projected into a 2D orthonormal frame on A's plane, the
	   * 2D closest-feature solve runs there and the witnesses are lifted back
	   * to the 3D planes. Returns false when either triangle is degenerate or
	   * the normals are not parallel within tolerance - the caller should use
	   * bfSolver in that case. This is the 2D fast path used by hybrid2d's
	   * fallback (no Newton, no bf 15-case evaluation).
	   */
	  bool coplanarParallelSolver(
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
		iREAL&          zPB);

	  /**
	   * SIMD block version of coplanarParallelSolver: one triangle A, up to
	   * kSimdLanes consecutive triangles B from per-vertex SoA arrays (triangle
	   * t at [3t], lanes b0..b0+lanes-1 share A's projection basis). ok[l] is
	   * false when lane l is degenerate or not parallel within tolerance - the
	   * caller must fall back to bfSolver for that lane. Distances agree with
	   * the scalar path to FP tolerance; witnesses may differ (2D solve is
	   * branchless).
	   */
	  void coplanarParallelSolverBlock(
		const iREAL*    xCoordinatesOfTriangleA,
		const iREAL*    yCoordinatesOfTriangleA,
		const iREAL*    zCoordinatesOfTriangleA,

		const iREAL*    xCoordinatesOfTrianglesB,
		const iREAL*    yCoordinatesOfTrianglesB,
		const iREAL*    zCoordinatesOfTrianglesB,
		int             b0,
		int             lanes,

		iREAL*          xPA,
		iREAL*          yPA,
		iREAL*          zPA,
		iREAL*          xPB,
		iREAL*          yPB,
		iREAL*          zPB,
		bool*           ok);

	  // Same parameter/result shape as penalty(): SoA triangle meshes,
	  // triangle counts, epsilons, friction flags and particle ids.
	  std::vector<contactpoint> penaltyBoundaryAware(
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
		const int       particleB);
	}
  }
}

#endif
