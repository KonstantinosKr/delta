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

#ifndef delta_dim3_contact_detection_coplanar
#define delta_dim3_contact_detection_coplanar

#include <cmath>
#include "core/algo.h"

/* Coplanar triangle pairs make the penalty objective flat along the shared
 * plane: Newton has no unique closest point and wastes its iteration budget.
 * Detect them before Newton and let the caller fall back to brute force.
 *
 * Both tests are scale-relative. Normals are unit face normals, so
 * |nA x nB| = sin(angle between faces) is dimensionless (opposite winding has
 * the same magnitude). The plane offset is divided by sqrt(s2), the mean edge
 * length of the two triangles, so the test behaves the same at any scale. */
namespace delta {
  namespace contact {
    namespace detection {
      namespace coplanar {
        constexpr iREAL kNormalParallelTol = 1e-6;
        constexpr iREAL kPlaneOffsetTol = 1e-6;
        /* Same cutoff as the penalty solver's degenerate-area guard. */
        constexpr iREAL kDegenerateSin2Tol = 1e-24;

        inline bool unitFaceNormal(const iREAL u[3], const iREAL v[3],
                                   iREAL n[3]) {
          const iREAL lu2 = DOT(u, u);
          const iREAL lv2 = DOT(v, v);
          if (!(lu2 > 0.0) || !(lv2 > 0.0)) return false;
          const iREAL lu = std::sqrt(lu2);
          const iREAL lv = std::sqrt(lv2);
          const iREAL ux = u[0] / lu, uy = u[1] / lu, uz = u[2] / lu;
          const iREAL vx = v[0] / lv, vy = v[1] / lv, vz = v[2] / lv;
          n[0] = uy * vz - uz * vy;
          n[1] = uz * vx - ux * vz;
          n[2] = ux * vy - uy * vx;
          const iREAL n2 = DOT(n, n);
          if (!(n2 > kDegenerateSin2Tol)) return false;
          const iREAL len = std::sqrt(n2);
          n[0] /= len;
          n[1] /= len;
          n[2] /= len;
          return true;
        }

        /* A0/B0 are the first vertices of each triangle; BA/CA and ED/FD the
         * two edge vectors from them, s2 the mean squared edge length. */
        inline bool isCoplanar(const iREAL BA[3], const iREAL CA[3],
                               const iREAL ED[3], const iREAL FD[3],
                               const iREAL A0[3], const iREAL B0[3],
                               iREAL s2) {
          if (!(s2 > 0.0) || !(s2 == s2)) return false;
          iREAL nA[3], nB[3];
          if (!unitFaceNormal(BA, CA, nA) || !unitFaceNormal(ED, FD, nB))
            return false;
          const iREAL cx = nA[1] * nB[2] - nA[2] * nB[1];
          const iREAL cy = nA[2] * nB[0] - nA[0] * nB[2];
          const iREAL cz = nA[0] * nB[1] - nA[1] * nB[0];
          if (cx * cx + cy * cy + cz * cz >
              kNormalParallelTol * kNormalParallelTol)
            return false;
          const iREAL d[3] = {B0[0] - A0[0], B0[1] - A0[1], B0[2] - A0[2]};
          const iREAL offset = DOT(d, nA);
          return offset * offset <= kPlaneOffsetTol * kPlaneOffsetTol * s2;
        }
      }
    }
  }
}

#endif
