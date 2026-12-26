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

#ifndef _DELTA_COLLISION_CONTACTPOINT_H_
#define _DELTA_COLLISION_CONTACTPOINT_H_

#include "core/algo.h"

#include <string>
#include <cmath>
#include <limits>
#include <cmath>
#include <sstream>

namespace delta {
  namespace contact {
    struct contactpoint;

    /* Feature identity carried by a contact point. Mesh narrowphase records
     * the triangle and the closest feature (vertex/edge/face) on each body;
     * convex GJK/EPA records the support feature found along the contact
     * normal; spheres are a point support. */
    enum ContactFeatureType
    {
      ContactFeatureNone    = 0,
      ContactFeatureVertex  = 1,
      ContactFeatureEdge    = 2,
      ContactFeatureFace    = 3,
      ContactFeatureSupport = 4,
      ContactFeatureSphere  = 5,
      ContactFeatureTriangle = 6
    };

    /* Per-contact persistent state for the Phase 2 friction law. xi is the
     * accumulated tangential displacement in the contact tangent frame (t1,t2);
     * normalForce/previousNormalForce keep the normal-force history across steps.
     * canonicalSign is +1 when this copy's normal is the canonical pair normal
     * (force on the lower-id body) and -1 for the opposite endpoint. */
    struct PersistentContactState
    {
      bool   active = false;
      long long uid = -1;
      int    canonicalSign = 1;
      iREAL  xi[2] = {0.0, 0.0};
      iREAL  t1[3] = {1.0, 0.0, 0.0};
      iREAL  t2[3] = {0.0, 1.0, 0.0};
      iREAL  normal[3] = {0.0, 0.0, 1.0};
      iREAL  normalForce = 0.0;
      iREAL  previousNormalForce = 0.0;
      bool   slipping = false;
    };
  }
}

struct delta::contact::contactpoint {
  iREAL 	x[3];
  iREAL 	normal[3];
  iREAL 	depth;
  iREAL 	P[3];
  iREAL 	Q[3];
  bool 	    friction;
  iREAL 	epsilonTotal;
  int 	    master;
  int 	    slave;
  int       penetration;

  /* Phase 1 manifold data. Anchors are body-local (relative to the body's
   * centre of mass, expressed in the body frame); feature fields identify the
   * geometry that generated the point; manifoldId groups points of one
   * manifold and manifoldCount is the active point count used to normalise
   * the per-point normal stiffness/damping. */
  iREAL localAnchorA[3] = {0.0, 0.0, 0.0};
  iREAL localAnchorB[3] = {0.0, 0.0, 0.0};
  int   featureTypeA = ContactFeatureNone;
  int   featureTypeB = ContactFeatureNone;
  int   featureIndexA = -1;
  int   featureIndexB = -1;
  int   triangleA = -1;
  int   triangleB = -1;
  int   manifoldId = 0;
  int   manifoldCount = 1;

  /* Phase 2 persistent-contact history attached by Engine's contact cache. */
  delta::contact::PersistentContactState persistent;

  contactpoint();
  contactpoint(const contactpoint& copy);

  /**
   * This constructor is given two points on two triangles that are close to
   * each other. The points are PA and PB. The operation determines the
   * contact point at x,y,z (which is half the distance between the two
   * points PA and PB) and the corresponding normal xN,yN,zN.
   *
   * Please note that the field particleNumber is not set.
   */
  contactpoint(
    const iREAL&  	xPA,
    const iREAL&  	yPA,
    const iREAL&  	zPA,
    const iREAL&  	epsilonA,
    const int 		masterID,

    const iREAL&  	xQB,
    const iREAL&  	yQB,
    const iREAL&  	zQB,
    const iREAL&  	epsilonB,
    const int 		slaveID,
    const bool&    	type
  );

  contactpoint(
	const iREAL&  	xPA,
	const iREAL&  	yPA,
	const iREAL&  	zPA,
	const iREAL&  	epsilonA,
	const int		masterID,

	iREAL 			TP1[3],
	iREAL 			TP2[3],
	iREAL 			TP3[3],
	const iREAL&  	xQB,
	const iREAL&  	yQB,
	const iREAL& 	zQB,
	const iREAL&  	epsilonB,
	const int 		slaveID,
	const bool&		type
  );

  /**
   * Get distance from contact point to next triangle.
   */
  iREAL getDistance() const;

  std::string toString() const;
};

#endif
