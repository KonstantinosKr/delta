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
 OUT OF THE SOFTWARE OR THE USE OF OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef DELTA_DIM3_CONTACT_DETECTION_SIMD2_H
#define DELTA_DIM3_CONTACT_DETECTION_SIMD2_H

#include <cmath>
#include "core/algo.h"

/* Lane helpers shared by the SIMD block solvers (penalty-block and the 2D
 * coplanar block). One v2df holds kSimdLanes doubles: lane k of the block.
 * v2load(px) reads coordinate 0 of kSimdLanes consecutive triangles from a
 * per-vertex SoA array (triangle t occupies [3t, 3t+3)). */
namespace delta {
  namespace contact {
	namespace detection {
	  namespace simd {

#if defined(DELTA_ENABLE_AVX2)
	    constexpr int kSimdLanes = 4;
	    constexpr int kSimdBytes = 32;
#else
	    constexpr int kSimdLanes = 2;
	    constexpr int kSimdBytes = 16;
#endif
	    typedef iREAL v2df __attribute__((vector_size(kSimdBytes)));
	    typedef long long v2di __attribute__((vector_size(kSimdBytes)));

	    static inline v2df v2splat(iREAL x) {
#if defined(DELTA_ENABLE_AVX2)
	      return (v2df){x, x, x, x};
#else
	      return (v2df){x, x};
#endif
	    }
	    static inline v2df v2load(const iREAL* p) {
#if defined(DELTA_ENABLE_AVX2)
	      return (v2df){p[0], p[3], p[6], p[9]};
#else
	      return (v2df){p[0], p[3]};
#endif
	    }
	    static inline v2df v2sqrt(v2df x) {
#if defined(DELTA_ENABLE_AVX2)
	      return (v2df){std::sqrt(x[0]), std::sqrt(x[1]), std::sqrt(x[2]), std::sqrt(x[3])};
#else
	      return (v2df){std::sqrt(x[0]), std::sqrt(x[1])};
#endif
	    }
	    static inline v2df v2sel(v2di m, v2df a, v2df b) {
	      return (v2df)(((v2di)a & m) | ((v2di)b & ~m));
	    }
	    static inline v2df v2dot3(const v2df a[3], const v2df b[3]) {
	      return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
	    }
	    static inline v2di v2true() {
#if defined(DELTA_ENABLE_AVX2)
	      return (v2di){-1LL, -1LL, -1LL, -1LL};
#else
	      return (v2di){-1LL, -1LL};
#endif
	    }
	    static inline v2di v2false() {
#if defined(DELTA_ENABLE_AVX2)
	      return (v2di){0LL, 0LL, 0LL, 0LL};
#else
	      return (v2di){0LL, 0LL};
#endif
	    }
	  }
	}
      }
}

#endif
