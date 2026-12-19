/*
 The MIT License (MIT)

 Copyright (c) 2018 Konstantinos Krestenitis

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


#include "Engine.h"

#include "core/Parallel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

/* Broad-phase reach predicate, matching isSphereOverlayInContact but taking the
 * two records directly and adding an optional skin to the sum of their halos. */
inline bool haloOverlap(
  delta::core::data::ParticleRecord& a,
  delta::core::data::ParticleRecord& b,
  iREAL extra)
{
  const iREAL reach = a.getHaloDiameter() + b.getHaloDiameter() + extra;
  if(!(reach >= 0.0)) {return false;}
  const iREAL dx = a._centre[0] - b._centre[0];
  const iREAL dy = a._centre[1] - b._centre[1];
  const iREAL dz = a._centre[2] - b._centre[2];
  return dx*dx + dy*dy + dz*dz <= reach*reach;
}

inline uint64_t mixCellHash(uint64_t x)
{
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

inline size_t hashCell(const std::array<int,3>& cell)
{
  const uint64_t h =
    (uint64_t)(uint32_t)cell[0] * 73856093ull ^
    (uint64_t)(uint32_t)cell[1] * 19349663ull ^
    (uint64_t)(uint32_t)cell[2] * 83492791ull;
  return (size_t)mixCellHash(h);
}

/* The driver's own parallel region already fills the machine; a kernel region
 * nested inside it (the detection kernels keep their own pragmas) would fork
 * again and oversubscribe. One active level makes those inner regions run with
 * a single thread. */
void limitActiveLevelsToDriverLevel()
{
#if DELTA_OMP
  static const bool once = (omp_set_max_active_levels(1), true);
  (void)once;
#endif
}

}  // namespace

	delta::core::Engine::Engine()
{
  _overlapCheck      = false;
  _resolveContacts   = false;
  _maxForceMagnitude = 0.0;
	_gravity           = {0.0, 0.0, 0.0};
  _broadphaseRebuildCount = 0;
}

delta::core::Engine::Engine(
	delta::world::World	world,
	delta::core::data::Meta::Simulation	meta)
{
  _overlapCheck		= meta.overlapPreCheck;
  _collisionModel	= meta.modelScheme;
  _plot				= meta.plotScheme;
  // Same source as the AMReX backend and the explicit-boundary constructor:
  // the scenario meta decides whether gravity is on and its direction.
  _gravity			= {0.0, 0.0, 0.0};
  if(meta.gravity) {_gravity = meta.gravityVector;}
  (void)world;
  _resolveContacts	= meta.resolveContacts;
  _maxForceMagnitude = 0.0;
  _broadphaseRebuildCount = 0;
  _boundary			= world.getBoundary();
  _data				= delta::core::data::Structure(world.getObjects());
  _state			= delta::core::State(_data, meta);
}

delta::core::Engine::Engine(
	std::vector<delta::world::structure::Object>    	particles,
	std::array<iREAL, 6>								boundary,
	delta::core::data::Meta::Simulation					meta)
{
  _overlapCheck     = meta.overlapPreCheck;
  _collisionModel   = meta.modelScheme;
  _plot             = meta.plotScheme;
  // Gravity vector comes from the scenario meta (the mbfcp GRAVITY block for
  // the hopper); zero vector when gravity is switched off.
  _gravity          = {0.0, 0.0, 0.0};
  if(meta.gravity) {_gravity = meta.gravityVector;}
  _resolveContacts  = meta.resolveContacts;
  _maxForceMagnitude = 0.0;
  _broadphaseRebuildCount = 0;
  _boundary         = boundary;

  if(meta.maxPrescribedRefinement > 0.0) {
    _data = delta::core::data::Structure(
			particles,
			meta.maxPrescribedRefinement,
			true
			);
  } else {
    _data = delta::core::data::Structure(particles);
  }

  // _data must exist before State reads its particle/triangle counts.
  _state            = delta::core::State(_data, meta);
}

delta::core::Engine::~Engine()
{

}

/*
 * Currently API only supports hyperspace points
 */
void delta::core::Engine::hyperContacts(
	double epsilonA,
	double epsilonB,
	std::vector<iREAL>& ex,
	std::vector<iREAL>& ey,
	std::vector<iREAL>& ez,
	std::vector<std::array<iREAL,4>>& d)
{
  //check if bounding box exist
  std::array<iREAL, 6> bboxA = delta::geometry::operators::vertex::computeBbox(ex, ey, ez);

  for(int ii=0; ii<getParticleRecords().size() &&
	  getState().getCurrentStepIteration() > 0; ii++)
  {
		std::array<iREAL, 6> bboxB = getParticleRecords()[ii].getBbox();
		if (delta::contact::detection::box(bboxA, epsilonA, bboxB, epsilonB))
		{
			for(int h=0; h<ex.size(); h++)
			{
			iREAL xx[3] = {ex[h], ey[h], ez[h]};

			std::vector<iREAL> xCoordinatesPartial, yCoordinatesPartial, zCoordinatesPartial;
			getParticleRecords()[ii].getSubsetOfMesh(  xx, epsilonA,
														xCoordinatesPartial,
														yCoordinatesPartial,
														zCoordinatesPartial);

			auto newContactPoints = delta::contact::detection::pointToGeometry(
														xx[0], xx[1], xx[2], 0, epsilonA,
														xCoordinatesPartial.data(),
														yCoordinatesPartial.data(),
														zCoordinatesPartial.data(),
														zCoordinatesPartial.size()/3,
														1, epsilonB);

			iREAL distance = 1E99;
			int index = 0;

			//find closest distances
			for(int i=0; i<newContactPoints.size(); i++)
			{
				iREAL contactDistance = newContactPoints[i].getDistance();
				if(distance > contactDistance)
				{//get smallest distance
				distance = contactDistance;
				index = i;
				}
			}

			if(newContactPoints.size() > 0)
			{
				//contact found (i.e. distance closer than epsilon)
				d[h][0] = newContactPoints[index].Q[1];
				d[h][1] = newContactPoints[index].Q[2];
				d[h][2] = newContactPoints[index].Q[3];
				d[h][3] = distance;

				if(newContactPoints[index].penetration < 0.0)
				{ 	//point x is inside the body
					//printf("internal penetration\n");
					d[h][3] = 0.0;
				}
				//printf("contact: %f\n", distance);
			}
			else
			{
				d[h][0] = 0.0;
				d[h][1] = 0.0;
				d[h][2] = 0.0;
				d[h][3] = epsilonA; //outside so this values should be epsilon;
				//printf("no contact: %f\n", vars.d(3));
			}

			}
		}
  }
}

void delta::core::Engine::iterate()
{
  delta::core::Engine::plot("../output/");
  if(_resolveContacts)
  {
	delta::core::Engine::contactDetection();
	delta::core::Engine::deriveForces();
  }
  delta::core::Engine::updatePosition();
	
  _state.update();
}

void delta::core::Engine::addCollision(
	std::vector<delta::contact::contactpoint>& 		newContactPoints,
	delta::core::data::ParticleRecord&				particleA,
	delta::core::data::ParticleRecord&          	particleB,
	bool sphere
) {

  //START initial insertion of collision vectors into _collisionsOfNextTraversal<id, collision> map for next move update of particle A and B
  if( _collisionsOfNextTraversal.count(particleA.getGlobalParticleID())==0 ) {
	  _collisionsOfNextTraversal.insert(
		std::pair<int,std::vector<Collisions>>(particleA.getGlobalParticleID(), std::vector<Collisions>()));
  }

  if( _collisionsOfNextTraversal.count(particleB.getGlobalParticleID())==0 ) {
	  _collisionsOfNextTraversal.insert(
		std::pair<int,std::vector<Collisions>>(particleB.getGlobalParticleID(), std::vector<Collisions>()));
  }
  //END

  //START DATASET pointer
  Collisions* dataSetA = nullptr;
  Collisions* dataSetB = nullptr;
  //END

  //START if already exist | find and assign reference collision list to dataA or dataB particle
  for (std::vector<delta::core::data::Meta::Collisions>::iterator p=_collisionsOfNextTraversal[particleA.getGlobalParticleID()].begin();
		p!=_collisionsOfNextTraversal[particleA.getGlobalParticleID()].end(); p++)
  {
	if(p->_copyOfPartnerParticle.getGlobalParticleID()==particleB.getGlobalParticleID())
	{
	  dataSetA = &(*p);
	}
  }

  for(std::vector<delta::core::data::Meta::Collisions>::iterator p=_collisionsOfNextTraversal[particleB.getGlobalParticleID()].begin();
	 p!=_collisionsOfNextTraversal[particleB.getGlobalParticleID()].end(); p++)
  {
	if(p->_copyOfPartnerParticle.getGlobalParticleID()==particleA.getGlobalParticleID())
	{
	  dataSetB = &(*p);
	}
  }
  //END

  if((dataSetA!=nullptr && dataSetB!=nullptr)) {
	newContactPoints.clear();
	return;
  }
  //END

  //START if dataset A and B is empty
  if(dataSetA==nullptr)
  {
	//START push_back collisions object into corresponding both A and B particle index collision list
	//The point list is filled once, by the two inserts below; seeding it with a
	//copy here would double the force on A and cancel it on B.
	_collisionsOfNextTraversal[particleA.getGlobalParticleID()].push_back(
		delta::core::data::Meta::Collisions{particleB, {}} );
	_collisionsOfNextTraversal[particleB.getGlobalParticleID()].push_back(
		delta::core::data::Meta::Collisions{particleA, {}} );
	//END push_back

	//START reference of vector to data A and B ready to used
	dataSetA = &(_collisionsOfNextTraversal[particleA.getGlobalParticleID()].back());
	dataSetB = &(_collisionsOfNextTraversal[particleB.getGlobalParticleID()].back());
	//END
  }
  //END

  /*
   * Problem here was:
   * Although all normals were pointing to opposite direction for each particle due to how we loop particles
   * A. at each vertex or grid initial contact direction is interchangeable depending on what is A and B
   * B. we always want to have the normal for particles to the position update direction (inner-direction)
   * C. we always want to ensure that normal of particle point away from obstacle
   * D. we don't care about normal of obstacle.
   */

  dataSetA->_contactPoints.insert(dataSetA->_contactPoints.end(), newContactPoints.begin(), newContactPoints.end());

  for (std::vector<delta::contact::contactpoint>::iterator p = newContactPoints.begin(); p != newContactPoints.end(); p++)
  {
	//invert normal for particle B
	p->normal[0] = -1.0 * p->normal[0];
	p->normal[1] = -1.0 * p->normal[1];
	p->normal[2] = -1.0 * p->normal[2];
  }

  dataSetB->_contactPoints.insert(dataSetB->_contactPoints.end(), newContactPoints.begin(), newContactPoints.end());
}

delta::core::State delta::core::Engine::getState()
{
  return _state;
}

int delta::core::Engine::getNumberOfCollisions()
{
  return _activeCollisions.size();
}

void delta::core::Engine::evaluateCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  limitActiveLevelsToDriverLevel();

  _collisionsOfNextTraversal.clear();

  /* The pair loop runs in parallel, but the region touches nothing shared: one
   * slot per candidate holds that pair's result, and the serial pass at the end
   * replays the slots in candidate order through addCollision(). The map, the
   * per-particle lists and the contact order are therefore the serial ones,
   * whatever the thread count. */
  struct ResolvedPair
  {
	bool                                      evaluated = false;
	bool                                      unsupportedModel = false;
	int                                       triangleComparisons = 0;
	std::vector<delta::contact::contactpoint> contactPoints;
  };

  const unsigned numberOfCandidates = candidates.size();
  std::vector<ResolvedPair> resolved(numberOfCandidates);

  DELTA_OMP_PARALLEL_FOR_DYNAMIC_IF(numberOfCandidates >= delta::core::parallel::kForkJoinGrainPairs)
  for(unsigned p=0; p<numberOfCandidates; p++)
  {
		delta::core::data::ParticleRecord& particleA = _data.getParticle(candidates[p].first);
		delta::core::data::ParticleRecord& particleB = _data.getParticle(candidates[p].second);

			if(_overlapCheck)
			{
				bool overlap = delta::contact::detection::isSphereOverlayInContact(
				particleA._centre[0],
				particleA._centre[1],
				particleA._centre[2],
				particleA.getHaloDiameter(),

				particleB._centre[0],
				particleB._centre[1],
				particleB._centre[2],
				particleB.getHaloDiameter());

				if (!overlap) continue;
			}

			resolved[p].evaluated = true;

			std::vector<delta::contact::contactpoint> newContactPoints;
			switch (_collisionModel)
			{
			case CollisionModel::Sphere:
			if(	particleA.getIsObstacle() &&
				!particleB.getIsObstacle())
			{
				newContactPoints = delta::contact::detection::sphereWithBarrierBA(
						particleB._centre[0],
						particleB._centre[1],
						particleB._centre[2],
						particleB.getDiameter(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID(),

						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID());
			} else if (
				!particleA.getIsObstacle() &&
				 particleB.getIsObstacle()
			) {
				newContactPoints = delta::contact::detection::sphereWithBarrierAB(
						particleA._centre[0],
						particleA._centre[1],
						particleA._centre[2],
						particleA.getDiameter(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());
			}
			else {
				newContactPoints = delta::contact::detection::sphere(
						particleA._centre[0],
						particleA._centre[1],
						particleA._centre[2],
						particleA.getDiameter(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._centre[0],
						particleB._centre[1],
						particleB._centre[2],
						particleB.getDiameter(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());
			}
			break;
			case CollisionModel::BruteForce:

			newContactPoints = delta::contact::detection::bf(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::Penalty:

			newContactPoints = delta::contact::detection::penalty(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::HybridOnBatches:

			newContactPoints = delta::contact::detection::hybridWithPerBatchFallBack(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::HybridOnTrianglePairs:

			newContactPoints = delta::contact::detection::hybridWithPerTriangleFallBack(
						particleA._xCoordinates.data(),
						particleA._yCoordinates.data(),
						particleA._zCoordinates.data(),
						particleA.getNumberOfTriangles(),
						particleA.getEpsilon(),
						particleA.getIsFriction(),
						particleA.getGlobalParticleID(),

						particleB._xCoordinates.data(),
						particleB._yCoordinates.data(),
						particleB._zCoordinates.data(),
						particleB.getNumberOfTriangles(),
						particleB.getEpsilon(),
						particleB.getIsFriction(),
						particleB.getGlobalParticleID());

			break;
			case CollisionModel::none:
			break;
			default:
			// PenaltyStat/PenaltyTune/HybridTriangleStat/HybridBatchStat/GJK have no
			// implementation here. Without this the switch fell through, produced no
			// contacts, and a free-fall run looked like "no collisions today".
			// Flagged, not thrown: an exception must not unwind out of the region.
			// The replay below throws for the first such candidate.
			resolved[p].unsupportedModel = true;
			}
			resolved[p].triangleComparisons = particleA.getNumberOfTriangles() * particleB.getNumberOfTriangles();
			resolved[p].contactPoints.swap(newContactPoints);
  }

  // Serial replay, in candidate order: the same calls in the same sequence the
  // loop above used to make inline.
  for(unsigned p=0; p<numberOfCandidates; p++)
  {
	if(resolved[p].unsupportedModel) {
	  throw std::logic_error(
		"Engine: collision model is not implemented by the serial engine");
	}
	if(!resolved[p].evaluated) {continue;}

	_state.incNumberOfTriangleComparisons(resolved[p].triangleComparisons);
	_state.incNumberOfParticleComparisons(1);

	if(!resolved[p].contactPoints.empty()) {
	  delta::core::data::ParticleRecord& particleA = _data.getParticle(candidates[p].first);
	  delta::core::data::ParticleRecord& particleB = _data.getParticle(candidates[p].second);
	  delta::core::Engine::addCollision(resolved[p].contactPoints, particleA, particleB, _collisionModel == CollisionModel::Sphere);
	}
  }

  // Promote this pass' collisions to the active set consumed by deriveForces().
  _activeCollisions.swap(_collisionsOfNextTraversal);
  _collisionsOfNextTraversal.clear();

  // The log used to print a hard-coded 0 for every step (State::_numberOfCollisions
  // was never assigned). Report the resolved pair count instead: every pair is
  // stored twice (once under each endpoint), so the sum of the list lengths is
  // twice the pair count. Building the deduplicated set here cost a set insert
  // per contact on every step - tens of thousands of them.
  int storedEndpoints = 0;
  for(std::map<int, std::vector<Collisions> >::const_iterator e=_activeCollisions.begin();
      e!=_activeCollisions.end(); e++)
  {
	storedEndpoints += (int)e->second.size();
  }
  _state.setNumberOfCollisions(storedEndpoints / 2);
}

/* Uniform-cell (spatial bin) broad phase with a persistent Verlet-style pair
 * cache.
 *
 * Cell size is derived from the interaction range rather than guessed: a pair
 * of spheres can only be in contact when the centre distance is at most
 * haloDiameterA + haloDiameterB, and getHaloDiameter() already folds in
 * (diameter + 2*epsilon)*1.1. The cache adds a skin on top of that sum, so a
 * pair within reach at any point during reuse is guaranteed to have been within
 * reach+skin when the cache was built, provided no body moved more than skin/2
 * since then. Cached pairs are filtered against the current halo reach on every
 * step, which keeps the candidate set a superset of the current contact set and
 * its order identical whatever the thread count.
 *
 * Bins are stored in flat contiguous arrays (a counting-sorted particle list
 * plus a small flat hash from cell key to cell id), replacing the per-particle
 * std::map lookups of the old broad phase. Candidate generation walks the
 * forward half-stencil of cells, so every unordered pair is produced once.
 * Obstacles are paired during the cache build too (their halo sphere is tested
 * against the free-particle bins instead of rescanning every obstacle against
 * every particle each step). */
void delta::core::Engine::rebuildCandidateCache()
{
  CandidateCache& cache = _candidateCache;
  const int n = _data.getNumberOfParticles();

  _broadphaseRebuildCount++;
  cache.valid = true;
  cache.particleCount = n;
  cache.pairs.clear();
  cache.buildCentres.resize(n);

  std::vector<int> freeParticles;
  std::vector<int> obstacleParticles;
  freeParticles.reserve(n);
  obstacleParticles.reserve(n);

  iREAL haloSum = 0.0;
  iREAL maxHalo = 0.0;
  for(int i=0; i<n; i++)
  {
	delta::core::data::ParticleRecord& particle = _data.getParticle(i);
	cache.buildCentres[i] = particle._centre;
	if(particle.getIsObstacle()) {
	  obstacleParticles.push_back(i);
	} else {
	  freeParticles.push_back(i);
	  const iREAL halo = particle.getHaloDiameter();
	  haloSum += halo;
	  if(halo > maxHalo) {maxHalo = halo;}
	}
  }
  cache.obstacleCount = (int)obstacleParticles.size();

  const int freeCount = (int)freeParticles.size();
  /* Skin 0.25 * the mean free-particle halo: a hysteresis margin large enough
   * that the cache survives many steps of small motion, small enough that
   * rebuilt pair lists stay close to the engaged set. */
  iREAL skin = (freeCount > 0) ? 0.25 * (haloSum / (iREAL)freeCount) : 0.0;
  if(!(skin >= 0.0) || !std::isfinite(skin)) {skin = 0.0;}
  cache.skin = skin;

  if(freeCount == 0) {return;}

  /* Neighbour cells must differ by at most one index for any pair within the
   * cache reach; the small relative margin keeps an exact-boundary pair from
   * falling one cell outside due to floor rounding. */
  iREAL cellSize = (2.0 * maxHalo + skin) * (1.0 + 1e-9);
  if(!(cellSize > 0.0) || !std::isfinite(cellSize)) {cellSize = 1.0;}

  std::vector<std::array<int,3> > particleCell(freeCount);
  DELTA_OMP_PARALLEL_FOR_IF(freeCount >= delta::core::parallel::kForkJoinGrain)
  for(int p=0; p<freeCount; p++)
  {
	const std::array<iREAL,3>& c = _data.getParticle(freeParticles[p])._centre;
	particleCell[p][0] = (int)std::floor(c[0] / cellSize);
	particleCell[p][1] = (int)std::floor(c[1] / cellSize);
	particleCell[p][2] = (int)std::floor(c[2] / cellSize);
  }

  /* Flat open-addressed cell table. Cell ids are assigned in particle order, so
   * they and every downstream list order are deterministic. */
  size_t tableCap = 8;
  while(tableCap < (size_t)freeCount * 2) {tableCap <<= 1;}
  std::vector<int> cellTable(tableCap, -1);
  std::vector<std::array<int,3> > cellKeys;
  cellKeys.reserve(freeCount);
  std::vector<int> cellOfParticle(freeCount);
  const size_t tableMask = tableCap - 1;

  for(int p=0; p<freeCount; p++)
  {
	const std::array<int,3>& k = particleCell[p];
	size_t slot = hashCell(k) & tableMask;
	int id = -1;
	while(true)
	{
	  const int entry = cellTable[slot];
	  if(entry < 0)
	  {
		id = (int)cellKeys.size();
		cellKeys.push_back(k);
		cellTable[slot] = id;
		break;
	  }
	  if(cellKeys[entry] == k) {id = entry; break;}
	  slot = (slot + 1) & tableMask;
	}
	cellOfParticle[p] = id;
  }

  const int numCells = (int)cellKeys.size();
  std::vector<int> cellStart(numCells + 1, 0);
  for(int p=0; p<freeCount; p++) {cellStart[cellOfParticle[p] + 1]++;}
  for(int c=0; c<numCells; c++) {cellStart[c + 1] += cellStart[c];}

  std::vector<int> cellParticles(freeCount);
  std::vector<int> cursor(cellStart.begin(), cellStart.end() - 1);
  for(int p=0; p<freeCount; p++)
  {
	const int c = cellOfParticle[p];
	cellParticles[cursor[c]++] = freeParticles[p];
  }

  auto findCell = [&](const std::array<int,3>& k) -> int
  {
	size_t slot = hashCell(k) & tableMask;
	while(true)
	{
	  const int entry = cellTable[slot];
	  if(entry < 0) {return -1;}
	  if(cellKeys[entry] == k) {return entry;}
	  slot = (slot + 1) & tableMask;
	}
  };

  if(numCells > 0)
  {
	/* Forward half-stencil: offsets lexicographically greater than (0,0,0).
	 * Each pair of adjacent cells is visited once, from its smaller cell. */
	static const int offsets[13][3] = {
	  {1,-1,-1}, {1,-1,0}, {1,-1,1},
	  {1, 0,-1}, {1, 0,0}, {1, 0,1},
	  {1, 1,-1}, {1, 1,0}, {1, 1,1},
	  {0, 1,-1}, {0, 1,0}, {0, 1,1},
	  {0, 0, 1}
	};

	/* Parallel over cells; each cell writes only its own vector, and the
	 * concatenation below replays them in cell-id order. */
	std::vector<std::vector<std::pair<int,int> > > pairsOfCell(numCells);
	DELTA_OMP_PARALLEL_FOR_IF(freeCount >= delta::core::parallel::kForkJoinGrain)
	for(int c=0; c<numCells; c++)
	{
	  std::vector<std::pair<int,int> >& out = pairsOfCell[c];
	  const int start = cellStart[c];
	  const int end = cellStart[c + 1];

	  for(int a=start; a<end; a++)
	  {
		const int ia = cellParticles[a];
		for(int b=a+1; b<end; b++)
		{
		  const int ib = cellParticles[b];
		  if(haloOverlap(_data.getParticle(ia), _data.getParticle(ib), skin))
		  {
			out.push_back(std::pair<int,int>(std::min(ia, ib), std::max(ia, ib)));
		  }
		}
	  }

	  for(int o=0; o<13; o++)
	  {
		const std::array<int,3> neighbour = {{
		  cellKeys[c][0] + offsets[o][0],
		  cellKeys[c][1] + offsets[o][1],
		  cellKeys[c][2] + offsets[o][2]
		}};
		const int nc = findCell(neighbour);
		if(nc < 0) {continue;}
		for(int a=start; a<end; a++)
		{
		  const int ia = cellParticles[a];
		  for(int b=cellStart[nc]; b<cellStart[nc + 1]; b++)
		  {
			const int ib = cellParticles[b];
			if(haloOverlap(_data.getParticle(ia), _data.getParticle(ib), skin))
			{
			  out.push_back(std::pair<int,int>(std::min(ia, ib), std::max(ia, ib)));
			}
		  }
		}
	  }
	}

	size_t totalPairs = 0;
	for(int c=0; c<numCells; c++) {totalPairs += pairsOfCell[c].size();}
	cache.pairs.reserve(totalPairs + cache.pairs.size());
	for(int c=0; c<numCells; c++)
	{
	  cache.pairs.insert(cache.pairs.end(), pairsOfCell[c].begin(), pairsOfCell[c].end());
	}
	std::sort(cache.pairs.begin(), cache.pairs.end());
  }

  /* Static obstacles vs free particles. Obstacles are paired only when the
   * cache is built; each obstacle queries the free-particle bins over its
   * bounding cell range (falling back to a full scan when that range covers
   * more cells than the grid actually holds), then applies the exact reach
   * predicate with skin. */
  if(!obstacleParticles.empty())
  {
	std::vector<std::pair<int,int> > obstaclePairs;
	const double gridCells = (double)(numCells > 0 ? numCells : 1);
	for(std::size_t oi=0; oi<obstacleParticles.size(); oi++)
	{
	  const int obstacleIndex = obstacleParticles[oi];
	  delta::core::data::ParticleRecord& obstacle = _data.getParticle(obstacleIndex);
	  const iREAL reach = obstacle.getHaloDiameter() + maxHalo + skin;
	  const iREAL queryReach = (reach > 0.0 ? reach : 0.0) * (1.0 + 1e-9);

	  const double fx0 = std::floor((obstacle._centre[0] - queryReach) / cellSize);
	  const double fy0 = std::floor((obstacle._centre[1] - queryReach) / cellSize);
	  const double fz0 = std::floor((obstacle._centre[2] - queryReach) / cellSize);
	  const double fx1 = std::floor((obstacle._centre[0] + queryReach) / cellSize);
	  const double fy1 = std::floor((obstacle._centre[1] + queryReach) / cellSize);
	  const double fz1 = std::floor((obstacle._centre[2] + queryReach) / cellSize);
	  const double nx = fx1 - fx0 + 1.0;
	  const double ny = fy1 - fy0 + 1.0;
	  const double nz = fz1 - fz0 + 1.0;
	  const double cellsInRange = nx * ny * nz;
	  const double minInt = (double)std::numeric_limits<int>::min();
	  const double maxInt = (double)std::numeric_limits<int>::max();

	  const bool useBins =
		numCells > 0 && std::isfinite(cellsInRange) &&
		fx0 >= minInt && fx1 <= maxInt &&
		fy0 >= minInt && fy1 <= maxInt &&
		fz0 >= minInt && fz1 <= maxInt &&
		cellsInRange <= 2.0 * gridCells;

	  if(useBins)
	  {
		const int loX = (int)fx0, hiX = (int)fx1;
		const int loY = (int)fy0, hiY = (int)fy1;
		const int loZ = (int)fz0, hiZ = (int)fz1;
		for(int x=loX; x<=hiX; x++)
		for(int y=loY; y<=hiY; y++)
		for(int z=loZ; z<=hiZ; z++)
		{
		  const std::array<int,3> k = {{x, y, z}};
		  const int c = findCell(k);
		  if(c < 0) {continue;}
		  for(int b=cellStart[c]; b<cellStart[c + 1]; b++)
		  {
			const int j = cellParticles[b];
			if(haloOverlap(obstacle, _data.getParticle(j), skin))
			{
			  obstaclePairs.push_back(std::pair<int,int>(obstacleIndex, j));
			}
		  }
		}
	  }
	  else
	  {
		for(int p=0; p<freeCount; p++)
		{
		  const int j = freeParticles[p];
		  if(haloOverlap(obstacle, _data.getParticle(j), skin))
		  {
			obstaclePairs.push_back(std::pair<int,int>(obstacleIndex, j));
		  }
		}
	  }
	}
	std::sort(obstaclePairs.begin(), obstaclePairs.end());
	cache.pairs.insert(cache.pairs.end(), obstaclePairs.begin(), obstaclePairs.end());
  }
}

void delta::core::Engine::binnedCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  const int n = _data.getNumberOfParticles();
  bool rebuild = !_candidateCache.valid ||
		_candidateCache.particleCount != n;

  /* Reuse the cached pair list while no body has moved more than skin/2 from
   * the snapshot (Euclidean, so relative displacement stays within skin). Count
   * obstacles live: Structure::getNumberOfObstacles() is fixed at construction
   * and would miss an obstacle appended/changed through getParticleRecords(). */
  if(!rebuild)
  {
	const iREAL halfSkin = 0.5 * _candidateCache.skin;
	const iREAL limit2 = halfSkin * halfSkin;
	const std::vector<std::array<iREAL,3> >& build = _candidateCache.buildCentres;
	int obstacleCount = 0;
	for(int i=0; i<n; i++)
	{
	  delta::core::data::ParticleRecord& particle = _data.getParticle(i);
	  if(particle.getIsObstacle()) {obstacleCount++;}
	  const std::array<iREAL,3>& c = particle._centre;
	  const iREAL dx = c[0] - build[i][0];
	  const iREAL dy = c[1] - build[i][1];
	  const iREAL dz = c[2] - build[i][2];
	  if(dx*dx + dy*dy + dz*dz > limit2) {rebuild = true; break;}
	}
	if(!rebuild && obstacleCount != _candidateCache.obstacleCount) {rebuild = true;}
  }

  if(rebuild) {rebuildCandidateCache();}

  const std::vector<std::pair<int,int> >& cached = _candidateCache.pairs;
  const std::size_t m = cached.size();
  if(m == 0) {return;}

  /* Filter the cached pairs against the current halo reach. The flag array and
   * serial compact keep the candidate order cache order at every thread count. */
  std::vector<unsigned char> keep(m, 0);
  DELTA_OMP_PARALLEL_FOR_IF(m >= delta::core::parallel::kForkJoinGrain)
  for(std::size_t p=0; p<m; p++)
  {
	keep[p] = haloOverlap(
	  _data.getParticle(cached[p].first),
	  _data.getParticle(cached[p].second),
	  0.0) ? 1 : 0;
  }

  candidates.reserve(candidates.size() + m);
  for(std::size_t p=0; p<m; p++)
  {
	if(keep[p]) {candidates.push_back(cached[p]);}
  }
}

/* Brute-force O(N^2) reference enumeration; same pairs as binnedCandidates(). */
void delta::core::Engine::bruteForceCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  const int n = _data.getNumberOfParticles();
  for(int i=0; i<n; i++)
  {
	for(int j=i+1; j<n; j++)
	{
	  candidates.push_back(std::pair<int,int>(i, j));
	}
  }
}

/* Uniform-cell broad phase (see binnedCandidates). */
void delta::core::Engine::contactDetection()
{
  std::vector<std::pair<int,int> > candidates;
  binnedCandidates(candidates);
  evaluateCandidates(candidates);
}

/* Reference all-pairs broad phase. */
void delta::core::Engine::contactDetectionBruteForce()
{
  std::vector<std::pair<int,int> > candidates;
  bruteForceCandidates(candidates);
  evaluateCandidates(candidates);
}

/* Contacting particle-id pairs resolved by the last detection pass. */
std::vector<std::pair<int,int> > delta::core::Engine::getContactPairs()
{
  std::set<std::pair<int,int> > pairs;
  for(std::map<int, std::vector<Collisions> >::iterator e=_activeCollisions.begin();
	  e!=_activeCollisions.end(); e++)
  {
	for(std::vector<Collisions>::iterator p=e->second.begin(); p!=e->second.end(); p++)
	{
	  int a = e->first;
	  int b = p->_copyOfPartnerParticle.getGlobalParticleID();
	  pairs.insert(std::pair<int,int>(std::min(a,b), std::max(a,b)));
	}
  }
  return std::vector<std::pair<int,int> >(pairs.begin(), pairs.end());
}

iREAL delta::core::Engine::getMaxForceMagnitude()
{
  return _maxForceMagnitude;
}

int delta::core::Engine::getBroadphaseRebuildCount()
{
  return _broadphaseRebuildCount;
}

void delta::core::Engine::deriveForces()
{
  //Reported max is per force pass, otherwise it stays at the widest value ever
  //seen and a diverging step is masked.
  _maxForceMagnitude = 0.0;

  const int numberOfParticles = _data.getNumberOfParticles();

  // Forces are parallel over particles: a thread writes only its own particle's
  // velocities, and the partner data it reads is the snapshot the collision
  // list stores (Collisions::_copyOfPartnerParticle), not the live record, so
  // no thread can observe another thread's update. Per-pass magnitudes are
  // collected and max'ed serially to keep the reduction exact.
  std::vector<iREAL> magnitudes(numberOfParticles, 0.0);

  DELTA_OMP_PARALLEL_FOR_IF(_data.getNumberOfParticles() >= delta::core::parallel::kForkJoinGrain)
  for(int i=0; i<numberOfParticles; i++)
  {
		delta::core::data::ParticleRecord& particle = _data.getParticle(i);

		//if value doesn't exist in map - no collision - skip particle
		//find() rather than operator[]: a default insertion here would race.
		std::map<int, std::vector<Collisions> >::iterator collisions =
			_activeCollisions.find(particle.getGlobalParticleID());
		if(collisions == _activeCollisions.end()) {continue;}

		iREAL force[3]  = {0.0,0.0,0.0};
		iREAL torque[3] = {0.0,0.0,0.0};

		//collisions with partner particles
		for(std::vector<Collisions>::iterator p = collisions->second.begin();
							p != collisions->second.end();
							p++)
		{
			iREAL rforce[3]  = {0.0,0.0,0.0};
			iREAL rtorque[3] = {0.0,0.0,0.0};

			delta::contact::forces::getContactsForces(
						 p->_contactPoints,
						 particle._centreOfMass.data(),
						 particle._refCentreOfMass.data(),
						 particle._angularVelocity.data(),
						 particle._refAngularVelocity.data(),
						 particle._linearVelocity.data(),
						 particle.getMass(),
						 particle.getInverse().data(),
						 particle._orientation.data(),
						 int(particle.getMaterial()),
						 p->_copyOfPartnerParticle._centreOfMass.data(),
						 p->_copyOfPartnerParticle._refCentreOfMass.data(),
						 p->_copyOfPartnerParticle._angularVelocity.data(),
						 p->_copyOfPartnerParticle._refAngularVelocity.data(),
						 p->_copyOfPartnerParticle._linearVelocity.data(),
						 p->_copyOfPartnerParticle.getMass(),
						 p->_copyOfPartnerParticle.getInverse().data(),
						 p->_copyOfPartnerParticle._orientation.data(),
						 int(p->_copyOfPartnerParticle.getMaterial()),
						 rforce, rtorque,
						 (_collisionModel == CollisionModel::Sphere));

			force[0] += rforce[0];
			force[1] += rforce[1];
			force[2] += rforce[2];

			torque[0] += rtorque[0];
			torque[1] += rtorque[1];
			torque[2] += rtorque[2];
		}

		iREAL magnitude = std::sqrt(force[0]*force[0]+force[1]*force[1]+force[2]*force[2]);
		magnitudes[i] = magnitude;

		if(!particle.getIsObstacle())
		{
			particle._linearVelocity[0] += _state.getStepSize() * (force[0] / particle.getMass());
			particle._linearVelocity[1] += _state.getStepSize() * (force[1] / particle.getMass());
			particle._linearVelocity[2] += _state.getStepSize() * (force[2] / particle.getMass());

			delta::dynamics::updateAngular(
				particle._refAngularVelocity.data(),
				particle._orientation.data(),
				particle.getInertia().data(),
				particle.getInverse().data(),
				torque, _state.getStepSize()
			);
		}
  }

  for(int i=0; i<numberOfParticles; i++)
  {
	if(magnitudes[i] > _maxForceMagnitude) {_maxForceMagnitude = magnitudes[i];}
  }
}

void delta::core::Engine::updatePosition()
{
  /* A body held against a wall by gravity approaches at |g|*dt every step.
   * Restitution on that approach would chatter and damp tangential velocity
   * by 0.9 per step, so an approach no faster than two gravity steps (or
   * 1e-3 m/s when gravity is off) is treated as resting. */
  const iREAL gravityMagnitude = std::sqrt(
      _gravity[0]*_gravity[0] + _gravity[1]*_gravity[1] + _gravity[2]*_gravity[2]);
  const iREAL wallRestSpeed = std::max(
      1e-3, 2.0 * gravityMagnitude * _state.getStepSize());
  for(unsigned i=0; i<_data.getNumberOfParticles(); i++)
  {
		delta::core::data::ParticleRecord& particle = _data.getParticle(i);

		if(particle.getIsObstacle()) continue;

		particle._linearVelocity[0] += _state.getStepSize()*_gravity[0];
		particle._linearVelocity[1] += _state.getStepSize()*_gravity[1];
		particle._linearVelocity[2] += _state.getStepSize()*_gravity[2];

		particle._centre[0] += _state.getStepSize()*particle._linearVelocity[0];
		particle._centre[1] += _state.getStepSize()*particle._linearVelocity[1];
		particle._centre[2] += _state.getStepSize()*particle._linearVelocity[2];

		particle._centreOfMass[0] += _state.getStepSize()*particle._linearVelocity[0];
		particle._centreOfMass[1] += _state.getStepSize()*particle._linearVelocity[1];
		particle._centreOfMass[2] += _state.getStepSize()*particle._linearVelocity[2];

		/* AABB walls from _boundary: same repulsion rule as the thesis reference
		 * ContactDynamics::applyWalls (normal restitution, tangential damping).
		 * The position is clamped to the face on the bounding radius and the
		 * normal velocity is reflected, so a body cannot cross or be pulled into
		 * the wall. Approaches at or below wallRestSpeed are resting contacts:
		 * normal velocity zeroed, no impulse and no tangential damping; faster
		 * approaches are real impacts and keep the restitution, impulse and
		 * one-time tangential damping. */
		const iREAL wallRadius = particle.getRad();
		for(int axis=0; axis<3; axis++)
		{
		  const iREAL lo = _boundary[axis];
		  const iREAL hi = _boundary[3+axis];
		  if(!(hi > lo)) {continue;}
		  const iREAL rr = std::min(wallRadius, 0.5 * (hi - lo));
		  /* Tangential damping only when the normal velocity is actually
		   * reflected this step: a body resting or sliding along the wall must
		   * keep its tangential velocity instead of losing 10% of it every
		   * step. The wall response also acts as an impulse of magnitude
		   * m*|dv|/dt, tracked like contact forces. */
		  if(particle._centre[axis] - rr < lo)
		  {
		    const iREAL target = lo + rr;
		    const iREAL shift = target - particle._centre[axis];
		    particle._centre[axis] = target;
		    particle._centreOfMass[axis] += shift;
		    if(particle._linearVelocity[axis] < 0.0)
		    {
		      const iREAL vIn = particle._linearVelocity[axis];
		      if(-vIn <= wallRestSpeed)
		      {
		        particle._linearVelocity[axis] = 0.0;
		      }
		      else
		      {
		        // |(-0.5 v) - v| = 1.5|v| for v < 0.
		        const iREAL impulse = particle.getMass() * 1.5 * (-vIn) / _state.getStepSize();
		        particle._linearVelocity[axis] = -0.5 * vIn;
		        if(impulse > _maxForceMagnitude) {_maxForceMagnitude = impulse;}
		        for(int k=0; k<3; k++)
		          if(k != axis) {particle._linearVelocity[k] *= 0.9;}
		      }
		    }
		  }
		  else if(particle._centre[axis] + rr > hi)
		  {
		    const iREAL target = hi - rr;
		    const iREAL shift = target - particle._centre[axis];
		    particle._centre[axis] = target;
		    particle._centreOfMass[axis] += shift;
		    if(particle._linearVelocity[axis] > 0.0)
		    {
		      const iREAL vIn = particle._linearVelocity[axis];
		      if(vIn <= wallRestSpeed)
		      {
		        particle._linearVelocity[axis] = 0.0;
		      }
		      else
		      {
		        // |(-0.5 v) - v| = 1.5|v| for v > 0.
		        const iREAL impulse = particle.getMass() * 1.5 * vIn / _state.getStepSize();
		        particle._linearVelocity[axis] = -0.5 * vIn;
		        if(impulse > _maxForceMagnitude) {_maxForceMagnitude = impulse;}
		        for(int k=0; k<3; k++)
		          if(k != axis) {particle._linearVelocity[k] *= 0.9;}
		      }
		    }
		  }
		}

		delta::dynamics::updateRotationMatrix(
			particle._angularVelocity.data(),
			particle._refAngularVelocity.data(),
			particle._orientation.data(), 
			_state.getStepSize()
		);

		// Hoisted so the OpenMP loop condition is loop-invariant.
		const int numberOfVertices = particle.getNumberOfTriangles()*3;
		#if DELTA_OMP
		// A region per particle only pays for itself on meshes: forking one for the
		// empty vertex loop of every sphere cost 350 ms/step on the hopper, more
		// than the whole rest of the step.
		#pragma omp parallel for if(numberOfVertices > 1024)
		#endif
		for(int j=0; j<numberOfVertices; j++)
		{
			delta::dynamics::updateVertices(
				&particle._xCoordinates.data()[j],
				&particle._yCoordinates.data()[j],
				&particle._zCoordinates.data()[j],
				&particle._refxCoordinates.data()[j],
				&particle._refyCoordinates.data()[j],
				&particle._refzCoordinates.data()[j],
				particle._orientation.data(),
				particle._centreOfMass.data(),
				particle._refCentreOfMass.data()
			);
		}
  }
}

std::vector<delta::core::data::ParticleRecord>& delta::core::Engine::getParticleRecords()
{
  return _data.getAll();
}

void delta::core::Engine::plot(std::string path)
{
  if(_plot == delta::core::data::Meta::Plot::EveryIteration)
  {
	delta::core::io::writeParticleGeometryToVTK(path, _state.getCurrentStepIteration(), _data.getAll());
	//delta::core::io::writeSpaceDecompositionToVTK(path, _state.getCurrentStepIteration(), _data.getGeometryGrid());
  }
}
