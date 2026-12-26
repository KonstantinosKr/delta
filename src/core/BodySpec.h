/*
 * BodySpec.h - a named, validated way to describe one body.
 *
 * Why this exists: the Object constructors take ten positional arguments, three
 * of which are booleans (obstacle, friction, convex) and three of which are
 * std::array<iREAL,3> in a row (centre, linear, angular). A call site reads
 *
 *     Object("sphere", r, id, centre, WOOD, false, true, true, eps, lin, ang)
 *
 * which gives the compiler nothing to complain about if `lin` and `ang` are
 * swapped, and no way at all to tell which boolean is which. A BodySpec is
 * built by name and converts to Object once, at the end.
 *
 * On initial forces: an impulse applied once at t=0 is exactly a velocity
 * increment, so `impulse()` is the mechanism - there is no force field to seed,
 * because the integrator never stores one (deriveForces recomputes from contacts
 * every step). Sustained body-fixed forces are a different feature and are not
 * represented here.
 */

#ifndef DELTA_CORE_BODYSPEC_H_
#define DELTA_CORE_BODYSPEC_H_

#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/delta.h"
#include "core/io/read.h"
#include "dim3/geometry/material.h"
#include "dim3/geometry/operators/physics.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

namespace delta {
namespace core {

class BodySpec
{
public:
  enum Shape { Sphere, Mesh };

  /* ---- factories: the two ways a body is described in practice ---- */

  /* A sphere. Its mass comes from the density of a solid sphere of `radius`. */
  static BodySpec sphere(std::array<iREAL, 3> centre, iREAL radius)
  {
    BodySpec s;
    s._shape  = Sphere;
    s._centre = centre;
    s._radius = radius;
    return s;
  }

  /* An arbitrary mesh, scaled so its bounding diagonal is `size`.
   * The file is not read until mass()/inertia()/build() needs it. */
  static BodySpec mesh (const std::string& path, std::array<iREAL, 3> centre,
                        iREAL size)
  {
    if (!(size > 0.0))
    {
      throw std::logic_error("BodySpec::mesh: size must be positive");
    }
    BodySpec s;
    s._shape  = Mesh;
    s._centre = centre;
    s._radius = size;
    s._meshPath = path;
    s._scaleMeshToSize = true;
    return s;
  }

  /* A pre-built mesh the caller owns the lifetime of. */
  static BodySpec withMesh(delta::geometry::mesh::Mesh* mesh,
                           std::array<iREAL, 3> centre)
  {
    if (mesh == nullptr)
    {
      throw std::logic_error("BodySpec::withMesh: mesh is null");
    }
    BodySpec s;
    s._shape = Mesh;
    s._centre = centre;
    s._mesh = mesh;
    return s;
  }

  /* ---- by-name setters ------------------------------------------- */

  BodySpec& id(int v)            { _id = v; return *this; }
  BodySpec& density(iREAL v)     { _density = v; return *this; }

  /* Freeze in place: infinite mass, no integration. */
  BodySpec& obstacle()           { _obstacle = true; return *this; }
  BodySpec& frictionless()       { _friction = false; return *this; }
  BodySpec& concave()            { _convex = false; return *this; }

  /* Contact reach beyond the geometry. Two bodies touch when the gap between
   * their surfaces is under epsilonA + epsilonB. */
  BodySpec& epsilon(iREAL v)     { _epsilon = v; return *this; }

  /* Initial velocity. Use this directly when you know the velocity. */
  BodySpec& velocity(std::array<iREAL, 3> v)        { _velocity = v; return *this; }
  BodySpec& angularVelocity(std::array<iREAL, 3> w) { _omega = w; return *this; }

  /* Initial velocity from a one-shot impulse over `duration`.
   * v0 = F * duration / mass. This is the same thing as velocity(): the
   * integrator has no force accumulator, so an impulse only exists as the
   * velocity it leaves behind. Throws if the mass would be zero. */
  BodySpec& impulse(std::array<iREAL, 3> f, iREAL duration)
  {
    /* An obstacle is integrated to zero mass, so nothing moves it and a velocity
     * set here would be silently discarded. Say so rather than pretend. */
    if (_obstacle)
    {
      throw std::logic_error("BodySpec::impulse: body is an obstacle "
                             "(infinite mass); an impulse cannot move it");
    }
    const iREAL m = mass();
    if (!(m > 0.0))
    {
      throw std::logic_error("BodySpec::impulse: body has zero mass");
    }
    _velocity = {{ f[0] * duration / m,
                   f[1] * duration / m,
                   f[2] * duration / m }};
    return *this;
  }

  /* Rotational kick from an angular impulse: w0 = I^-1 * (tau * duration),
   * using the full triangulated inertia tensor (or the exact solid-sphere
   * tensor), not a scalar isotropic approximation. */
  BodySpec& angularImpulse(std::array<iREAL, 3> tau, iREAL duration)
  {
    if (_obstacle)
    {
      throw std::logic_error("BodySpec::angularImpulse: body is an obstacle");
    }
    const std::array<iREAL, 9> tensor = inertiaTensor();
    iREAL inverse[9];
    iREAL raw[9];
    for (int k = 0; k < 9; ++k) raw[k] = tensor[k];
    delta::geometry::operators::physics::computeInverseInertia(
        raw, inverse, false);
    if (!(inverse[0] > 0.0 || inverse[4] > 0.0 || inverse[8] > 0.0) &&
        !(inverse[1] != 0.0 || inverse[2] != 0.0 || inverse[3] != 0.0 ||
          inverse[5] != 0.0 || inverse[6] != 0.0 || inverse[7] != 0.0))
    {
      throw std::logic_error("BodySpec::angularImpulse: body has zero inertia");
    }
    const iREAL scaled[3] = {tau[0] * duration, tau[1] * duration,
                             tau[2] * duration};
    /* Column-major 3x3 storage matches dynamics/properties. */
    _omega = {{ inverse[0] * scaled[0] + inverse[3] * scaled[1] +
                    inverse[6] * scaled[2],
                inverse[1] * scaled[0] + inverse[4] * scaled[1] +
                    inverse[7] * scaled[2],
                inverse[2] * scaled[0] + inverse[5] * scaled[1] +
                    inverse[8] * scaled[2] }};
    return *this;
  }

  /* ---- read-back, also used by the tests ---- */

  Shape  shape()  const { return _shape; }
  int    id()     const { return _id; }
  iREAL  radius() const { return _radius; }
  bool   isObstacle() const { return _obstacle; }
  const std::array<iREAL, 3>& velocity() const { return _velocity; }

  /* Solid-sphere mass from the density. A mesh body uses its triangulated
   * volume times the same density, matching the runtime mesh mass source. */
  iREAL mass() const
  {
    const iREAL pi = 3.14159265358979323846;
    if (_shape == Sphere)
    {
      return _density * (4.0 / 3.0) * pi * _radius * _radius * _radius;
    }

    std::unique_ptr<delta::geometry::mesh::Mesh> owned;
    delta::geometry::mesh::Mesh* mesh = meshForRead(owned);
    return mesh->computeMass(_material) * (_density / materialDensity());
  }

  /* Full inertia tensor (column-major) from physics::computeInertia for
   * meshes, scaled to this BodySpec's density; exact solid-sphere tensor for
   * spheres. */
  std::array<iREAL, 9> inertiaTensor() const
  {
    if (_shape == Sphere)
    {
      const iREAL I = 0.4 * mass() * _radius * _radius;
      return {{ I, 0.0, 0.0, 0.0, I, 0.0, 0.0, 0.0, I }};
    }
    std::unique_ptr<delta::geometry::mesh::Mesh> owned;
    delta::geometry::mesh::Mesh* mesh = meshForRead(owned);
    iREAL geomMass = 0.0, centre[3], tensor[9];
    mesh->computeInertia(_material, geomMass, centre, tensor);
    const iREAL ratio = _density / materialDensity();
    std::array<iREAL, 9> out;
    for (int k = 0; k < 9; ++k) out[k] = tensor[k] * ratio;
    return out;
  }

  /* Scalar mean moment of inertia for callers that still ask for one. */
  iREAL inertia() const
  {
    const std::array<iREAL, 9> t = inertiaTensor();
    return (t[0] + t[4] + t[8]) / 3.0;
  }

  /* Convert to the type the engine consumes. Reads the mesh file here. */
  delta::world::structure::Object build() const
  {
    if (_density <= 0.0)
    {
      throw std::logic_error("BodySpec: density must be positive");
    }
    if (_shape == Sphere && !(_radius > 0.0))
    {
      throw std::logic_error("BodySpec: sphere needs a positive radius");
    }
    if (_shape == Mesh && _scaleMeshToSize && !(_radius > 0.0))
    {
      throw std::logic_error("BodySpec: mesh needs a positive size");
    }

    delta::geometry::mesh::Mesh* mesh = nullptr;
    /* A freshly read mesh has no owner; keep it alive until the Object takes
     * the raw pointer, so an exception on the way there cannot leak it. */
    std::unique_ptr<delta::geometry::mesh::Mesh> loaded;
    if (_shape == Mesh)
    {
      if (_mesh != nullptr)
      {
        mesh = _mesh;
      }
      else
      {
        loaded.reset(meshPointer());
        mesh = loaded.get();
      }
    }

    delta::world::structure::Object o =
        (_shape == Sphere)
          ? delta::world::structure::Object(
                "sphere", _radius, _id, _centre, _material,
                _obstacle, _friction, _convex, _epsilon, _velocity, _omega)
          : delta::world::structure::Object(
                "mesh", _id, mesh, _centre, _material,
                _obstacle, _friction, _convex, _epsilon, _velocity, _omega);
    /* Object's mesh ctor stores the pointer, so it now owns the lifetime of
     * the loaded mesh (Object does not free it in its destructor). */
    loaded.release();

    if (_shape == Sphere)
    {
      o.setMass(_obstacle ? 0.0 : mass());
    }
    else
    {
      /* Object's mesh ctor integrated at the material density. Rescale mass
       * and inertia to this BodySpec's density so mass()/inertia()/impulse()
       * agree with what ParticleRecord will read from the Object. */
      iREAL geomMass = 0.0, centre[3], tensor[9], inverse[9];
      mesh->computeInertia(_material, geomMass, centre, tensor);
      const iREAL ratio = _density / materialDensity();
      for (int k = 0; k < 9; ++k) tensor[k] *= ratio;
      o.setMass(_obstacle ? 0.0 : geomMass * ratio);
      o.setInertia(tensor);
      o.setCentreOfMass(centre);
      mesh->computeInverseInertia(tensor, inverse, _obstacle);
      o.setInverse(inverse);
    }
    return o;
  }

private:
  BodySpec()
  {
    _velocity = {{0.0, 0.0, 0.0}};
    _omega    = {{0.0, 0.0, 0.0}};
    _centre   = {{0.0, 0.0, 0.0}};
  }

  delta::geometry::mesh::Mesh* meshPointer() const
  {
    if (_mesh) return _mesh;
    if (_meshPath.empty())
    {
      throw std::logic_error("BodySpec: mesh body without a path or a mesh");
    }
    delta::geometry::mesh::Mesh* mesh =
        delta::core::io::readPartGeometry(_meshPath);
    if (_scaleMeshToSize)
    {
      const iREAL diagonal = mesh->computeDiagonal();
      if (!(diagonal > 0.0))
      {
        delete mesh;
        throw std::logic_error("BodySpec::mesh: mesh has zero bounding diagonal");
      }
      mesh->scaleXYZ(_radius / diagonal);
    }
    return mesh;
  }

  delta::geometry::mesh::Mesh* meshForRead(
      std::unique_ptr<delta::geometry::mesh::Mesh>& owned) const
  {
    if (_mesh) return _mesh;
    owned.reset(meshPointer());
    return owned.get();
  }

  iREAL materialDensity() const
  {
    auto it = delta::geometry::material::materialToDensitymap.find(_material);
    if (it == delta::geometry::material::materialToDensitymap.end())
    {
      throw std::logic_error("BodySpec: material has no density");
    }
    return it->second;
  }

  Shape         _shape   = Sphere;
  int           _id      = 0;
  std::array<iREAL, 3> _centre   = {{0.0, 0.0, 0.0}};
  std::array<iREAL, 3> _velocity = {{0.0, 0.0, 0.0}};
  std::array<iREAL, 3> _omega    = {{0.0, 0.0, 0.0}};

  iREAL         _radius  = 0.0;
  iREAL         _density = 1000.0;      /* default mass density for this spec */
  iREAL         _epsilon = 0.0;
  bool          _obstacle = false;
  bool          _friction = true;
  bool          _convex   = true;

  std::string   _meshPath;
  delta::geometry::mesh::Mesh* _mesh = nullptr;
  bool          _scaleMeshToSize = false;
  delta::geometry::material::MaterialType _material =
      delta::geometry::material::MaterialType::WOOD;
};

}  /* namespace core */
}  /* namespace delta */

#endif /* DELTA_CORE_BODYSPEC_H_ */
