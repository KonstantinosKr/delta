/*
 * point.h
 *
 *  Created on: 19 Jun 2018
 *      Author: konstantinos
 */

#ifndef DELTA_CONTACT_DETECTION_POINT_H_
#define DELTA_CONTACT_DETECTION_POINT_H_

#include "dim3/contact/contactpoint.h"
#include <vector>

namespace delta {
  namespace contact {
	namespace detection {

	iREAL pt(iREAL TP1[3], iREAL TP2[3], iREAL TP3[3], iREAL cPoint[3], iREAL tq[3]);

	} /* namespace detection */
  } /* namespace contact */
} /* namespace delta */

#endif /* DELTA_CONTACT_DETECTION_POINT_H_ */
