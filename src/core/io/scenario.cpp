/*
 * scenario.cpp
 *
 * Version-1 scenarios are the UI/CLI scenario format. This file is the one
 * validator: unknown keys, non-finite numbers, bad references and unreadable
 * mesh files all throw std::runtime_error with the offending JSON path so the
 * CLI can print `error: <what>` and exit 1.
 */

#include "scenario.h"
#include "core/io/json.hpp"
#include "core/io/read.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <unordered_map>

namespace delta {
namespace core {
namespace io {

namespace {

typedef nlohmann::json Json;

const iREAL kPi = 3.14159265358979323846;

[[noreturn]] void failAt(const std::string& ctx, const std::string& msg)
{
  throw std::runtime_error(ctx.empty() ? msg : ctx + ": " + msg);
}

void checkObject(const Json& value, const std::string& ctx)
{
  if (!value.is_object()) { failAt(ctx, "expected a JSON object"); }
}

void checkKeys(const Json& value, const std::set<std::string>& allowed,
               const std::string& ctx)
{
  checkObject(value, ctx);
  for (Json::const_iterator it = value.begin(); it != value.end(); ++it)
  {
    if (!allowed.count(it.key()))
      failAt(ctx, "unknown key '" + it.key() + "'");
  }
}

const Json* member(const Json& obj, const char* key)
{
  Json::const_iterator it = obj.find(key);
  return (it == obj.end()) ? nullptr : &(*it);
}

iREAL numberAt(const Json& value, const std::string& ctx)
{
  if (!value.is_number()) { failAt(ctx, "expected a finite number"); }
  const double d = value.get<double>();
  if (!std::isfinite(d)) { failAt(ctx, "must be finite"); }
  return static_cast<iREAL>(d);
}

int integerAt(const Json& value, const std::string& ctx)
{
  if (!(value.is_number_integer() || value.is_number_unsigned()))
    failAt(ctx, "expected an integer");
  if (value.is_number_unsigned())
  {
    const unsigned long long u = value.get<unsigned long long>();
    if (u > static_cast<unsigned long long>(std::numeric_limits<int>::max()))
      failAt(ctx, "integer out of range");
    return static_cast<int>(u);
  }
  const long long v = value.get<long long>();
  if (v < static_cast<long long>(std::numeric_limits<int>::min()) ||
      v > static_cast<long long>(std::numeric_limits<int>::max()))
    failAt(ctx, "integer out of range");
  return static_cast<int>(v);
}

bool boolAt(const Json& value, const std::string& ctx)
{
  if (!value.is_boolean()) { failAt(ctx, "expected true or false"); }
  return value.get<bool>();
}

std::string stringAt(const Json& value, const std::string& ctx)
{
  if (!value.is_string()) { failAt(ctx, "expected a string"); }
  return value.get<std::string>();
}

std::array<iREAL, 3> vec3At(const Json& value, const std::string& ctx)
{
  if (!value.is_array() || value.size() != 3)
    failAt(ctx, "expected an array of 3 numbers");
  std::array<iREAL, 3> out;
  for (int d = 0; d < 3; ++d)
    out[d] = numberAt(value[static_cast<std::size_t>(d)],
                      ctx + "[" + std::to_string(d) + "]");
  return out;
}

std::array<double, 4> quatAt(const Json& value, const std::string& ctx)
{
  if (!value.is_array() || value.size() != 4)
    failAt(ctx, "expected a unit quaternion [w, x, y, z]");
  std::array<double, 4> q;
  for (int d = 0; d < 4; ++d)
    q[static_cast<std::size_t>(d)] = numberAt(
        value[static_cast<std::size_t>(d)], ctx + "[" + std::to_string(d) + "]");
  const double norm = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (!(norm > 1e-12)) { failAt(ctx, "quaternion must have non-zero length"); }
  if (std::fabs(norm - 1.0) > 1e-3)
    failAt(ctx, "quaternion must be unit length (norm=" + std::to_string(norm) + ")");
  for (int d = 0; d < 4; ++d) q[static_cast<std::size_t>(d)] /= norm;
  return q;
}

bool isIdentityQuat(const std::array<double, 4>& q)
{
  return std::fabs(q[0] - 1.0) < 1e-12 && std::fabs(q[1]) < 1e-12 &&
         std::fabs(q[2]) < 1e-12 && std::fabs(q[3]) < 1e-12;
}

std::string lowerString(std::string s)
{
  for (std::size_t i = 0; i < s.size(); ++i)
    s[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
  return s;
}

iREAL materialDensity(delta::geometry::material::MaterialType type)
{
  std::map<delta::geometry::material::MaterialType, iREAL>::const_iterator it =
      delta::geometry::material::materialToDensitymap.find(type);
  return (it == delta::geometry::material::materialToDensitymap.end())
             ? 20000.0 : it->second;
}

delta::geometry::material::MaterialType materialTypeFor(const std::string& id)
{
  const std::string lower = lowerString(id);
  if (lower == "gold") return delta::geometry::material::MaterialType::GOLD;
  if (lower == "graphite") return delta::geometry::material::MaterialType::GRAPHITE;
  return delta::geometry::material::MaterialType::WOOD;
}

/* Rotate a point around `centre` by a normalised [w,x,y,z] quaternion. */
std::array<iREAL, 3> rotatePoint(const std::array<double, 4>& q,
                                 const iREAL p[3], const iREAL c[3])
{
  const double x = static_cast<double>(p[0] - c[0]);
  const double y = static_cast<double>(p[1] - c[1]);
  const double z = static_cast<double>(p[2] - c[2]);
  const double w = q[0], qx = q[1], qy = q[2], qz = q[3];
  const double r00 = 1.0 - 2.0 * (qy * qy + qz * qz);
  const double r01 = 2.0 * (qx * qy - qz * w);
  const double r02 = 2.0 * (qx * qz + qy * w);
  const double r10 = 2.0 * (qx * qy + qz * w);
  const double r11 = 1.0 - 2.0 * (qx * qx + qz * qz);
  const double r12 = 2.0 * (qy * qz - qx * w);
  const double r20 = 2.0 * (qx * qz - qy * w);
  const double r21 = 2.0 * (qy * qz + qx * w);
  const double r22 = 1.0 - 2.0 * (qx * qx + qy * qy);
  return {{ static_cast<iREAL>(c[0] + r00 * x + r01 * y + r02 * z),
            static_cast<iREAL>(c[1] + r10 * x + r11 * y + r12 * z),
            static_cast<iREAL>(c[2] + r20 * x + r21 * y + r22 * z) }};
}

/* Scale/rotate an already constructed mesh about its geometric centroid.
 * Mesh only exposes its flat triangle soup; rebuilding from the transformed
 * SoA stream preserves triangles and lets the mesh recompute its bounds. */
void transformMesh(std::unique_ptr<delta::geometry::mesh::Mesh>& mesh,
                   iREAL scale, const std::array<double, 4>& q,
                   const std::string& ctx)
{
  if (!mesh || mesh->getTriangleFaces().empty())
    failAt(ctx, "mesh has no triangles");

  if (scale != 1.0)
  {
    if (!(scale > 0.0) || !std::isfinite(static_cast<double>(scale)))
      failAt(ctx + ".scale", "must be positive and finite");
    mesh->scaleXYZ(scale);
  }
  if (isIdentityQuat(q)) return;

  std::vector<iREAL> xs = mesh->getXCoordinatesAsVector();
  std::vector<iREAL> ys = mesh->getYCoordinatesAsVector();
  std::vector<iREAL> zs = mesh->getZCoordinatesAsVector();
  if (xs.empty() || xs.size() != ys.size() || xs.size() != zs.size())
    failAt(ctx, "mesh coordinate arrays are empty or inconsistent");
  iREAL c[3] = {0.0, 0.0, 0.0};
  const std::size_t n = xs.size();
  for (std::size_t i = 0; i < n; ++i)
  {
    c[0] += xs[i]; c[1] += ys[i]; c[2] += zs[i];
  }
  c[0] /= static_cast<iREAL>(n);
  c[1] /= static_cast<iREAL>(n);
  c[2] /= static_cast<iREAL>(n);
  for (std::size_t i = 0; i < n; ++i)
  {
    const iREAL p[3] = {xs[i], ys[i], zs[i]};
    const std::array<iREAL, 3> r = rotatePoint(q, p, c);
    xs[i] = r[0]; ys[i] = r[1]; zs[i] = r[2];
  }
  std::unique_ptr<delta::geometry::mesh::Mesh> rotated(
      new delta::geometry::mesh::Mesh(xs, ys, zs));
  mesh.swap(rotated);
}

std::string parentDirectory(const std::string& path)
{
  const std::string::size_type slash = path.find_last_of('/');
  if (slash == std::string::npos) return std::string();
  if (slash == 0) return std::string("/");
  return path.substr(0, slash);
}

bool isDirectory(const std::string& path)
{
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void ensureParentDirectories(const std::string& filePath)
{
  const std::string dir = parentDirectory(filePath);
  if (dir.empty()) return;
  std::string current;
  std::size_t i = 0;
  if (dir[0] == '/') { current = "/"; i = 1; }
  while (i < dir.size())
  {
    const std::size_t next = dir.find('/', i);
    const std::string part = dir.substr(i, next == std::string::npos ? std::string::npos : next - i);
    if (!part.empty())
    {
      if (!current.empty() && current != "/") current += "/";
      current += part;
      if (!isDirectory(current))
      {
        if (::mkdir(current.c_str(), 0777) != 0 && !isDirectory(current))
          throw std::runtime_error("cannot create directory '" + current + "'");
      }
    }
    if (next == std::string::npos) break;
    i = next + 1;
  }
}

struct ParsedMaterial
{
  ScenarioMaterial data;
  delta::geometry::material::MaterialType type;
};

struct ContactBuilder
{
  delta::core::ContactParams params;

  void read(const Json& value, const std::string& ctx)
  {
    checkKeys(value,
              {"spring", "dashpot", "friction", "frictionLaw",
               "staticFriction", "dynamicFriction", "restitution",
               "rollingFriction", "youngModulus", "characteristicSize",
               "tangentialStiffness", "stabilityFraction"},
              ctx);
    const Json* v = member(value, "spring");
    if (v) { const iREAL x = numberAt(*v, ctx + ".spring"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".spring", "must be >= 0 (or -1 to keep default)"); params.spring = x; } }
    v = member(value, "dashpot");
    if (v) { const iREAL x = numberAt(*v, ctx + ".dashpot"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".dashpot", "must be >= 0 (or -1 to keep default)"); params.dashpot = x; } }
    v = member(value, "friction");
    if (v) { const iREAL x = numberAt(*v, ctx + ".friction"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".friction", "must be >= 0"); params.friction = x; } }
    v = member(value, "staticFriction");
    if (v) { const iREAL x = numberAt(*v, ctx + ".staticFriction"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".staticFriction", "must be >= 0 (or -1 to keep default)"); params.staticFriction = x; } }
    v = member(value, "dynamicFriction");
    if (v) { const iREAL x = numberAt(*v, ctx + ".dynamicFriction"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".dynamicFriction", "must be >= 0 (or -1 to keep default)"); params.dynamicFriction = x; } }
    v = member(value, "restitution");
    if (v) { const iREAL x = numberAt(*v, ctx + ".restitution"); if (x != -1.0) { if (x < 0.0 || x > 1.0) failAt(ctx + ".restitution", "must be in [0, 1] (or -1 to keep default)"); params.restitution = x; } }
    v = member(value, "rollingFriction");
    if (v) { const iREAL x = numberAt(*v, ctx + ".rollingFriction"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".rollingFriction", "must be >= 0"); params.rollingFriction = x; } }
    v = member(value, "youngModulus");
    if (v) { const iREAL x = numberAt(*v, ctx + ".youngModulus"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".youngModulus", "must be >= 0"); params.youngModulus = x; } }
    v = member(value, "characteristicSize");
    if (v) { const iREAL x = numberAt(*v, ctx + ".characteristicSize"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".characteristicSize", "must be >= 0"); params.characteristicSize = x; } }
    v = member(value, "tangentialStiffness");
    if (v) { const iREAL x = numberAt(*v, ctx + ".tangentialStiffness"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".tangentialStiffness", "must be >= 0"); params.tangentialStiffness = x; } }
    v = member(value, "stabilityFraction");
    if (v) { const iREAL x = numberAt(*v, ctx + ".stabilityFraction"); if (x != -1.0) { if (x < 0.0) failAt(ctx + ".stabilityFraction", "must be >= 0"); params.stabilityFraction = x; } }
    v = member(value, "frictionLaw");
    if (v)
    {
      const std::string law = stringAt(*v, ctx + ".frictionLaw");
      if (law == "persistent")
        params.frictionLaw = delta::core::ContactLaw::PersistentTangentialSpring;
      else if (law == "legacy")
        params.frictionLaw = delta::core::ContactLaw::LegacyVelocityDamping;
      else
        failAt(ctx + ".frictionLaw", "unknown frictionLaw '" + law +
                                         "' (expected persistent or legacy)");
    }
  }
};

void parseMaterials(const Json& root, LoadedScenario& loaded,
                    std::unordered_map<std::string, ParsedMaterial>& byId,
                    const std::string& ctx)
{
  const Json* mats = member(root, "materials");
  if (!mats) return;
  if (!mats->is_array()) failAt(ctx + ".materials", "expected an array");
  for (std::size_t i = 0; i < mats->size(); ++i)
  {
    const std::string mctx = ctx + ".materials[" + std::to_string(i) + "]";
    const Json& m = (*mats)[i];
    checkKeys(m, {"id", "density"}, mctx);
    ParsedMaterial pm;
    const Json* id = member(m, "id");
    if (!id) failAt(mctx, "missing required key 'id'");
    pm.data.id = stringAt(*id, mctx + ".id");
    if (pm.data.id.empty()) failAt(mctx + ".id", "must not be empty");
    if (byId.count(pm.data.id))
      failAt(mctx + ".id", "duplicate material id '" + pm.data.id + "'");
    const Json* v = member(m, "density");
    if (v) { pm.data.density = numberAt(*v, mctx + ".density"); if (!(pm.data.density > 0.0)) failAt(mctx + ".density", "must be positive"); }
    pm.type = materialTypeFor(pm.data.id);
    loaded.materials.push_back(pm.data);
    byId[pm.data.id] = pm;
  }
}

struct MaterialRef
{
  iREAL density = 20000.0;
  delta::geometry::material::MaterialType type = delta::geometry::material::MaterialType::WOOD;
};

MaterialRef resolveMaterial(const Json& body, const std::string& ctx,
                            const std::unordered_map<std::string, ParsedMaterial>& byId)
{
  MaterialRef ref;
  const Json* m = member(body, "material");
  if (!m) return ref;
  const std::string id = stringAt(*m, ctx + ".material");
  if (id.empty()) return ref;  /* empty means unset, uses default material */
  std::unordered_map<std::string, ParsedMaterial>::const_iterator it = byId.find(id);
  if (it == byId.end())
  {
    std::string known;
    for (std::unordered_map<std::string, ParsedMaterial>::const_iterator k = byId.begin();
         k != byId.end(); ++k)
    {
      if (!known.empty()) known += ", ";
      known += k->first;
    }
    failAt(ctx + ".material", "unknown material '" + id + "'" +
                                  (known.empty() ? " (no materials declared)" : " (declared: " + known + ")"));
  }
  ref.density = it->second.data.density;
  ref.type = it->second.type;
  return ref;
}

void applyMeshMass(delta::world::structure::Object& o,
                   delta::geometry::mesh::Mesh* mesh,
                   delta::geometry::material::MaterialType type,
                   iREAL density, iREAL explicitMass, bool isObstacle,
                   const std::string& ctx)
{
  iREAL geomMass = 0.0, com[3] = {0, 0, 0}, tensor[9] = {0};
  mesh->computeInertia(type, geomMass, com, tensor);
  if (!(geomMass > 0.0)) geomMass = o.getMass();
  iREAL targetMass = explicitMass;
  if (!(targetMass > 0.0))
    targetMass = geomMass * (density / materialDensity(type));
  if (!std::isfinite(static_cast<double>(targetMass)))
    failAt(ctx, "mesh mass is not finite");
  if (!isObstacle && !(targetMass > 0.0))
    failAt(ctx, "mesh mass must be positive (check mesh volume and material density)");
  if (isObstacle && targetMass < 0.0)
    failAt(ctx, "mesh mass must be >= 0");
  const iREAL scale = (geomMass > 0.0) ? (targetMass / geomMass) : 0.0;
  for (int k = 0; k < 9; ++k) tensor[k] *= scale;
  o.setMass(targetMass);
  o.setInertia(tensor);
  iREAL inverse[9] = {0};
  mesh->computeInverseInertia(tensor, inverse, isObstacle);
  o.setInverse(inverse);
  o.setCentreOfMass(com);
}

}  // namespace

namespace {

void appendSphere(LoadedScenario& loaded,
                  const std::string& ctx,
                  int id,
                  iREAL radius,
                  const std::array<iREAL, 3>& centre,
                  const std::array<iREAL, 3>& velocity,
                  const std::array<iREAL, 3>& angularVelocity,
                  const MaterialRef& mat,
                  bool friction,
                  iREAL epsilon,
                  iREAL explicitMass)
{
  delta::world::structure::Object o(
      "sphere", radius, id, centre, mat.type, false, friction, true,
      epsilon, velocity, angularVelocity);
  iREAL mass = explicitMass;
  if (!(mass > 0.0))
    mass = mat.density * (4.0 / 3.0) * kPi * radius * radius * radius;
  if (!(mass > 0.0) || !std::isfinite(static_cast<double>(mass)))
    failAt(ctx, "sphere mass must be positive and finite");
  o.setMass(mass);
  loaded.bodies.push_back(o);
}

void parseSphereBody(const Json& body, const std::string& ctx,
                     LoadedScenario& loaded, int& nextId,
                     const std::unordered_map<std::string, ParsedMaterial>& byId)
{
  checkKeys(body,
            {"type", "id", "radius", "center", "velocity", "angularVelocity",
             "material", "friction", "epsilon", "mass"},
            ctx);
  const Json* v = member(body, "id");
  int id = nextId;
  if (v) { id = integerAt(*v, ctx + ".id"); if (id < 0) failAt(ctx + ".id", "must be >= 0"); }
  if (id >= std::numeric_limits<int>::max())
    failAt(ctx + ".id", "too large (would overflow the implicit next id)");
  if (id >= nextId) nextId = id + 1;

  v = member(body, "radius");
  if (!v) failAt(ctx, "missing required key 'radius'");
  const iREAL radius = numberAt(*v, ctx + ".radius");
  if (!(radius > 0.0)) failAt(ctx + ".radius", "must be positive");

  std::array<iREAL, 3> centre = {{0.0, 0.0, 0.0}};
  v = member(body, "center");
  if (v) centre = vec3At(*v, ctx + ".center");
  std::array<iREAL, 3> velocity = {{0.0, 0.0, 0.0}};
  v = member(body, "velocity");
  if (v) velocity = vec3At(*v, ctx + ".velocity");
  std::array<iREAL, 3> angular = {{0.0, 0.0, 0.0}};
  v = member(body, "angularVelocity");
  if (v) angular = vec3At(*v, ctx + ".angularVelocity");

  const MaterialRef mat = resolveMaterial(body, ctx, byId);
  bool friction = true;
  v = member(body, "friction");
  if (v) friction = boolAt(*v, ctx + ".friction");
  iREAL epsilon = 0.01;
  v = member(body, "epsilon");
  if (v) { epsilon = numberAt(*v, ctx + ".epsilon"); if (epsilon < 0.0) failAt(ctx + ".epsilon", "must be >= 0"); }
  iREAL mass = 0.0;
  v = member(body, "mass");
  if (v) mass = numberAt(*v, ctx + ".mass");

  appendSphere(loaded, ctx, id, radius, centre, velocity, angular, mat,
               friction, epsilon, mass);
}

void parseMeshBody(const Json& body, const std::string& ctx,
                   LoadedScenario& loaded, int& nextId,
                   const std::unordered_map<std::string, ParsedMaterial>& byId)
{
  checkKeys(body,
            {"type", "id", "file", "vertices", "triangles", "scale", "center",
             "orientation", "kinematics", "material", "friction", "epsilon",
             "mass", "velocity", "angularVelocity"},
            ctx);
  const Json* v = member(body, "id");
  int id = nextId;
  if (v) { id = integerAt(*v, ctx + ".id"); if (id < 0) failAt(ctx + ".id", "must be >= 0"); }
  if (id >= std::numeric_limits<int>::max())
    failAt(ctx + ".id", "too large (would overflow the implicit next id)");
  if (id >= nextId) nextId = id + 1;

  const Json* file = member(body, "file");
  const Json* verts = member(body, "vertices");
  const Json* tris = member(body, "triangles");
  if (file && (verts || tris))
    failAt(ctx, "specify either 'file' or inline 'vertices'+'triangles', not both");
  if (!file && (!verts || !tris))
    failAt(ctx, "requires 'file' or both inline 'vertices' and 'triangles'");

  std::unique_ptr<delta::geometry::mesh::Mesh> mesh;
  if (file)
  {
    std::string rel = stringAt(*file, ctx + ".file");
    if (rel.empty()) failAt(ctx + ".file", "must not be empty");
    std::string resolved = rel;
    if (rel[0] != '/')
    {
      const std::string dir = parentDirectory(loaded.path);
      resolved = (dir.empty() ? std::string(".") : dir) + "/" + rel;
    }
    try { mesh.reset(readPartGeometry(resolved)); }
    catch (const std::exception& e)
    {
      failAt(ctx + ".file", "cannot load mesh '" + resolved + "': " + e.what());
    }
  }
  else
  {
    if (!verts->is_array() || verts->empty())
      failAt(ctx + ".vertices", "expected a non-empty array of [x, y, z]");
    std::vector<std::array<iREAL, 3> > vertices;
    vertices.reserve(verts->size());
    for (std::size_t i = 0; i < verts->size(); ++i)
      vertices.push_back(vec3At((*verts)[i], ctx + ".vertices[" + std::to_string(i) + "]"));
    if (!tris->is_array() || tris->empty())
      failAt(ctx + ".triangles", "expected a non-empty array of [a, b, c]");
    std::vector<std::array<int, 3> > triangles;
    triangles.reserve(tris->size());
    for (std::size_t i = 0; i < tris->size(); ++i)
    {
      const std::string tctx = ctx + ".triangles[" + std::to_string(i) + "]";
      const Json& t = (*tris)[i];
      if (!t.is_array() || t.size() != 3)
        failAt(tctx, "expected an array of 3 vertex indices");
      std::array<int, 3> tri;
      for (int k = 0; k < 3; ++k)
      {
        tri[k] = integerAt(t[static_cast<std::size_t>(k)],
                           tctx + "[" + std::to_string(k) + "]");
        if (tri[k] < 0 || tri[k] >= static_cast<int>(vertices.size()))
          failAt(tctx + "[" + std::to_string(k) + "]", "vertex index out of range");
      }
      triangles.push_back(tri);
    }
    mesh.reset(new delta::geometry::mesh::Mesh(triangles, vertices));
  }
  if (!mesh || mesh->getTriangleFaces().empty())
    failAt(ctx, "mesh contains no triangles");

  iREAL scale = 1.0;
  v = member(body, "scale");
  if (v) { scale = numberAt(*v, ctx + ".scale"); if (!(scale > 0.0)) failAt(ctx + ".scale", "must be positive"); }
  std::array<double, 4> orientation = {{1.0, 0.0, 0.0, 0.0}};
  v = member(body, "orientation");
  if (v) orientation = quatAt(*v, ctx + ".orientation");
  transformMesh(mesh, scale, orientation, ctx);

  std::array<iREAL, 3> centre = {{0.0, 0.0, 0.0}};
  v = member(body, "center");
  if (v) centre = vec3At(*v, ctx + ".center");
  std::array<iREAL, 3> velocity = {{0.0, 0.0, 0.0}};
  v = member(body, "velocity");
  if (v) velocity = vec3At(*v, ctx + ".velocity");
  std::array<iREAL, 3> angular = {{0.0, 0.0, 0.0}};
  v = member(body, "angularVelocity");
  if (v) angular = vec3At(*v, ctx + ".angularVelocity");

  bool isObstacle = false;
  v = member(body, "kinematics");
  if (v)
  {
    const std::string kin = stringAt(*v, ctx + ".kinematics");
    if (kin == "static") isObstacle = true;
    else if (kin == "free") isObstacle = false;
    else failAt(ctx + ".kinematics", "unknown kinematics '" + kin +
                                         "' (expected static or free)");
  }

  const MaterialRef mat = resolveMaterial(body, ctx, byId);
  bool friction = true;
  v = member(body, "friction");
  if (v) friction = boolAt(*v, ctx + ".friction");
  iREAL epsilon = 0.01;
  v = member(body, "epsilon");
  if (v) { epsilon = numberAt(*v, ctx + ".epsilon"); if (epsilon < 0.0) failAt(ctx + ".epsilon", "must be >= 0"); }
  iREAL mass = 0.0;
  v = member(body, "mass");
  if (v) mass = numberAt(*v, ctx + ".mass");

  delta::geometry::mesh::Mesh* meshPtr = mesh.get();
  loaded.ownedMeshes.push_back(std::move(mesh));
  delta::world::structure::Object o(
      isObstacle ? "obstacle" : "mesh", id, meshPtr, centre, mat.type,
      isObstacle, friction, true, epsilon, velocity, angular);
  applyMeshMass(o, meshPtr, mat.type, mat.density, mass, isObstacle, ctx);
  loaded.bodies.push_back(o);
}

void parseLatticeBody(const Json& body, const std::string& ctx,
                      LoadedScenario& loaded, int& nextId, std::mt19937& rng,
                      const std::unordered_map<std::string, ParsedMaterial>& byId)
{
  checkKeys(body,
            {"type", "shape", "idStart", "count", "origin", "spacing", "radius",
             "jitter", "velocity", "angularVelocity", "material", "friction",
             "epsilon"},
            ctx);
  const Json* v = member(body, "shape");
  if (v)
  {
    const std::string shape = stringAt(*v, ctx + ".shape");
    if (shape != "grid") failAt(ctx + ".shape", "unknown lattice shape '" +
                                                   shape + "' (expected grid)");
  }
  int idStart = nextId;
  v = member(body, "idStart");
  if (v) { idStart = integerAt(*v, ctx + ".idStart"); if (idStart < 0) failAt(ctx + ".idStart", "must be >= 0"); }

  const Json* countJson = member(body, "count");
  if (!countJson) failAt(ctx, "missing required key 'count'");
  if (!countJson->is_array() || countJson->size() != 3)
    failAt(ctx + ".count", "expected an array of 3 positive integers");
  int count[3];
  for (int d = 0; d < 3; ++d)
  {
    count[d] = integerAt((*countJson)[static_cast<std::size_t>(d)],
                         ctx + ".count[" + std::to_string(d) + "]");
    if (count[d] <= 0) failAt(ctx + ".count[" + std::to_string(d) + "]", "must be positive");
  }
  const long long total = static_cast<long long>(count[0]) * count[1] * count[2];
  if (idStart < 0 || idStart >= std::numeric_limits<int>::max())
    failAt(ctx + ".idStart", "must be a non-negative int below INT_MAX");
  if (total > 100000000LL || idStart + total >= std::numeric_limits<int>::max())
    failAt(ctx + ".count", "lattice is too large");

  std::array<iREAL, 3> origin = {{0.0, 0.0, 0.0}};
  v = member(body, "origin");
  if (v) origin = vec3At(*v, ctx + ".origin");
  const Json* spacingJson = member(body, "spacing");
  if (!spacingJson) failAt(ctx, "missing required key 'spacing'");
  const std::array<iREAL, 3> spacing = vec3At(*spacingJson, ctx + ".spacing");
  for (int d = 0; d < 3; ++d)
    if (!(spacing[d] > 0.0)) failAt(ctx + ".spacing[" + std::to_string(d) + "]", "must be positive");

  v = member(body, "radius");
  if (!v) failAt(ctx, "missing required key 'radius'");
  const iREAL radius = numberAt(*v, ctx + ".radius");
  if (!(radius > 0.0)) failAt(ctx + ".radius", "must be positive");
  iREAL jitter = 0.0;
  v = member(body, "jitter");
  if (v) { jitter = numberAt(*v, ctx + ".jitter"); if (jitter < 0.0) failAt(ctx + ".jitter", "must be >= 0"); }
  std::array<iREAL, 3> velocity = {{0.0, 0.0, 0.0}};
  v = member(body, "velocity");
  if (v) velocity = vec3At(*v, ctx + ".velocity");
  std::array<iREAL, 3> angular = {{0.0, 0.0, 0.0}};
  v = member(body, "angularVelocity");
  if (v) angular = vec3At(*v, ctx + ".angularVelocity");

  const MaterialRef mat = resolveMaterial(body, ctx, byId);
  bool friction = true;
  v = member(body, "friction");
  if (v) friction = boolAt(*v, ctx + ".friction");
  iREAL epsilon = 0.01;
  v = member(body, "epsilon");
  if (v) { epsilon = numberAt(*v, ctx + ".epsilon"); if (epsilon < 0.0) failAt(ctx + ".epsilon", "must be >= 0"); }

  const iREAL mass = mat.density * (4.0 / 3.0) * kPi * radius * radius * radius;
  if (!(mass > 0.0) || !std::isfinite(static_cast<double>(mass)))
    failAt(ctx, "lattice sphere mass must be positive and finite");
  std::uniform_real_distribution<iREAL> dist(-jitter, jitter);
  int index = 0;
  for (int ix = 0; ix < count[0]; ++ix)
    for (int iy = 0; iy < count[1]; ++iy)
      for (int iz = 0; iz < count[2]; ++iz)
      {
        std::array<iREAL, 3> centre = {{
            origin[0] + static_cast<iREAL>(ix) * spacing[0],
            origin[1] + static_cast<iREAL>(iy) * spacing[1],
            origin[2] + static_cast<iREAL>(iz) * spacing[2] }};
        if (jitter > 0.0)
        {
          centre[0] += dist(rng);
          centre[1] += dist(rng);
          centre[2] += dist(rng);
        }
        const int id = idStart + index;
        delta::world::structure::Object o(
            "sphere", radius, id, centre, mat.type, false, friction, true,
            epsilon, velocity, angular);
        o.setMass(mass);
        loaded.bodies.push_back(o);
        ++index;
      }
  if (idStart + static_cast<int>(total) > nextId)
    nextId = idStart + static_cast<int>(total);
}

void parseBodies(const Json& root, LoadedScenario& loaded,
                 const std::unordered_map<std::string, ParsedMaterial>& byId,
                 const std::string& ctx)
{
  const Json* bodies = member(root, "bodies");
  if (!bodies) return;
  if (!bodies->is_array()) failAt(ctx + ".bodies", "expected an array");
  std::mt19937 rng(static_cast<std::mt19937::result_type>(loaded.seed));
  int nextId = 0;
  for (std::size_t i = 0; i < bodies->size(); ++i)
  {
    const std::string bctx = ctx + ".bodies[" + std::to_string(i) + "]";
    const Json& body = (*bodies)[i];
    checkObject(body, bctx);
    const Json* typeJson = member(body, "type");
    if (!typeJson) failAt(bctx, "missing required key 'type' (sphere|mesh|lattice)");
    const std::string type = stringAt(*typeJson, bctx + ".type");
    if (type == "sphere") parseSphereBody(body, bctx, loaded, nextId, byId);
    else if (type == "mesh") parseMeshBody(body, bctx, loaded, nextId, byId);
    else if (type == "lattice") parseLatticeBody(body, bctx, loaded, nextId, rng, byId);
    else failAt(bctx + ".type", "unknown body type '" + type +
                                    "' (expected sphere, mesh or lattice)");
  }
}

}  // namespace

LoadedScenario loadScenarioJson(const std::string& path,
                                const ScenarioLoadOptions& options)
{
  LoadedScenario loaded;
  loaded.path = absolutePath(path);
  const std::string ctx = "scenario '" + path + "'";

  Json root;
  {
    std::ifstream in(path.c_str());
    if (!in.is_open())
      failAt(ctx, "cannot open scenario file");
    try { in >> root; }
    catch (const Json::parse_error& e)
    {
      failAt(ctx, std::string("JSON parse error: ") + e.what());
    }
  }
  checkKeys(root,
            {"version", "name", "description", "units", "ui", "domain",
             "gravity", "solver", "contact", "materials", "bodies", "output"},
            ctx);
  const Json* v = member(root, "version");
  if (!v) failAt(ctx, "missing required key 'version'");
  const int version = integerAt(*v, ctx + ".version");
  if (version != 1)
    failAt(ctx + ".version", "unsupported scenario version " +
                                 std::to_string(version) + " (expected 1)");

  v = member(root, "name");
  loaded.name = (v ? stringAt(*v, ctx + ".name") : fileStem(path));
  if (loaded.name.empty()) loaded.name = "scenario";
  v = member(root, "description");
  if (v) loaded.description = stringAt(*v, ctx + ".description");
  v = member(root, "units");
  if (v) loaded.units = stringAt(*v, ctx + ".units");

  v = member(root, "domain");
  if (v)
  {
    checkKeys(*v, {"lo", "hi"}, ctx + ".domain");
    const Json* lo = member(*v, "lo");
    const Json* hi = member(*v, "hi");
    if (lo) loaded.domainLo = vec3At(*lo, ctx + ".domain.lo");
    if (hi) loaded.domainHi = vec3At(*hi, ctx + ".domain.hi");
  }
  for (int d = 0; d < 3; ++d)
    if (!(loaded.domainHi[d] > loaded.domainLo[d]))
      failAt(ctx + ".domain", "domain must be non-empty (hi[" + std::to_string(d) +
                                  "] must be greater than lo[" + std::to_string(d) + "])");

  v = member(root, "gravity");
  if (v)
  {
    checkKeys(*v, {"enabled", "vector"}, ctx + ".gravity");
    const Json* enabled = member(*v, "enabled");
    const Json* vector = member(*v, "vector");
    if (enabled) loaded.gravityEnabled = boolAt(*enabled, ctx + ".gravity.enabled");
    else loaded.gravityEnabled = (vector != nullptr);
    if (vector) loaded.gravity = vec3At(*vector, ctx + ".gravity.vector");
  }
  else
  {
    loaded.gravityEnabled = false;
  }

  v = member(root, "solver");
  if (v)
  {
    const std::string sctx = ctx + ".solver";
    checkKeys(*v, {"backend", "mode", "collisionModel", "dtSource",
                   "dt", "steps", "seed"}, sctx);
    const Json* s = member(*v, "backend");
    if (s)
    {
      loaded.backend = stringAt(*s, sctx + ".backend");
      if (loaded.backend != "serial" && loaded.backend != "amrex" &&
          loaded.backend != "gpu")
        failAt(sctx + ".backend", "unknown backend '" + loaded.backend +
                                      "' (expected serial|amrex|gpu)");
    }
    s = member(*v, "mode");
    if (s)
    {
      loaded.mode = stringAt(*s, sctx + ".mode");
      if (loaded.mode != "nogrid" && loaded.mode != "regular" &&
          loaded.mode != "adaptive" && loaded.mode != "reluctant")
        failAt(sctx + ".mode", "unknown mode '" + loaded.mode +
                                   "' (expected nogrid|regular|adaptive|reluctant)");
    }
    s = member(*v, "collisionModel");
    if (s)
    {
      loaded.collisionModel = stringAt(*s, sctx + ".collisionModel");
      delta::core::data::Meta::CollisionModel model;
      bool deprecated = false;
      if (!parseCollisionModelName(loaded.collisionModel, model, deprecated))
        failAt(sctx + ".collisionModel", "unknown collisionModel '" +
                                             loaded.collisionModel + "'");
    }
    s = member(*v, "dtSource");
    if (s)
    {
      loaded.dtSource = stringAt(*s, sctx + ".dtSource");
      if (loaded.dtSource != "fixed" && loaded.dtSource != "grid")
        failAt(sctx + ".dtSource", "unknown dtSource '" + loaded.dtSource +
                                       "' (expected fixed or grid)");
    }
    s = member(*v, "dt");
    if (s)
    {
      loaded.dt = numberAt(*s, sctx + ".dt");
      if (!(loaded.dt > 0.0)) failAt(sctx + ".dt", "must be positive");
    }
    s = member(*v, "steps");
    if (s)
    {
      loaded.steps = integerAt(*s, sctx + ".steps");
      if (loaded.steps <= 0) failAt(sctx + ".steps", "must be positive");
    }
    s = member(*v, "seed");
    if (s)
    {
      loaded.seed = integerAt(*s, sctx + ".seed");
      if (loaded.seed < 0) failAt(sctx + ".seed", "must be >= 0");
    }
  }
  if (options.hasSeed)
  {
    if (options.seed < 0) failAt(ctx + ".seed", "must be >= 0");
    loaded.seed = options.seed;
  }

  v = member(root, "contact");
  if (v)
  {
    ContactBuilder cb;
    cb.read(*v, ctx + ".contact");
    loaded.contact = cb.params;
  }
  loaded.contact.gravity = loaded.gravityEnabled
                               ? loaded.gravity
                               : std::array<iREAL, 3>{{0.0, 0.0, 0.0}};

  std::unordered_map<std::string, ParsedMaterial> byId;
  parseMaterials(root, loaded, byId, ctx);

  v = member(root, "output");
  if (v)
  {
    const std::string octx = ctx + ".output";
    checkKeys(*v, {"dir", "saveEvery", "contactLogEvery", "summary"}, octx);
    const Json* o = member(*v, "dir");
    if (o) loaded.output.dir = stringAt(*o, octx + ".dir");
    o = member(*v, "saveEvery");
    if (o)
    {
      loaded.output.saveEvery = integerAt(*o, octx + ".saveEvery");
      if (loaded.output.saveEvery < 0) failAt(octx + ".saveEvery", "must be >= 0");
    }
    o = member(*v, "contactLogEvery");
    if (o)
    {
      loaded.output.contactLogEvery = integerAt(*o, octx + ".contactLogEvery");
      if (loaded.output.contactLogEvery < 0)
        failAt(octx + ".contactLogEvery", "must be >= 0");
    }
    o = member(*v, "summary");
    if (o) loaded.output.summary = boolAt(*o, octx + ".summary");
  }

  parseBodies(root, loaded, byId, ctx);
  if (loaded.backend == "amrex")
  {
    std::set<int> seen;
    for (std::size_t i = 0; i < loaded.bodies.size(); ++i)
    {
      const int id = loaded.bodies[i].getGlobalParticleId();
      if (!seen.insert(id).second)
        failAt(ctx + ".bodies", "duplicate global body id " + std::to_string(id) +
                                    ": AMReX backend requires unique global ids");
    }
  }
  return loaded;
}

/* -------------------------------------------------------------------------
 * Legacy .mbfcp -> version-1 JSON scenario.
 * ------------------------------------------------------------------------- */
void convertMbfcpToScenarioJson(const std::string& inputPath,
                                const std::string& outputPath)
{
  std::vector<delta::world::structure::Object> objects;
  const delta::core::io::Scenario legacy = readmbfcp(inputPath, objects, 0.002);

  auto trim = [](std::string t) {
    std::string::size_type a = 0, b = t.size();
    while (a < b && std::isspace(static_cast<unsigned char>(t[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(t[b - 1]))) --b;
    return t.substr(a, b - a);
  };
  std::string materialId = trim(legacy.bulk.label);
  if (materialId.empty()) materialId = "bulk";
  const iREAL density = legacy.bulk.density > 0.0 ? legacy.bulk.density : 20000.0;

  Json root = Json::object();
  root["version"] = 1;
  root["name"] = fileStem(inputPath);
  root["description"] = "Converted from legacy .mbfcp file";
  root["units"] = "SI";
  root["domain"] = Json::object();
  root["domain"]["lo"] = Json::array({0.0, 0.0, 0.0});
  root["domain"]["hi"] = Json::array({1.0, 1.0, 1.0});

  root["gravity"] = Json::object();
  root["gravity"]["enabled"] = (legacy.gravity[0] != 0.0 || legacy.gravity[1] != 0.0 ||
                                legacy.gravity[2] != 0.0);
  root["gravity"]["vector"] = Json::array(
      {static_cast<double>(legacy.gravity[0]), static_cast<double>(legacy.gravity[1]),
       static_cast<double>(legacy.gravity[2])});

  root["solver"] = Json::object();
  root["solver"]["backend"] = "serial";
  root["solver"]["mode"] = "nogrid";
  root["solver"]["collisionModel"] = "sphere";
  root["solver"]["dtSource"] = "fixed";
  root["solver"]["dt"] = 1.0e-5;
  root["solver"]["steps"] = 10;
  root["solver"]["seed"] = 42;

  root["contact"] = Json::object();
  root["contact"]["spring"] =
      (legacy.surface.spring > 0.0) ? static_cast<double>(legacy.surface.spring) : 2.0e5;
  root["contact"]["dashpot"] =
      (legacy.surface.dashpot >= 0.0 && legacy.surface.dashpot <= 1.0)
          ? static_cast<double>(legacy.surface.dashpot) : 0.5;
  root["contact"]["friction"] = static_cast<double>(legacy.surface.friction);
  root["contact"]["frictionLaw"] = "persistent";
  root["contact"]["staticFriction"] = static_cast<double>(legacy.surface.staticFriction);
  root["contact"]["dynamicFriction"] = static_cast<double>(legacy.surface.dynamicFriction);
  root["contact"]["restitution"] = static_cast<double>(legacy.surface.restitution);
  root["contact"]["rollingFriction"] = static_cast<double>(legacy.surface.rollingFriction);
  root["contact"]["youngModulus"] = 0.0;
  root["contact"]["characteristicSize"] = 0.0;
  root["contact"]["tangentialStiffness"] = 0.0;
  root["contact"]["stabilityFraction"] = 0.2;
  /* Legacy applyLegacyScenarioContact uses Young * smallest body diameter only
   * when no surface SPRING was given; preserve that rule on conversion. */
  if (!(legacy.surface.spring > 0.0) && legacy.bulk.young > 0.0)
  {
    iREAL characterSize = 0.0;
    for (std::size_t i = 0; i < objects.size(); ++i)
    {
      const iREAL d = objects[i].getDiameter();
      if (d > 0.0 && (characterSize <= 0.0 || d < characterSize)) {characterSize = d;}
    }
    if (characterSize > 0.0)
    {
      root["contact"]["youngModulus"] = static_cast<double>(legacy.bulk.young);
      root["contact"]["characteristicSize"] = static_cast<double>(characterSize);
    }
  }

  root["materials"] = Json::array();
  Json material = Json::object();
  material["id"] = materialId;
  material["density"] = static_cast<double>(density);
  /* Material contact fields are not wired in delta (contact parameters are
   * global under `contact`), so only id+density are emitted here. Legacy
   * young modulus maps to the global calibrated stiffness input when set. */
  root["materials"].push_back(material);

  root["bodies"] = Json::array();
  for (std::size_t i = 0; i < objects.size(); ++i)
  {
    delta::world::structure::Object& obj = objects[i];
    Json body = Json::object();
    const int id = obj.getGlobalParticleId();
    const std::array<iREAL, 3> centre = obj.getCentre();
    const std::array<iREAL, 3> velocity = obj.getLinearVelocity();
    const std::array<iREAL, 3> angular = obj.getAngularVelocity();
    if (!obj.hasMesh())
    {
      body["type"] = "sphere";
      body["id"] = id;
      body["radius"] = static_cast<double>(obj.getRad());
      body["center"] = Json::array({static_cast<double>(centre[0]),
                                    static_cast<double>(centre[1]),
                                    static_cast<double>(centre[2])});
      body["velocity"] = Json::array({static_cast<double>(velocity[0]),
                                      static_cast<double>(velocity[1]),
                                      static_cast<double>(velocity[2])});
      body["angularVelocity"] = Json::array({static_cast<double>(angular[0]),
                                             static_cast<double>(angular[1]),
                                             static_cast<double>(angular[2])});
      body["material"] = materialId;
      body["friction"] = obj.getIsFriction();
      body["epsilon"] = static_cast<double>(obj.getEpsilon());
      body["mass"] = static_cast<double>(obj.getMass());
    }
    else
    {
      delta::geometry::mesh::Mesh mesh = obj.getMesh();
      const std::vector<std::array<iREAL, 3> > vertices = mesh.getUniqueVertices();
      const std::vector<std::array<int, 3> > triangles = mesh.getTriangleFaces();
      Json vertsArray = Json::array();
      for (std::size_t k = 0; k < vertices.size(); ++k)
        vertsArray.push_back(Json::array({static_cast<double>(vertices[k][0]),
                                          static_cast<double>(vertices[k][1]),
                                          static_cast<double>(vertices[k][2])}));
      Json trisArray = Json::array();
      for (std::size_t k = 0; k < triangles.size(); ++k)
        trisArray.push_back(Json::array({triangles[k][0], triangles[k][1],
                                         triangles[k][2]}));
      body["type"] = "mesh";
      body["id"] = id;
      body["vertices"] = vertsArray;
      body["triangles"] = trisArray;
      body["scale"] = 1.0;
      body["center"] = Json::array({static_cast<double>(centre[0]),
                                    static_cast<double>(centre[1]),
                                    static_cast<double>(centre[2])});
      body["orientation"] = Json::array({1.0, 0.0, 0.0, 0.0});
      body["kinematics"] = obj.getIsObstacle() ? "static" : "free";
      body["material"] = materialId;
      body["friction"] = obj.getIsFriction();
      body["epsilon"] = static_cast<double>(obj.getEpsilon());
      if (!obj.getIsObstacle())
      {
        body["velocity"] = Json::array({static_cast<double>(velocity[0]),
                                        static_cast<double>(velocity[1]),
                                        static_cast<double>(velocity[2])});
        body["angularVelocity"] = Json::array({static_cast<double>(angular[0]),
                                               static_cast<double>(angular[1]),
                                               static_cast<double>(angular[2])});
      }
    }
    root["bodies"].push_back(body);
  }

  root["output"] = Json::object();
  root["output"]["dir"] = "";
  root["output"]["saveEvery"] = 0;
  root["output"]["contactLogEvery"] = 0;
  root["output"]["summary"] = true;

  ensureParentDirectories(outputPath);
  std::ofstream out(outputPath.c_str());
  if (!out.is_open())
    throw std::runtime_error("convert-mbfcp: cannot open output '" + outputPath + "'");
  out << root.dump(2) << "\n";
  if (!out.good())
    throw std::runtime_error("convert-mbfcp: failed writing '" + outputPath + "'");
}

std::string absolutePath(const std::string& path)
{
  if (path.empty()) return path;
  char* resolved = ::realpath(path.c_str(), nullptr);
  if (resolved != nullptr)
  {
    std::string out(resolved);
    std::free(resolved);
    return out;
  }
  if (path[0] == '/') return path;
  char cwd[4096];
  if (::getcwd(cwd, sizeof(cwd)) != nullptr)
    return std::string(cwd) + "/" + path;
  return path;
}

std::string fileStem(const std::string& path)
{
  const std::string::size_type slash = path.find_last_of('/');
  const std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
  const std::string::size_type dot = base.find_last_of('.');
  return (dot == std::string::npos || dot == 0) ? base : base.substr(0, dot);
}

std::string fileExtensionLower(const std::string& path)
{
  const std::string::size_type slash = path.find_last_of('/');
  const std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
  const std::string::size_type dot = base.find_last_of('.');
  if (dot == std::string::npos) return std::string();
  return lowerString(base.substr(dot));
}

bool parseCollisionModelName(const std::string& name,
                             delta::core::data::Meta::CollisionModel& model,
                             bool& deprecated)
{
  deprecated = false;
  if (name == "sphere") model = delta::core::data::Meta::CollisionModel::Sphere;
  else if (name == "convex") model = delta::core::data::Meta::CollisionModel::Convex;
  else if (name == "bruteforce") model = delta::core::data::Meta::CollisionModel::BruteForce;
  else if (name == "penalty") model = delta::core::data::Meta::CollisionModel::Penalty;
  else if (name == "penalty-boundary-aware" || name == "penaltyboundaryaware")
    model = delta::core::data::Meta::CollisionModel::PenaltyBoundaryAware;
  else if (name == "hybrid")
    model = delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs;
  else if (name == "hybrid2d" || name == "hybrid-2d")
    model = delta::core::data::Meta::CollisionModel::Hybrid2d;
  else if (name == "hybridbatches")
  {
    model = delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs;
    deprecated = true;
  }
  else return false;
  return true;
}

}  // namespace io
}  // namespace core
}  // namespace delta
