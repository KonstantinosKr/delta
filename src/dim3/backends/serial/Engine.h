/*
 The MIT License (MIT)

 Copyright (c) 2022 Konstantinos Krestenitis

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

#ifndef DELTA_CORE_ENGINE_H_
#define DELTA_CORE_ENGINE_H_

#include "dim3/contact/contactpoint.h"
#include "dim3/contact/detection/sphere.h"
#include "dim3/contact/detection/bf.h"
#include "dim3/contact/detection/penalty.h"
#include "dim3/contact/detection/hybrid.h"
#include "dim3/contact/detection/convex_narrowphase.h"
#include "dim3/contact/detection/tri_bvh.h"
#include "dim3/contact/detection/obstacle_bvh.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/contact/contact_cache.h"

#include "core/data/Structure.h"
#include "core/data/ParticleRecord.h"
#include "core/data/Meta.h"

#include "core/io/read.h"
#include "dim3/io/write.h"

#include "core/State.h"

#include "dim3/geometry/material.h"
#include "dim3/dynamics/dynamics.h"

#include "dim3/world/World.h"

#include <map>
#include <memory>

namespace delta {
  namespace core {
		class Engine;
		using namespace delta::core::data::Meta;
		namespace parallel { class GridHierarchy; }

  } /* namespace core */
} /* namespace delta */

class delta::core::Engine
{
  public:
		Engine();
		Engine(
			delta::world::World						world,
			delta::core::data::Meta::Simulation 	meta
			);

		Engine(
			std::vector<delta::world::structure::Object> 	particles,
			std::array<iREAL, 6> 							boundary,
			delta::core::data::Meta::Simulation 			meta
			);

		virtual ~Engine();

		/* steps */
		void 	iterate();
		void 	contactDetection();
		void 	contactDetectionBruteForce();
		void 	deriveForces();
		void 	updatePosition();
		void 	plot(std::string path);

		/* Contacting particle-id pairs found by the last contact detection pass. */
		std::vector<std::pair<int,int> >	getContactPairs();
		iREAL 	getMaxForceMagnitude();
		/* Number of broad-phase candidate cache builds so far. */
		int 		getBroadphaseRebuildCount();
		/* GridHierarchy built by the last contact pass (null for binned). */
		const delta::core::parallel::GridHierarchy* gridHierarchy() const;
		/* Rebuild the hierarchy for the current particle positions (video grid snapshots). */
		void refreshGridHierarchy();
		/* Force the obstacle BVH to rebuild on the next contact pass. Required
		 * after mutating the vertices of an obstacle mesh in place (moving or
		 * resizing an obstacle through getParticleRecords()); obstacle count and
		 * triangle-count changes are detected automatically. */
		void 	invalidateObstacleBvh();

		CollisionModel	_collisionModel;

		/* Step size passed in Meta::Simulation::dt; the contact law may cap
		 * the effective step for explicit stability without permanently
		 * modifying the configured value. */
		iREAL			_configuredDt = 0.0;
		
		/* Accumulated wall-clock seconds per simulation section. */
		struct SectionTimes
		{
			double broadphase = 0.0;
			double narrowphase = 0.0;
			double forces = 0.0;
			double position = 0.0;
			double state = 0.0;
		};
		const SectionTimes& sectionTimes() const { return _sectionTimes; }

		/* Getter/Setters */
		int 											getNumberOfCollisions();
		std::vector<delta::core::data::ParticleRecord>& getParticleRecords();
		delta::core::State 								getState();
		/* Contact lists from the last detection pass, indexed by local particle
		 * index. Read-only view for diagnostics/tests. */
		const std::vector<std::vector<Collisions> >&	getActiveCollisions() const;
		/* Persistent per-pair contact cache used by the default friction law. */
		void 											clearContactCache();
		std::size_t								getContactCacheSize() const;
		const delta::contact::ContactCache&		getContactCache() const;

  private:
		/* Enforce dt <= fraction*sqrt(m_eff/k_n) over active contact pairs. */
		void applyContactStabilityLimit();

		void addCollision(
			std::vector<delta::contact::contactpoint>& 	newContactPoints,
			delta::core::data::ParticleRecord&        	particleA,
			delta::core::data::ParticleRecord&        	particleB,
			bool sphere
		);
		
		/* Candidate enumeration (uniform-cell broad phase and reference scan). */
		void binnedCandidates(std::vector<std::pair<int,int> >& candidates);
		void gridCandidates(std::vector<std::pair<int,int> >& candidates);
		void bruteForceCandidates(std::vector<std::pair<int,int> >& candidates);
		int _gridMode;
		std::unique_ptr<delta::core::parallel::GridHierarchy> _gridHierarchy;
		SectionTimes _sectionTimes;

		/* Verlet-style cache for GridHierarchy candidate pairs. Relative
		 * positions to a reference free body are checked against skin/2; while
		 * they stay inside the skin the hierarchy is not rebuilt and the cached
		 * pairs are filtered against the current halo reach. */
		struct GridCandidateCache
		{
			bool valid = false;
			int particleCount = 0;
			int obstacleCount = 0;
			int referenceIndex = -1;
			iREAL skin = 0.0;
			std::vector<int> freeParticles;
			std::vector<std::array<iREAL, 3> > buildOffsets;
			std::vector<std::pair<int,int> > pairs;
		};
		GridCandidateCache _gridCandidateCache;
		void evaluateCandidates(std::vector<std::pair<int,int> >& candidates);

		/* Verlet-style broad-phase cache: pairs built with an extra skin around
		 * the halo reach, reused until a body moves more than skin/2 from the
		 * snapshot or the particle set changes. Reuse filters the cached pairs
		 * against the current halo reach, so the candidate set is always a
		 * superset of the current contact set and its order is deterministic. */
		struct CandidateCache
		{
			bool                                  valid = false;
			int                                   particleCount = 0;
			int                                   obstacleCount = 0;
			iREAL                                 skin = 0.0;
			std::vector<std::array<iREAL, 3> >    buildCentres;
			std::vector<std::pair<int,int> >      pairs;
		};

		void rebuildCandidateCache();
		CandidateCache _candidateCache;
		int _broadphaseRebuildCount;

		/* Per-particle cache for CollisionModel::Convex: load-time convexity
		 * classification, convex hull body and (for non-convex/mixed pairs) a
		 * triangle BVH. Geometry snapshots detect rigid motion so the cached
		 * world-space hull/tree is refreshed when a body moves. */
		struct ConvexMeshCache
		{
			bool                                      prepared = false;
			bool                                      convex = false;
			bool                                      hasSnapshot = false;
			bool                                      bvhValid = false;
			int                                       numTriangles = 0;
			unsigned long long                        refGeometryHash = 0;
			unsigned long long                        worldGeometryHash = 0;
			std::array<iREAL, 3>                      snapCentre = {{0, 0, 0}};
			std::array<iREAL, 3>                      snapCentreOfMass = {{0, 0, 0}};
			std::array<iREAL, 9>                      snapOrientation = {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
			std::vector<int>                          hullSoupPoints;
			delta::contact::detection::ConvexBody     body;
			delta::contact::detection::TriBvh         bvh;
		};
		void prepareConvexCache();
		std::vector<ConvexMeshCache> _convexCache;

		/* Static obstacle triangle index, built lazily on the first sphere/mesh
		 * pass that needs it. Rebuilt when the obstacle set or triangle counts
		 * change, or after invalidateObstacleBvh() following a vertex edit. */
		void ensureObstacleBvh();
		void ensureConvexBvh(int index, delta::core::data::ParticleRecord& particle);
		delta::contact::detection::ObstacleBvh _obstacleBvh;
		std::vector<int> _obstacleMeshOfParticle;
		bool _obstacleBvhReady;
		int  _obstacleBvhParticleCount;
		int  _obstacleBvhObstacleCount;
		unsigned long long _obstacleBvhTriangleCount;
		unsigned long long _obstacleMetaHash;

		bool 							_overlapCheck;
		bool 							_resolveContacts;
		iREAL 							_maxForceMagnitude;
		std::array<iREAL, 3>		_gravity;
		std::array<iREAL, 6>	 		_boundary;
		delta::core::data::Meta::Plot 	_plot;
		delta::core::State 				_state;
		delta::core::data::Structure 	_data;

		/**
		 * Active collision lists indexed by local particle index. Alternating
		 * vectors are reused across steps (inner vectors cleared, capacity kept).
		 */
		std::vector<std::vector<Collisions> >   _activeCollisions;
		std::vector<std::vector<Collisions> >   _collisionsOfNextTraversal;

		struct ResolvedCandidate
		{
			bool                                    evaluated = false;
			bool                                    unsupportedModel = false;
			int                                     triangleComparisons = 0;
			std::vector<delta::contact::contactpoint> contactPoints;
		};
		std::vector<ResolvedCandidate>          _resolvedCandidates;
		std::vector<std::pair<int,int> >        _candidateScratch;
		delta::contact::ContactCache            _contactCache;
};

#endif
