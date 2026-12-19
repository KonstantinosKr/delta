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

#include "dim3/contact/detection/obstacle_bvh.h"

namespace delta {
  namespace contact {
    namespace detection {

      ObstacleBvh::ObstacleBvh()
        : numMeshes_(0), built_(false)
      {
      }

      void ObstacleBvh::clear()
      {
        x_.clear();
        y_.clear();
        z_.clear();
        triMesh_.clear();
        triLocal_.clear();
        numMeshes_ = 0;
        built_ = false;
        bvh_.clear();
      }

      int ObstacleBvh::addMesh(const iREAL* x, const iREAL* y, const iREAL* z,
                               int numTriangles)
      {
        const int meshId = numMeshes_++;
        built_ = false;
        if (x == 0 || y == 0 || z == 0 || numTriangles <= 0)
          return meshId;

        const int firstPoint = 3 * numTriangles;
        x_.insert(x_.end(), x, x + firstPoint);
        y_.insert(y_.end(), y, y + firstPoint);
        z_.insert(z_.end(), z, z + firstPoint);
        for (int t = 0; t < numTriangles; ++t)
        {
          triMesh_.push_back(meshId);
          triLocal_.push_back(t);
        }
        return meshId;
      }

      void ObstacleBvh::build()
      {
        const int n = static_cast<int>(triMesh_.size());
        if (n == 0)
          bvh_.clear();
        else
          bvh_.build(x_.data(), y_.data(), z_.data(), n);
        built_ = true;
      }

      void ObstacleBvh::queryAabb(const BvhAabb& box,
                                  std::vector<int>& out) const
      {
        if (!built_)
          return;
        bvh_.queryAabb(box, out);
      }

      void ObstacleBvh::querySphere(const iREAL center[3], iREAL radius,
                                    std::vector<int>& out) const
      {
        if (!built_ || center == 0)
          return;
        const BvhAabb box = bvhSphereAabb(center, radius);
        bvh_.queryAabb(box, out);
      }

      int ObstacleBvh::meshOf(int triangle) const
      {
        if (triangle < 0 || triangle >= static_cast<int>(triMesh_.size()))
          return -1;
        return triMesh_[triangle];
      }

      int ObstacleBvh::localTriangleOf(int triangle) const
      {
        if (triangle < 0 || triangle >= static_cast<int>(triMesh_.size()))
          return -1;
        return triLocal_[triangle];
      }

    } /* namespace detection */
  } /* namespace contact */
} /* namespace delta */
