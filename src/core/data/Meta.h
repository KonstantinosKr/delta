/*
 * EngineMeta.h
 *
 *  Created on: 3 Jul 2018
 *      Author: konstantinos
 */

#ifndef DELTA_CORE_DATA_META_H_
#define DELTA_CORE_DATA_META_H_

#include "ParticleRecord.h"
#include "../../dim3/contact/contactpoint.h"

namespace delta {
  namespace core {
		namespace data {
			namespace Meta {

				/* Snapshot of the partner fields deriveForces() reads. Keeping
				 * only these avoids copying the whole ParticleRecord (six
				 * coordinate vectors, mesh data) for every contact pair. */
				struct CollisionPartner
				{
					int                               globalParticleID = 0;
					/* Local particle index disambiguates partners sharing a global
					 * ID (all default-ID bodies use 0; convex pieces share a body ID). */
					int                               localParticleIndex = -1;
					iREAL                             mass = 0.0;
					std::array<iREAL, 3>              centreOfMass = {{0,0,0}};
					std::array<iREAL, 3>              refCentreOfMass = {{0,0,0}};
					std::array<iREAL, 3>              linearVelocity = {{0,0,0}};
					std::array<iREAL, 3>              angularVelocity = {{0,0,0}};
					std::array<iREAL, 3>              refAngularVelocity = {{0,0,0}};
					std::array<iREAL, 9>              orientation = {{0,0,0,0,0,0,0,0,0}};
					std::array<iREAL, 9>              inverse = {{0,0,0,0,0,0,0,0,0}};
					int                               material = 0;
				};

				struct Collisions
				{
					CollisionPartner                              _partner;
					std::vector<delta::contact::contactpoint>     _contactPoints;
				};

				enum CollisionModel
				{
					Sphere,
					BruteForce,
					Penalty,
					PenaltyBoundaryAware,
					PenaltyStat,
					PenaltyTune,
					HybridOnTrianglePairs,
					HybridOnBatches,
					Hybrid2d,
					HybridTriangleStat,
					HybridBatchStat,
					GJK,
					Convex,
					none
				};

				enum Plot
				{
					EveryIteration,
					Never,
					UponChange,
					EveryBatch,
					Adaptive,
					Range,
					Track
				};

				/* Broadphase grid used by the serial engine (thesis 6.3 morphologies).
				 * GridBinned is the historical uniform-cell grid with a Verlet pair cache;
				 * the other four mirror the AMReX --mode names. */
				enum GridMode
				{
					GridBinned,
					GridNoGrid,
					GridRegular,
					GridAdaptive,
					GridReluctant
				};

				struct Simulation {
					CollisionModel		modelScheme;
					bool				overlapPreCheck;
					Plot				plotScheme;
					iREAL				dt;
					bool				gravity;
					// Acceleration applied when gravity is on. Defaults to the value the
					// serial Engine used to hard-code (-9.8 on y).
					std::array<iREAL, 3>	gravityVector = {0.0, -9.8, 0.0};
					iREAL				maxPrescribedRefinement;
					// Run contactDetection()+deriveForces() inside iterate(). On by
					// default so a normal multi-step run resolves contacts; set false
					// for kinematics-only passes.
					bool				resolveContacts = true;
					GridMode			gridMode = GridBinned;
				};
			}
		} /* namespace data */
  } /* namespace core */
} /* namespace delta */

#endif /* DELTA_CORE_DATA_META_H_ */
