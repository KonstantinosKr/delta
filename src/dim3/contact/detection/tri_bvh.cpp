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

#include "dim3/contact/detection/tri_bvh.h"

#include <algorithm>

namespace delta {
  namespace contact {
    namespace detection {

      namespace {
        const int kLeafSize = 4;
        const int kMaxQueryStack = 64;  // median split halves count: depth <= 32
      }

      TriBvh::TriBvh()
      {
      }

      void TriBvh::clear()
      {
        nodes_.clear();
        order_.clear();
        bounds_.clear();
      }

      void TriBvh::build(const iREAL* x, const iREAL* y, const iREAL* z,
                         int numTriangles)
      {
        clear();
        if (x == 0 || y == 0 || z == 0 || numTriangles <= 0)
          return;

        const int n = numTriangles;
        bounds_.resize(n);
        order_.resize(n);
        std::vector<iREAL> centroid(3 * n);
        for (int t = 0; t < n; ++t)
        {
          const int p = 3 * t;
          BvhAabb& b = bounds_[t];
          for (int d = 0; d < 3; ++d)
          {
            b.lo[d] = b.hi[d] = 0.0;
          }
          b.lo[0] = b.hi[0] = x[p];
          b.lo[1] = b.hi[1] = y[p];
          b.lo[2] = b.hi[2] = z[p];
          for (int v = 1; v < 3; ++v)
          {
            const iREAL vx = x[p + v];
            const iREAL vy = y[p + v];
            const iREAL vz = z[p + v];
            if (vx < b.lo[0]) b.lo[0] = vx;
            if (vx > b.hi[0]) b.hi[0] = vx;
            if (vy < b.lo[1]) b.lo[1] = vy;
            if (vy > b.hi[1]) b.hi[1] = vy;
            if (vz < b.lo[2]) b.lo[2] = vz;
            if (vz > b.hi[2]) b.hi[2] = vz;
          }
          centroid[3 * t + 0] = 0.5 * (b.lo[0] + b.hi[0]);
          centroid[3 * t + 1] = 0.5 * (b.lo[1] + b.hi[1]);
          centroid[3 * t + 2] = 0.5 * (b.lo[2] + b.hi[2]);
          order_[t] = t;
        }

        nodes_.reserve(2 * static_cast<std::size_t>(n));
        buildNode(0, n, centroid);
      }

      int TriBvh::buildNode(int first, int count,
                            const std::vector<iREAL>& centroid)
      {
        const int nodeIndex = static_cast<int>(nodes_.size());
        nodes_.push_back(Node());

        BvhAabb box = bounds_[order_[first]];
        for (int i = 1; i < count; ++i)
        {
          const BvhAabb& b = bounds_[order_[first + i]];
          for (int d = 0; d < 3; ++d)
          {
            if (b.lo[d] < box.lo[d]) box.lo[d] = b.lo[d];
            if (b.hi[d] > box.hi[d]) box.hi[d] = b.hi[d];
          }
        }
        nodes_[nodeIndex].box = box;
        nodes_[nodeIndex].left = -1;
        nodes_[nodeIndex].right = -1;
        nodes_[nodeIndex].first = first;
        nodes_[nodeIndex].count = count;

        if (count <= kLeafSize)
          return nodeIndex;

        int axis = 0;
        iREAL span = box.hi[0] - box.lo[0];
        if (box.hi[1] - box.lo[1] > span) { axis = 1; span = box.hi[1] - box.lo[1]; }
        if (box.hi[2] - box.lo[2] > span) { axis = 2; }

        const int mid = count / 2;
        std::nth_element(order_.begin() + first, order_.begin() + first + mid,
                         order_.begin() + first + count,
                         [&](int a, int b) {
                           return centroid[3 * a + axis] < centroid[3 * b + axis];
                         });

        const int left = buildNode(first, mid, centroid);
        const int right = buildNode(first + mid, count - mid, centroid);
        nodes_[nodeIndex].left = left;
        nodes_[nodeIndex].right = right;
        nodes_[nodeIndex].count = 0;
        return nodeIndex;
      }

      void TriBvh::queryAabb(const BvhAabb& box, std::vector<int>& out) const
      {
        if (nodes_.empty())
          return;

        int stack[kMaxQueryStack];
        int sp = 0;
        stack[sp++] = 0;
        while (sp > 0)
        {
          const Node& node = nodes_[stack[--sp]];
          if (!bvhAabbOverlap(node.box, box))
            continue;
          if (node.count > 0)
          {
            for (int i = 0; i < node.count; ++i)
            {
              const int tri = order_[node.first + i];
              if (bvhAabbOverlap(bounds_[tri], box))
                out.push_back(tri);
            }
          }
          else
          {
            stack[sp++] = node.left;
            stack[sp++] = node.right;
          }
        }
      }

      void TriBvh::queryPairsNode(int nodeA, const TriBvh& other, int nodeB,
                                  std::vector<TriPair>& out) const
      {
        const Node& a = nodes_[nodeA];
        const Node& b = other.nodes_[nodeB];
        if (!bvhAabbOverlap(a.box, b.box))
          return;

        if (a.count > 0 && b.count > 0)
        {
          for (int i = 0; i < a.count; ++i)
          {
            const int triA = order_[a.first + i];
            for (int j = 0; j < b.count; ++j)
            {
              const int triB = other.order_[b.first + j];
              if (bvhAabbOverlap(bounds_[triA], other.bounds_[triB]))
              {
                TriPair pair;
                pair.triangleA = triA;
                pair.triangleB = triB;
                out.push_back(pair);
              }
            }
          }
          return;
        }

        if (a.count > 0)
        {
          queryPairsNode(nodeA, other, b.left, out);
          queryPairsNode(nodeA, other, b.right, out);
        }
        else if (b.count > 0)
        {
          queryPairsNode(a.left, other, nodeB, out);
          queryPairsNode(a.right, other, nodeB, out);
        }
        else
        {
          queryPairsNode(a.left, other, b.left, out);
          queryPairsNode(a.left, other, b.right, out);
          queryPairsNode(a.right, other, b.left, out);
          queryPairsNode(a.right, other, b.right, out);
        }
      }

      void TriBvh::queryPairs(const TriBvh& other, std::vector<TriPair>& out) const
      {
        if (nodes_.empty() || other.nodes_.empty())
          return;
        queryPairsNode(0, other, 0, out);
      }

    } /* namespace detection */
  } /* namespace contact */
} /* namespace delta */
