#include <cmath>
#include <stdexcept>
#include "scenarios.h"
#include "dim3/geometry/hull/granulate.h"
#include "dim3/geometry/material.h"

namespace {

const iREAL kPi = 3.14159265358979323846;

iREAL materialDensity(delta::geometry::material::MaterialType material)
{
  auto it = delta::geometry::material::materialToDensitymap.find(material);
  if (it == delta::geometry::material::materialToDensitymap.end())
  {
    throw std::runtime_error("scenarios: material has no density");
  }
  return it->second;
}

iREAL solidSphereMass(iREAL radius, delta::geometry::material::MaterialType material)
{
  if (!(radius > 0.0))
  {
    throw std::runtime_error("scenarios: sphere radius must be positive");
  }
  return materialDensity(material) * (4.0 / 3.0) * kPi * radius * radius * radius;
}

delta::world::structure::Object sphereBody(
    std::string component, iREAL radius, int id, std::array<iREAL, 3> centre,
    delta::geometry::material::MaterialType material, bool isObstacle,
    bool isFriction, bool isConvex, iREAL epsilon,
    std::array<iREAL, 3> linear, std::array<iREAL, 3> angular)
{
  delta::world::structure::Object body(
      component, radius, id, centre, material, isObstacle, isFriction,
      isConvex, epsilon, linear, angular);
  if (!isObstacle)
  {
    body.setMass(solidSphereMass(radius, material));
  }
  return body;
}

}  // namespace

void delta::world::scenarios::twoParticlesCrash(
	std::vector<delta::world::structure::Object>& 	coarseObjects,
	bool 											isSphere,
	int 											meshDensity,
	iREAL 											epsilon)
{
  //////////////////////////////////////////////////////
  /// TWO PARTICLES CRASH SCENARIO
  //////////////////////////////////////////////////////

  std::array<iREAL, 3> centreArray = {0.2, 0.2, 0.2};
  std::array<iREAL, 3> linear = {0.1, 0.0, 0.0};

  if(isSphere)
  {
  delta::world::structure::Object objectA = sphereBody(
	  "sphere", 0.01, 0, centreArray,
	  delta::geometry::material::MaterialType::WOOD, false, false, true, epsilon, linear, {0,0,0});
  coarseObjects.push_back(objectA);

  centreArray[0] = 0.8;
  centreArray[1] = 0.8;
  centreArray[2] = 0.8;

  linear[0] = -0.1;
  linear[1] = -0.0;
  linear[2] = -0.0;

  delta::world::structure::Object objectB = sphereBody(
	  "sphere", 0.1, 1, centreArray,
	  delta::geometry::material::MaterialType::WOOD,
	  false, false, true, epsilon, linear, {0,0,0});
  coarseObjects.push_back(objectB);
  } else {
  iREAL rad = 0.01;

  centreArray[0] = 0.5-rad+epsilon;
  centreArray[1] = 0.5;
  centreArray[2] = 0.5;

  iREAL pos[3] = {centreArray[0], centreArray[1], centreArray[2]};
  delta::geometry::mesh::Mesh *geometry = delta::geometry::primitive::granulate::generateParticle(
	  pos, rad*2, meshDensity);
  delta::world::structure::Object objectA(
	  "granulate", 0, geometry, centreArray,
	  delta::geometry::material::MaterialType::WOOD,
	  false, false, true, epsilon, linear, {0,0,0});

  rad = 0.1;

  centreArray[0] = 0.5+rad-epsilon*2;
  centreArray[1] = 0.5;
  centreArray[2] = 0.5;

  linear[0] = -0.1;
  linear[1] = -0.0;
  linear[2] = -0.0;

  iREAL po[3] = {centreArray[0], centreArray[1], centreArray[2]};
  geometry = delta::geometry::primitive::granulate::generateParticle(po, rad*2, meshDensity);
  delta::world::structure::Object objectB(
	  "granulate", 1, geometry, centreArray,
	  delta::geometry::material::MaterialType::WOOD,
	  false, false, true, epsilon, linear, {0,0,0});

  coarseObjects.push_back(objectA);
  coarseObjects.push_back(objectB);
  }
}

void delta::world::scenarios::twoParticlesCrashDiagonal(
	std::vector<delta::world::structure::Object>& 	coarseObjects,
	bool 											isSphere,
	int 											meshDensity,
	iREAL 											epsilon)
{
  //////////////////////////////////////////////////////
  /// TWO PARTICLES CRASH SCENARIO
  //////////////////////////////////////////////////////

  std::array<iREAL, 3> centreArray = {0.2, 0.2, 0.2};
  std::array<iREAL, 3> linear = {0.1, 0.1, 0.1};

  if(isSphere)
  {
	delta::world::structure::Object objectA = sphereBody(
		"sphere", 0.01, 0, centreArray,
		delta::geometry::material::MaterialType::WOOD, false, false, true,epsilon, linear, {0,0,0});
	coarseObjects.push_back(objectA);

	centreArray[0] = 0.8;
	centreArray[1] = 0.8;
	centreArray[2] = 0.8;

	linear[0] = -0.1;
	linear[1] = -0.1;
	linear[2] = -0.1;

	delta::world::structure::Object objectB = sphereBody(
		"sphere", 0.1, 1, centreArray,
		delta::geometry::material::MaterialType::WOOD,
		false, false, true, epsilon, linear, {0,0,0});
	coarseObjects.push_back(objectB);
  } else {
	iREAL rad = 0.01;

	centreArray[0] = 0.5-rad+epsilon;
	centreArray[1] = 0.5;
	centreArray[2] = 0.5;

	iREAL pos[3] = {centreArray[0], centreArray[1], centreArray[2]};
	delta::geometry::mesh::Mesh *geometry = delta::geometry::primitive::granulate::generateParticle(
												pos, rad*2, meshDensity);

	delta::world::structure::Object objectA(
		"granulate", 0, geometry, centreArray,
		delta::geometry::material::MaterialType::WOOD,
		false, false, true, epsilon, linear, {0,0,0});

	rad = 0.1;

	centreArray[0] = 0.5+rad-epsilon*2;
	centreArray[1] = 0.5;
	centreArray[2] = 0.5;

	linear[0] = -0.1;
	linear[1] = -0.1;
	linear[2] = -0.1;

	iREAL po[3] = {centreArray[0], centreArray[1], centreArray[2]};
	geometry = delta::geometry::primitive::granulate::generateParticle(po, rad*2, meshDensity);

	delta::world::structure::Object objectB(
		"granulate", 1, geometry, centreArray,
		delta::geometry::material::MaterialType::WOOD,
		false, false, true, epsilon, linear, {0,0,0});

	coarseObjects.push_back(objectA);
	coarseObjects.push_back(objectB);
  }
}
