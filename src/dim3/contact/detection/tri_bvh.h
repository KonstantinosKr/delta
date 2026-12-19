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

#ifndef DELTA_CONTACT_DETECTION_TRI_BVH_H_
#define DELTA_CONTACT_DETECTION_TRI_BVH_H_

#include "core/algo.h"
#include <vector>

namespace delta {
  namespace contact {
    namespace detection {

      /* Axis-aligned bounds in the same coordinate space as the triangle soup. */
      struct BvhAabb
      {
        iREAL lo[3];
        iREAL hi[3];
      };

      /* Inclusive overlap: touching faces/edges/vertices count as overlapping. */
      inline bool bvhAabbOverlap(const BvhAabb& a, const BvhAabb& b)
      {
        return a.lo[0] <= b.hi[0] && b.lo[0] <= a.hi[0] &&
               a.lo[1] <= b.hi[1] && b.lo[1] <= a.hi[1] &&
               a.lo[2] <= b.hi[2] && b.lo[2] <= a.hi[2];
      }

      /* A pair of triangle indices, one from each tree, whose AABBs overlap. */
      struct TriPair
      {
        int triangleA;
        int triangleB;
      };

      /*
       * Static AABB BVH over a triangle soup.
       *
       * Triangles are the repo's SoA convention: triangle t is the three
       * consecutive points x/y/z[3t + 0..2], t in [0, numTriangles).
       * Nodes live in one flat array; leaves hold up to kLeafSize triangles.
       * Bounds are exact unions of the stored per-triangle AABBs, so a leaf
       * overlap test is the exact triangle-AABB test (no false negatives).
       *
       * Limitations: static, no refit/transform; rebuild from scratch after the
       * soup moves (not needed for static obstacles).
       */
      class TriBvh
      {
      public:
        TriBvh();

        /* Replaces any existing tree. Null pointers or n <= 0 produce an empty tree. */
        void build(const iREAL* x, const iREAL* y, const iREAL* z, int numTriangles);
        void clear();

        bool empty() const { return nodes_.empty(); }
        int numTriangles() const { return static_cast<int>(bounds_.size()); }
        const BvhAabb& triangleAabb(int triangle) const { return bounds_[triangle]; }

        /* Appends all triangle indices whose AABB overlaps box. */
        void queryAabb(const BvhAabb& box, std::vector<int>& out) const;

        /* Appends every pair (a, b) with overlapping triangle AABBs. */
        void queryPairs(const TriBvh& other, std::vector<TriPair>& out) const;

      private:
        struct Node
        {
          BvhAabb box;
          int left;   // child node index, -1 for leaf
          int right;
          int first;  // leaf range in order_, unused for internal
          int count;  // > 0 for leaf, 0 for internal
        };

        int buildNode(int first, int count, const std::vector<iREAL>& centroid);
        void queryPairsNode(int nodeA, const TriBvh& other, int nodeB,
                            std::vector<TriPair>& out) const;

        std::vector<Node> nodes_;
        std::vector<int> order_;        // triangle indices in leaf order
        std::vector<BvhAabb> bounds_;   // indexed by original triangle index
      };

      /* Reusable box around a sphere (or any point + halo radius). */
      inline BvhAabb bvhSphereAabb(const iREAL center[3], iREAL radius)
      {
        const iREAL r = radius > 0 ? radius : 0;
        BvhAabb box;
        for (int d = 0; d < 3; ++d) {
          box.lo[d] = center[d] - r;
          box.hi[d] = center[d] + r;
        }
        return box;
      }

    } /* namespace detection */
  } /* namespace contact */
} /* namespace delta */

#endif /* DELTA_CONTACT_DETECTION_TRI_BVH_H_ */
