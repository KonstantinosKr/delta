/*
 * properties.cpp
 *
 *  Created on: 17 Jun 2017
 *      Author: konstantinos
 */

#include "properties.h"

namespace {

/* 0.5 * omega^T * I * omega using the column-major storage convention of the
 * 3x3 matrices in this codebase (I * w uses inertia[3*c+r]). */
inline iREAL rotationalKineticEnergy(const iREAL angular[3], const iREAL inertia[9])
{
  const iREAL Iw0 = inertia[0]*angular[0] + inertia[3]*angular[1] + inertia[6]*angular[2];
  const iREAL Iw1 = inertia[1]*angular[0] + inertia[4]*angular[1] + inertia[7]*angular[2];
  const iREAL Iw2 = inertia[2]*angular[0] + inertia[5]*angular[1] + inertia[8]*angular[2];
  return 0.5 * (angular[0]*Iw0 + angular[1]*Iw1 + angular[2]*Iw2);
}

}  // namespace

iREAL delta::dynamics::properties::getKineticRotationalEnergy(
    iREAL 	velocity[3],
    iREAL 	angular[3],
    iREAL 	inertia[9],
    iREAL 	mass)
{
  const iREAL rotation = rotationalKineticEnergy(angular, inertia);
  const iREAL kinetic = 0.5 * mass * (velocity[0]*velocity[0] +
                                     velocity[1]*velocity[1] +
                                     velocity[2]*velocity[2]);

  return rotation + kinetic;
}

iREAL delta::dynamics::properties::getKineticEnergy(
    iREAL 	velocity[3],
    iREAL 	mass)
{
  const iREAL kinetic = 0.5 * mass * (velocity[0]*velocity[0] +
                                     velocity[1]*velocity[1] +
                                     velocity[2]*velocity[2]);
  return kinetic;
}

iREAL delta::dynamics::properties::getRotationalEnergy(
    iREAL 	angular[3],
    iREAL 	inertia[9])
{
  return rotationalKineticEnergy(angular, inertia);
}
