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
#include "configuration.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace {

const iREAL kPi = 3.14159265358979323846;

iREAL densityOf(delta::geometry::material::MaterialType material)
{
  auto it = delta::geometry::material::materialToDensitymap.find(material);
  if (it == delta::geometry::material::materialToDensitymap.end())
  {
    throw std::runtime_error("configuration: material has no density");
  }
  return it->second;
}

iREAL equivalentSphereRadius(iREAL totalMass, std::size_t count,
                             delta::geometry::material::MaterialType material)
{
  if (count == 0 || !(totalMass > 0.0) || !std::isfinite(totalMass))
  {
    throw std::runtime_error("configuration: totalMass must be positive");
  }
  const iREAL massPerParticle = totalMass / static_cast<iREAL>(count);
  const iREAL radius = std::pow((3.0 * massPerParticle) /
                                (4.0 * kPi * densityOf(material)), 1.0 / 3.0);
  if (!(radius > 0.0) || !std::isfinite(radius))
  {
    throw std::runtime_error("configuration: computed radius is invalid");
  }
  return radius;
}

void setSphereProperties(delta::world::structure::Object& object, iREAL radius,
                         delta::geometry::material::MaterialType material)
{
  if (!(radius > 0.0) || !std::isfinite(radius))
  {
    throw std::runtime_error("configuration: sphere radius must be positive");
  }
  object.setRad(radius);
  object.setMass(densityOf(material) * (4.0 / 3.0) * kPi *
                 radius * radius * radius);
}

iREAL enclosingRadius(delta::geometry::mesh::Mesh* mesh,
                           delta::world::structure::Object& object)
{
  const std::array<iREAL, 3> lo = mesh->getBoundaryMinVertex();
  const std::array<iREAL, 3> hi = mesh->getBoundaryMaxVertex();
  const std::array<iREAL, 3> centre = object.getCentre();
  iREAL radius = 0.0;
  for (int d = 0; d < 3; ++d)
  {
    const iREAL a = std::abs(lo[d] - centre[d]);
    const iREAL b = std::abs(hi[d] - centre[d]);
    if (a > radius) radius = a;
    if (b > radius) radius = b;
  }
  return radius;
}

void validateScene(std::vector<delta::world::structure::Object>& objects,
                   iREAL xzSpacing, iREAL ySpacing)
{
  if (!(xzSpacing > 0.0) || !(ySpacing > 0.0))
  {
    throw std::runtime_error("configuration: lattice spacing must be positive");
  }
  const iREAL minSpacing = std::min(xzSpacing, ySpacing);
  for (std::size_t i = 0; i < objects.size(); ++i)
  {
    const iREAL rad = objects[i].getRad();
    const iREAL mass = objects[i].getMass();
    if (!(rad > 0.0) || !std::isfinite(rad))
    {
      throw std::runtime_error("configuration: particle has invalid radius");
    }
    if (!(mass > 0.0) || !std::isfinite(mass))
    {
      throw std::runtime_error("configuration: particle has invalid mass");
    }
    if (2.0 * rad > minSpacing * (1.0 + 1e-9))
    {
      throw std::runtime_error(
          "configuration: particle diameter exceeds lattice spacing "
          "(overlapping initial configuration)");
    }
  }
}

}  // namespace

 void delta::world::configuration::uniformlyDistributedTotalMass(
	  std::vector<delta::world::structure::Object>&		insitu,
	  iREAL 												position[3],
	  int 												xzcuts,
	  int 												ycuts,
	  iREAL 												gridxyLength,
      iREAL 												totalMass,
	  iREAL 												hopperWidth,
      int 												index,
	  iREAL 												epsilon,
      bool 												isSphereOrNone,
      int 												noPointsPerParticle
      )
{
   if (xzcuts <= 0 || ycuts <= 0 || !(gridxyLength > 0.0) ||
       !(hopperWidth > 0.0) || !(totalMass > 0.0))
   {
     throw std::runtime_error("configuration: invalid lattice parameters");
   }
   const iREAL xzSpacing = gridxyLength / static_cast<iREAL>(xzcuts);
   const iREAL ySpacing  = gridxyLength / static_cast<iREAL>(ycuts);

   //create xzy cuts above hopper, position starts at left lower inner corner
   std::vector<std::array<iREAL, 3>> grid = delta::world::layout::makeGridLayout(position, xzcuts, ycuts, gridxyLength);
   if (grid.empty())
   {
     throw std::runtime_error("configuration: empty lattice layout");
   }

   delta::geometry::material::MaterialType material = delta::geometry::material::MaterialType::WOOD;
   bool isObstacle = false;
   bool isFriction = false;
   bool isConvex = true;

   iREAL xmin = grid[0][0]; iREAL xmax = grid[0][0];
   for(unsigned i=0; i<grid.size(); i++)
   {
     std::array<iREAL, 3> p = {grid[i][0], grid[i][1], grid[i][2]};

     delta::world::structure::Object particles(
    		 isSphereOrNone ? "sphere": "granulate",
         index + static_cast<int>(i), p, material, isObstacle, isFriction, isConvex, epsilon, {0, 0, 0}, {0,0,0});
     insitu.push_back(particles);

     if(p[0] < xmin) xmin = p[0];
     if(p[0] > xmax) xmax = p[0];
   }

   //adjustment of xz dimension
   gridxyLength = xmax - xmin;
   //iREAL dx = (hopperWidth - gridxyLength)/2;

   iREAL dx = (hopperWidth - gridxyLength)/2;

   //printf("length1:%f\n", subGridLength);
   //printf("length2:%f\n", _hopperWidth-margin*2);

   for(unsigned i=0; i<insitu.size(); i++)
   {
     std::array<iREAL, 3> position = insitu[i].getCentre();
     position[0] += dx;  position[2] += dx;
     iREAL tmp[3] = {position[0], position[1], position[2]};
     insitu[i].setCentre(tmp);
   }

  if(isSphereOrNone)
  {
    delta::world::configuration::uniSphereRadius(totalMass, insitu);
  } else {
    delta::world::configuration::uniMeshGeometry(totalMass, noPointsPerParticle, insitu);
  }

  //////////////////////////////////////////////////////
  /////MIN AND MAX RADIUS//////////////////////////////
  //////////////////////////////////////////////////////
  iREAL maxRad = 0.0;

  for(unsigned i=0; i<insitu.size(); i++)
  {
    if(maxRad <= insitu[i].getRad()) maxRad = insitu[i].getRad();
  }

  //lift above max radii
  for(unsigned i=0; i<insitu.size(); i++)
  {
    std::array<iREAL, 3> pos = insitu[i].getCentre();
    iREAL p[3] = {pos[0], pos[1] + maxRad+epsilon, pos[2]};

    insitu[i].setCentre(p);
    insitu[i].setRad(insitu[i].getRad());  // refresh halo/bbox after setCentre
  }

  validateScene(insitu, xzSpacing, ySpacing);
}

void delta::world::configuration::nonUniformlyDistributedTotalMass(
    std::vector<delta::world::structure::Object>&		insitu,
    iREAL 											position[3],
    int 												xzcuts,
	int 												ycuts,
	iREAL 											gridxyLength,
	iREAL		 									totalMass,
	iREAL 											hopperWidth,
	int 												index,
	iREAL 											epsilon,
	bool 											isSphereOrNone,
	iREAL 											subcellx,
	int 												noPointsPerParticle)
{
   if (xzcuts <= 0 || ycuts <= 0 || !(gridxyLength > 0.0) ||
       !(hopperWidth > 0.0) || !(totalMass > 0.0))
   {
     throw std::runtime_error("configuration: invalid lattice parameters");
   }
   const iREAL xzSpacing = gridxyLength / static_cast<iREAL>(xzcuts);
   const iREAL ySpacing  = gridxyLength / static_cast<iREAL>(ycuts);

   //create xzy cuts above hopper, position starts at left lower inner corner
   std::vector<std::array<iREAL, 3>> grid = delta::world::layout::makeGridLayout(position, xzcuts, ycuts, gridxyLength);
   if (grid.empty())
   {
     throw std::runtime_error("configuration: empty lattice layout");
   }

   delta::geometry::material::MaterialType material = delta::geometry::material::MaterialType::WOOD;
   bool isObstacle = false;
   bool isFriction = false;
   bool isConvex = true;

   iREAL xmin = grid[0][0]; iREAL xmax = grid[0][0];
   for(unsigned i=0; i<grid.size(); i++)
   {
     std::array<iREAL, 3> p = {grid[i][0], grid[i][1], grid[i][2]};

     delta::world::structure::Object particles(
    		 isSphereOrNone ? "sphere": "granulate",
         index + static_cast<int>(i), p, material, isObstacle, isFriction, isConvex, epsilon, {0,0,0}, {0,0,0});
     insitu.push_back(particles);

     if(p[0] < xmin) xmin = p[0];
     if(p[0] > xmax) xmax = p[0];
   }

   //adjustment of xz dimension
   gridxyLength = xmax - xmin;
   //iREAL dx = (hopperWidth - gridxyLength)/2;
   iREAL dx = (hopperWidth - gridxyLength)/2;
   //printf("length1:%f\n", subGridLength);
   //printf("length2:%f\n", _hopperWidth-margin*2);

   for(unsigned i=0; i<insitu.size(); i++)
   {
     std::array<iREAL, 3> position = insitu[i].getCentre();
     position[0] += dx;  position[2] += dx;
     iREAL tmp[3] = {position[0], position[1], position[2]};
     insitu[i].setCentre(tmp);
   }

  (void)subcellx;
  if(isSphereOrNone)
  {
    delta::world::configuration::nonUniSphereRadius(totalMass, subcellx, insitu);
  } else {
    delta::world::configuration::nonUniMeshGeometry(totalMass, subcellx, noPointsPerParticle, insitu);
  }

  //////////////////////////////////////////////////////
  /////MIN AND MAX RADIUS//////////////////////////////
  //////////////////////////////////////////////////////
  iREAL maxRad = 0.0;

  for(unsigned i=0; i<insitu.size(); i++)
  {
    if(maxRad <= insitu[i].getRad()) maxRad = insitu[i].getRad();
  }

  //lift above max radii
  for(unsigned i=0; i<insitu.size(); i++)
  {
    std::array<iREAL, 3> pos = insitu[i].getCentre();
    iREAL p[3] = {pos[0], pos[1] + maxRad+epsilon, pos[2]};

    insitu[i].setCentre(p);
    insitu[i].setRad(insitu[i].getRad());  // refresh halo/bbox after setCentre
  }
  //////////////////////////////////////////////////////
  //////////////////////////////////////////////////////

  validateScene(insitu, xzSpacing, ySpacing);
}

 void delta::world::configuration::uniSphereRadius(
    iREAL 											totalMass,
    std::vector<delta::world::structure::Object>&		objects)
{
  if (objects.empty()) return;

  delta::geometry::material::MaterialType material = objects[0].getMaterial();
  const iREAL radius = equivalentSphereRadius(totalMass, objects.size(), material);

  for(unsigned i=0; i<objects.size(); i++)
  {
    setSphereProperties(objects[i], radius, material);
  }
}

 void delta::world::configuration::uniMeshGeometry(
    iREAL 											totalMass,
    int 												noPointsPerParticle,
    std::vector<delta::world::structure::Object>&		objects)
{
  if (objects.empty()) return;
  delta::geometry::material::MaterialType material = objects[0].getMaterial();
  const iREAL radius = equivalentSphereRadius(totalMass, objects.size(), material);

  /* NOTE: Object::setMesh(Mesh&) stores this raw pointer (_mesh = &mesh), it
   * does not copy the mesh data. The meshes must therefore outlive the
   * objects and must NOT be deleted here; ownership is shared by reference,
   * which currently leaks once the objects die (Object::~Object is empty).
   * Documented as a known limitation, not fixed by deletion. */
  std::vector<delta::geometry::mesh::Mesh*> meshes;
  iREAL reMassTotal = 0;

  for(unsigned i=0; i<objects.size(); i++)
  {
    std::array<iREAL, 3> pos = objects[i].getCentre();
    iREAL position[3] = {pos[0], pos[1], pos[2]};

    delta::geometry::mesh::Mesh *mesh = delta::geometry::primitive::granulate::generateParticle(position, (radius*2), noPointsPerParticle);
    if (mesh == nullptr) throw std::runtime_error("configuration: mesh generation failed");
    objects[i].setMesh(*mesh);
    objects[i].setRad(enclosingRadius(mesh, objects[i]));

    const iREAL mt = mesh->computeMass(material);
    if (!(mt > 0.0) || !std::isfinite(mt))
    {
      throw std::runtime_error("configuration: generated mesh has invalid mass");
    }
    objects[i].setMass(mt);
    meshes.push_back(mesh);
    reMassTotal += mt;
  }

  if (!(reMassTotal > 0.0) || !std::isfinite(reMassTotal))
  {
    throw std::runtime_error("configuration: initial mesh mass is invalid");
  }
  const iREAL rescale = std::pow((totalMass/reMassTotal), 1.0/3.0);
  if (!(rescale > 0.0) || !std::isfinite(rescale))
  {
    throw std::runtime_error("configuration: mass rescale is invalid");
  }

  for(unsigned j=0; j<objects.size(); j++)
  {
    meshes[j]->scaleXYZ(rescale);
    objects[j].setMesh(*meshes[j]);
    objects[j].setRad(enclosingRadius(meshes[j], objects[j]));
    const iREAL mt = meshes[j]->computeMass(material);
    if (!(mt > 0.0) || !std::isfinite(mt))
    {
      throw std::runtime_error("configuration: scaled mesh has invalid mass");
    }
    objects[j].setMass(mt);
  }
}

 void delta::world::configuration::uniCubeGeometry(
    iREAL 											totalMass,
    int 												noPointsPerParticle,
    std::vector<delta::world::structure::Object>&		objects)
{
  if (objects.empty()) return;
  (void)noPointsPerParticle;
  delta::geometry::material::MaterialType material = objects[0].getMaterial();
  const iREAL radius = equivalentSphereRadius(totalMass, objects.size(), material);

  /* NOTE: Object::setMesh(Mesh&) stores this raw pointer (_mesh = &mesh), it
   * does not copy the mesh data. The meshes must therefore outlive the
   * objects and must NOT be deleted here; ownership is shared by reference,
   * which currently leaks once the objects die (Object::~Object is empty).
   * Documented as a known limitation, not fixed by deletion. */
  std::vector<delta::geometry::mesh::Mesh*> meshes;
  iREAL reMassTotal = 0;

  for(unsigned i=0; i<objects.size(); i++)
  {
    std::array<iREAL, 3> pos = objects[i].getCentre();
    iREAL position[3] = {pos[0], pos[1], pos[2]};

    delta::geometry::mesh::Mesh *mesh = delta::geometry::hull::generateHullCube(position, radius*2, radius*2, radius*2, 0, 0, 0, 0);
    if (mesh == nullptr) throw std::runtime_error("configuration: mesh generation failed");
    objects[i].setMesh(*mesh);
    objects[i].setRad(enclosingRadius(mesh, objects[i]));

    const iREAL mt = mesh->computeMass(material);
    if (!(mt > 0.0) || !std::isfinite(mt))
    {
      throw std::runtime_error("configuration: generated cube has invalid mass");
    }
    objects[i].setMass(mt);
    meshes.push_back(mesh);
    reMassTotal += mt;
  }

  if (!(reMassTotal > 0.0) || !std::isfinite(reMassTotal))
  {
    throw std::runtime_error("configuration: initial cube mass is invalid");
  }
  const iREAL rescale = std::pow((totalMass/reMassTotal), 1.0/3.0);
  if (!(rescale > 0.0) || !std::isfinite(rescale))
  {
    throw std::runtime_error("configuration: mass rescale is invalid");
  }

  for(unsigned j=0; j<objects.size(); j++)
  {
    meshes[j]->scaleXYZ(rescale);
    objects[j].setMesh(*meshes[j]);
    objects[j].setRad(enclosingRadius(meshes[j], objects[j]));
    const iREAL mt = meshes[j]->computeMass(material);
    if (!(mt > 0.0) || !std::isfinite(mt))
    {
      throw std::runtime_error("configuration: scaled cube has invalid mass");
    }
    objects[j].setMass(mt);
  }
}

 void delta::world::configuration::nonUniSphereRadius(
    iREAL 											totalMass,
    iREAL 											subcellx,
    std::vector<delta::world::structure::Object>&		objects)
{
  if (objects.empty()) return;

  delta::geometry::material::MaterialType material = objects[0].getMaterial();
  const iREAL baseRadius = equivalentSphereRadius(totalMass, objects.size(), material);
  (void)subcellx;

  iREAL mindiam = baseRadius;
  iREAL maxdiam = baseRadius*2;

  std::vector<iREAL> rad;
  iREAL reMassTotal = 0;
  for(unsigned i=0; i<objects.size(); i++)
  {
    iREAL particleDiameter = mindiam + (iREAL)(rand()) / ((iREAL) (RAND_MAX/(maxdiam-mindiam)));
    rad.push_back(particleDiameter/2);

    reMassTotal += (4.0/3.0) * kPi * std::pow(particleDiameter/2,3) * densityOf(material);
  }

  if (!(reMassTotal > 0.0) || !std::isfinite(reMassTotal))
  {
    throw std::runtime_error("configuration: initial sphere mass is invalid");
  }
  const iREAL rescale = std::pow((totalMass/reMassTotal), 1.0/3.0);
  if (!(rescale > 0.0) || !std::isfinite(rescale))
  {
    throw std::runtime_error("configuration: sphere mass rescale is invalid");
  }

  for(unsigned i=0; i<rad.size(); i++)
  {
    rad[i] = rad[i] * rescale;
    setSphereProperties(objects[i], rad[i], material);
  }
}

 void delta::world::configuration::nonUniMeshGeometry(
    iREAL 											totalMass,
    iREAL 											subcellx,
	int 												meshDensity,
	std::vector<delta::world::structure::Object>&	objects)
{
  if (objects.empty()) return;
  delta::geometry::material::MaterialType material = objects[0].getMaterial();
  const iREAL baseRadius = equivalentSphereRadius(totalMass, objects.size(), material);
  (void)subcellx;

  iREAL mindiam = baseRadius;
  iREAL maxdiam = baseRadius*2;

  std::vector<iREAL> rad;
  /* NOTE: Object::setMesh(Mesh&) stores this raw pointer (_mesh = &mesh), it
   * does not copy the mesh data. The meshes must therefore outlive the
   * objects and must NOT be deleted here; ownership is shared by reference,
   * which currently leaks once the objects die (Object::~Object is empty).
   * Documented as a known limitation, not fixed by deletion. */
  std::vector<delta::geometry::mesh::Mesh*> meshes;
  iREAL reMassTotal = 0;

  for(unsigned i=0; i<objects.size(); i++)
  {
    iREAL particleDiameter = mindiam + (iREAL)(rand()) / ((iREAL) (RAND_MAX/(maxdiam-mindiam)));
    iREAL radius = particleDiameter/2;
    rad.push_back(radius);

    iREAL position[3] = { objects[i].getCentre()[0], objects[i].getCentre()[1], objects[i].getCentre()[2]};

    delta::geometry::mesh::Mesh *mesh =
    	  delta::geometry::primitive::granulate::generateParticle(position, (radius*2), meshDensity);
    if (mesh == nullptr) throw std::runtime_error("configuration: mesh generation failed");
    objects[i].setMesh(*mesh);
    objects[i].setRad(enclosingRadius(mesh, objects[i]));

    const iREAL mt = mesh->computeMass(material);
    if (!(mt > 0.0) || !std::isfinite(mt))
    {
      throw std::runtime_error("configuration: generated mesh has invalid mass");
    }
    objects[i].setMass(mt);
    meshes.push_back(mesh);
    reMassTotal += mt;
  }

  if (!(reMassTotal > 0.0) || !std::isfinite(reMassTotal))
  {
    throw std::runtime_error("configuration: initial mesh mass is invalid");
  }
  const iREAL rescale = std::pow((totalMass/reMassTotal), 1.0/3.0);
  if (!(rescale > 0.0) || !std::isfinite(rescale))
  {
    throw std::runtime_error("configuration: mesh mass rescale is invalid");
  }

  for(unsigned j=0; j<objects.size(); j++)
  {
    meshes[j]->scaleXYZ(rescale);
    objects[j].setMesh(*meshes[j]);
    objects[j].setRad(enclosingRadius(meshes[j], objects[j]));
    const iREAL mt = meshes[j]->computeMass(material);
    if (!(mt > 0.0) || !std::isfinite(mt))
    {
      throw std::runtime_error("configuration: scaled mesh has invalid mass");
    }
    objects[j].setMass(mt);
  }
}

 void delta::world::configuration::nonUniCubeGeometry(
  iREAL 											totalMass,
  iREAL 											subcellx,
  int 											meshDensity,
  std::vector<delta::world::structure::Object>&	objects)
{
   if (objects.empty()) return;
   (void)meshDensity;
   delta::geometry::material::MaterialType material = objects[0].getMaterial();
   const iREAL baseRadius = equivalentSphereRadius(totalMass, objects.size(), material);
   (void)subcellx;

   iREAL mindiam = baseRadius;
   iREAL maxdiam = baseRadius*2;

   std::vector<iREAL> rad;
   /* NOTE: Object::setMesh(Mesh&) stores this raw pointer (_mesh = &mesh), it
   * does not copy the mesh data. The meshes must therefore outlive the
   * objects and must NOT be deleted here; ownership is shared by reference,
   * which currently leaks once the objects die (Object::~Object is empty).
   * Documented as a known limitation, not fixed by deletion. */
  std::vector<delta::geometry::mesh::Mesh*> meshes;
   iREAL reMassTotal = 0;

   for(unsigned i=0; i<objects.size(); i++)
   {
     iREAL particleDiameter = mindiam + (iREAL)(rand()) / ((iREAL) (RAND_MAX/(maxdiam-mindiam)));
     iREAL radius = particleDiameter/2;
     rad.push_back(radius);

     iREAL position[3] = { objects[i].getCentre()[0], objects[i].getCentre()[1], objects[i].getCentre()[2]};

     delta::geometry::mesh::Mesh *mesh = delta::geometry::hull::generateHullCube(position, radius*2, radius*2, radius*2, 0, 0, 0, 0);
     if (mesh == nullptr) throw std::runtime_error("configuration: mesh generation failed");
     objects[i].setMesh(*mesh);
     objects[i].setRad(enclosingRadius(mesh, objects[i]));

     const iREAL mt = mesh->computeMass(material);
     if (!(mt > 0.0) || !std::isfinite(mt))
     {
       throw std::runtime_error("configuration: generated cube has invalid mass");
     }
     objects[i].setMass(mt);
     meshes.push_back(mesh);
     reMassTotal += mt;
   }

   if (!(reMassTotal > 0.0) || !std::isfinite(reMassTotal))
   {
     throw std::runtime_error("configuration: initial cube mass is invalid");
   }
   const iREAL rescale = std::pow((totalMass/reMassTotal), 1.0/3.0);
   if (!(rescale > 0.0) || !std::isfinite(rescale))
   {
     throw std::runtime_error("configuration: cube mass rescale is invalid");
   }

   for(unsigned j=0; j<objects.size(); j++)
   {
     meshes[j]->scaleXYZ(rescale);
     objects[j].setMesh(*meshes[j]);
     objects[j].setRad(enclosingRadius(meshes[j], objects[j]));
     const iREAL mt = meshes[j]->computeMass(material);
     if (!(mt > 0.0) || !std::isfinite(mt))
     {
       throw std::runtime_error("configuration: scaled cube has invalid mass");
     }
     objects[j].setMass(mt);
   }
}
