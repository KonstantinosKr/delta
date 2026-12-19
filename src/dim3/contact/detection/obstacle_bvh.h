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

#ifndef DELTA_CONTACT_DETECTION_OBSTACLE_BVH_H_
#define DELTA_CONTACT_DETECTION_OBSTACLE_BVH_H_

#include "dim3/contact/detection/tri_bvh.h"
#include <vector>

namespace delta {
  namespace contact {
    namespace detection {

      /*
       * One static BVH over the triangles of many obstacle/wall meshes.
       *
       * Usage: addMesh(...) for each mesh, then build(), then query. Triangle
       * ids returned by queries are global across all added meshes; use
       * meshOf()/localTriangleOf() to map back to the source mesh triangle.
       *
       * querySphere(c, r) is an exact superset of triangles whose AABB
       * overlaps the sphere's AABB, hence a superset of triangles actually
       * touching the sphere. Calling query after addMesh without build() again
       * returns nothing. The index owns copies of the vertex arrays.
       */
      class ObstacleBvh
      {
      public:
        ObstacleBvh();

        void clear();

        /*
         * Copies numTriangles (3 * numTriangles points per coordinate array)
         * and returns the assigned mesh id. Mesh ids are 0, 1, 2, ... in call
         * order. Invalid input (null pointers or n <= 0) adds an empty mesh.
         */
        int addMesh(const iREAL* x, const iREAL* y, const iREAL* z,
                    int numTriangles);

        void build();

        bool empty() const { return triMesh_.empty(); }
        int numMeshes() const { return numMeshes_; }
        int numTriangles() const { return static_cast<int>(triMesh_.size()); }

        /* Appends global triangle ids whose AABB overlaps box. */
        void queryAabb(const BvhAabb& box, std::vector<int>& out) const;

        /* Appends global triangle ids whose AABB overlaps the sphere's AABB. */
        void querySphere(const iREAL center[3], iREAL radius,
                         std::vector<int>& out) const;

        int meshOf(int triangle) const;
        int localTriangleOf(int triangle) const;
        const BvhAabb& triangleAabb(int triangle) const
        {
          return bvh_.triangleAabb(triangle);
        }

      private:
        std::vector<iREAL> x_;
        std::vector<iREAL> y_;
        std::vector<iREAL> z_;
        std::vector<int> triMesh_;
        std::vector<int> triLocal_;
        int numMeshes_;
        bool built_;
        TriBvh bvh_;
      };

    } /* namespace detection */
  } /* namespace contact */
} /* namespace delta */

#endif /* DELTA_CONTACT_DETECTION_OBSTACLE_BVH_H_ */
