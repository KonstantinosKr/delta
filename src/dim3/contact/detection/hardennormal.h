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

#ifndef delta_dim3_contact_detection_hardenNormal
#define delta_dim3_contact_detection_hardenNormal

#include <cmath>

#include "dim3/contact/detection/penalty.h"

/* The contact normal from the two closest points collapses when they coincide
 * (a face-face or vertex-face touch), and then the spring has no direction and
 * the body sinks through. Derive the fallback direction from the actual vertex
 * triples, never from a slice of the SoA coordinate arrays: first A's winding,
 * then B's if A is degenerate, oriented from B toward A (the master-A
 * convention the engine stores). Shared verbatim by bf.cpp, penalty.cpp and
 * hybrid.cpp; keep it byte-for-byte identical in behaviour to the former
 * per-TU copies. */
namespace {

inline void hardenNormal(delta::contact::contactpoint& cp,
                  const iREAL* xA, const iREAL* yA, const iREAL* zA,
                  const iREAL* xB, const iREAL* yB, const iREAL* zB,
                  const iREAL  pairDistance)
{
  iREAL edgeScale2 =
      (xA[1]-xA[0])*(xA[1]-xA[0]) + (yA[1]-yA[0])*(yA[1]-yA[0]) + (zA[1]-zA[0])*(zA[1]-zA[0]) +
      (xA[2]-xA[0])*(xA[2]-xA[0]) + (yA[2]-yA[0])*(yA[2]-yA[0]) + (zA[2]-zA[0])*(zA[2]-zA[0]) +
      (xA[2]-xA[1])*(xA[2]-xA[1]) + (yA[2]-yA[1])*(yA[2]-yA[1]) + (zA[2]-zA[1])*(zA[2]-zA[1]) +
      (xB[1]-xB[0])*(xB[1]-xB[0]) + (yB[1]-yB[0])*(yB[1]-yB[0]) + (zB[1]-zB[0])*(zB[1]-zB[0]) +
      (xB[2]-xB[0])*(xB[2]-xB[0]) + (yB[2]-yB[0])*(yB[2]-yB[0]) + (zB[2]-zB[0])*(zB[2]-zB[0]) +
      (xB[2]-xB[1])*(xB[2]-xB[1]) + (yB[2]-yB[1])*(yB[2]-yB[1]) + (zB[2]-zB[1])*(zB[2]-zB[1]);
  if (pairDistance > 1e-12 * std::sqrt(edgeScale2 + 1e-300)) return;

  iREAL cA[3] = {(xA[0]+xA[1]+xA[2])/3.0,
                 (yA[0]+yA[1]+yA[2])/3.0,
                 (zA[0]+zA[1]+zA[2])/3.0};
  iREAL cB[3] = {(xB[0]+xB[1]+xB[2])/3.0,
                 (yB[0]+yB[1]+yB[2])/3.0,
                 (zB[0]+zB[1]+zB[2])/3.0};
  iREAL axis[3] = {cA[0]-cB[0], cA[1]-cB[1], cA[2]-cB[2]};

  iREAL u[3] = {xA[1]-xA[0], yA[1]-yA[0], zA[1]-zA[0]};
  iREAL v[3] = {xA[2]-xA[0], yA[2]-yA[0], zA[2]-zA[0]};
  iREAL n[3] = {u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]};
  iREAL len = std::sqrt(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]);

  if (!(len > 0.0))
  {
    u[0] = xB[1]-xB[0]; u[1] = yB[1]-yB[0]; u[2] = zB[1]-zB[0];
    v[0] = xB[2]-xB[0]; v[1] = yB[2]-yB[0]; v[2] = zB[2]-zB[0];
    n[0] = u[1]*v[2]-u[2]*v[1];
    n[1] = u[2]*v[0]-u[0]*v[2];
    n[2] = u[0]*v[1]-u[1]*v[0];
    len = std::sqrt(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]);
  }

  if (len > 0.0)
  {
    n[0] /= len; n[1] /= len; n[2] /= len;
    if (n[0]*axis[0] + n[1]*axis[1] + n[2]*axis[2] < 0.0)
    {
      n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
    }
    cp.normal[0] = n[0];
    cp.normal[1] = n[1];
    cp.normal[2] = n[2];
    return;
  }

  /* Both triangles degenerate: use the centroid separation if there is one. */
  len = std::sqrt(axis[0]*axis[0]+axis[1]*axis[1]+axis[2]*axis[2]);
  if (len > 0.0)
  {
    cp.normal[0] = axis[0]/len;
    cp.normal[1] = axis[1]/len;
    cp.normal[2] = axis[2]/len;
  }
}

}  // namespace

#endif
