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
#include <cmath>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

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

/**
 * Uniform-cell (spatial bin) broad phase.
 *
 * Cell size is derived from the interaction range rather than guessed: a pair
 * of spheres can only be in contact when the centre distance is at most
 * haloDiameterA + haloDiameterB, and getHaloDiameter() already folds in
 * (diameter + 2*epsilon)*1.1. With cells of side 2*max(halo) every such pair
 * sits inside one 3x3x3 block of cells, so scanning that block per particle
 * enumerates every candidate pair exactly once (only j > i).
 *
 * Obstacles are not binned: their halo is the whole wall (a 3x3 m plate has a
 * halo diameter of ~5 m), which would coarsen every cell to the domain size and
 * make the scan all-pairs. They are static, so they are paired with the free
 * particles whose halo sphere they overlap instead.
 */
void delta::core::Engine::binnedCandidates(
	std::vector<std::pair<int,int> >& candidates)
{
  const int n = _data.getNumberOfParticles();

  iREAL maxHalo = 0.0;
  for(int i=0; i<n; i++)
  {
	if(_data.getParticle(i).getIsObstacle()) {continue;}
	iREAL halo = _data.getParticle(i).getHaloDiameter();
	if(halo > maxHalo) {maxHalo = halo;}
  }

  // ponytail: one global cell size (2*max halo) keeps the 3x3x3 scan exact for
  // any radius mix. A single outsized particle coarsens every cell and the
  // scan degrades toward O(N^2); switch to per-bin half-extents or a
  // hierarchical grid if that ever shows up in a profile.
  iREAL cellSize = 2.0 * maxHalo;
  if(!(cellSize > 0.0)) {cellSize = 1.0;}

  std::map<std::array<int,3>, std::vector<int> > cells;
  std::array<int,3> key;
  for(int i=0; i<n; i++)
  {
	if(_data.getParticle(i).getIsObstacle()) {continue;}
	const std::array<iREAL,3>& c = _data.getParticle(i)._centre;
	key[0] = (int)std::floor(c[0]/cellSize);
	key[1] = (int)std::floor(c[1]/cellSize);
	key[2] = (int)std::floor(c[2]/cellSize);
	cells[key].push_back(i);
  }

  // Scan in parallel over particles. Each thread appends only to its own
  // particle's list, so concatenating those lists in particle order below
  // reproduces the serial candidate sequence exactly, whatever the thread count
  // or schedule. The cells are read-only here, so the map is shared.
  const std::map<std::array<int,3>, std::vector<int> >& grid = cells;
  std::vector<std::vector<std::pair<int,int> > > pairsOfParticle(n);

  DELTA_OMP_PARALLEL_FOR_IF(_data.getNumberOfParticles() >= delta::core::parallel::kForkJoinGrain)
  for(int i=0; i<n; i++)
  {
	if(_data.getParticle(i).getIsObstacle()) {continue;}
	const std::array<iREAL,3>& c = _data.getParticle(i)._centre;
	int bx = (int)std::floor(c[0]/cellSize);
	int by = (int)std::floor(c[1]/cellSize);
	int bz = (int)std::floor(c[2]/cellSize);
	std::vector<std::pair<int,int> >& out = pairsOfParticle[i];

	for(int dx=-1; dx<=1; dx++)
	for(int dy=-1; dy<=1; dy++)
	for(int dz=-1; dz<=1; dz++)
	{
	  const std::array<int,3> cell = {bx+dx, by+dy, bz+dz};
	  std::map<std::array<int,3>, std::vector<int> >::const_iterator it = grid.find(cell);
	  if(it == grid.end()) {continue;}
	  for(unsigned q=0; q<it->second.size(); q++)
	  {
		int j = it->second[q];
		if(j > i) {out.push_back(std::pair<int,int>(i, j));}
	  }
	}
  }

  for(int i=0; i<n; i++)
  {
	candidates.insert(candidates.end(), pairsOfParticle[i].begin(), pairsOfParticle[i].end());
  }

  //Static obstacles vs free particles: their halo sphere contains every
  //particle that can reach any of their triangles.
  for(int i=0; i<n; i++)
  {
	delta::core::data::ParticleRecord& obstacle = _data.getParticle(i);
	if(!obstacle.getIsObstacle()) {continue;}

	for(int j=0; j<n; j++)
	{
	  delta::core::data::ParticleRecord& particle = _data.getParticle(j);
	  if(particle.getIsObstacle()) {continue;}

	  if(delta::contact::detection::isSphereOverlayInContact(
		obstacle._centre[0], obstacle._centre[1], obstacle._centre[2], obstacle.getHaloDiameter(),
		particle._centre[0], particle._centre[1], particle._centre[2], particle.getHaloDiameter()))
	  {
		candidates.push_back(std::pair<int,int>(i, j));
	  }
	}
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
		 * the wall. */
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
		      // |(-0.5 v) - v| = 1.5|v| for v < 0.
		      const iREAL vIn = particle._linearVelocity[axis];
		      const iREAL impulse = particle.getMass() * 1.5 * (-vIn) / _state.getStepSize();
		      particle._linearVelocity[axis] = -0.5 * vIn;
		      if(impulse > _maxForceMagnitude) {_maxForceMagnitude = impulse;}
		      for(int k=0; k<3; k++)
		        if(k != axis) {particle._linearVelocity[k] *= 0.9;}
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
		      // |(-0.5 v) - v| = 1.5|v| for v > 0.
		      const iREAL vIn = particle._linearVelocity[axis];
		      const iREAL impulse = particle.getMass() * 1.5 * vIn / _state.getStepSize();
		      particle._linearVelocity[axis] = -0.5 * vIn;
		      if(impulse > _maxForceMagnitude) {_maxForceMagnitude = impulse;}
		      for(int k=0; k<3; k++)
		        if(k != axis) {particle._linearVelocity[k] *= 0.9;}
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
