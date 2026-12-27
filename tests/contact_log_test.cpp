/*
 * Serial contact-log collector/writer: canonical endpoint copies, schema fields,
 * and supported:false emission for backends without contact access.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "core/io/json.hpp"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/io/contact_log.h"
#include "dim3/world/structure/Object.h"

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

int main()
{
  if (std::system("rm -rf contact_log_tmp && mkdir -p contact_log_tmp") != 0)
  {
    std::fprintf(stderr, "cannot prepare contact_log_tmp\n");
    return 1;
  }

  using delta::world::structure::Object;
  const iREAL radius = 0.05;
  const iREAL density = 20000.0;
  const iREAL mass = density * (4.0 / 3.0) * 3.14159265358979323846 *
                     radius * radius * radius;

  Object a("sphere", radius, 0, {{0.4, 0.5, 0.5}},
           delta::geometry::material::MaterialType::WOOD,
           false, true, true, 0.002, {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  a.setMass(mass);
  Object b("sphere", radius, 1, {{0.49, 0.5, 0.5}},
           delta::geometry::material::MaterialType::WOOD,
           false, true, true, 0.002, {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  b.setMass(mass);

  std::vector<Object> bodies;
  bodies.push_back(a);
  bodies.push_back(b);

  delta::contact::forces::setParams(delta::core::ContactParams());

  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = delta::core::data::Meta::CollisionModel::Sphere;
  meta.overlapPreCheck = false;
  meta.dt = 1e-5;
  meta.gravity = false;
  meta.gravityVector = {{0.0, 0.0, 0.0}};
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;

  const std::array<iREAL, 6> boundary = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
  delta::core::Engine engine(bodies, boundary, meta);
  engine.iterate();

  std::vector<delta::core::data::ParticleRecord>& records = engine.getParticleRecords();
  const std::vector<delta::core::io::ContactLogEntry> entries =
      delta::core::io::collectContacts(engine.getActiveCollisions(), records);
  CHECK(!entries.empty());

  bool saw01 = false, saw10 = false;
  for (std::size_t i = 0; i < entries.size(); ++i)
  {
    const delta::core::io::ContactLogEntry& e = entries[i];
    CHECK(e.a == 0 || e.a == 1);
    CHECK(e.b == 0 || e.b == 1);
    CHECK(e.a != e.b);
    if (e.a == 0 && e.b == 1) saw01 = true;
    if (e.a == 1 && e.b == 0) saw10 = true;
    CHECK(std::isfinite(e.position[0]) && std::isfinite(e.position[1]) &&
          std::isfinite(e.position[2]));
    CHECK(std::isfinite(e.normal[0]) && std::isfinite(e.normal[1]) &&
          std::isfinite(e.normal[2]));
    CHECK(std::isfinite(e.depth));
    CHECK(e.manifoldCount >= 1);
  }
  CHECK(saw01 != saw10);

  delta::core::io::writeContactLog("contact_log_tmp/contacts_1.json", 1,
                                   1e-5, true, entries);
  {
    std::ifstream in("contact_log_tmp/contacts_1.json");
    CHECK(in.is_open());
    nlohmann::json doc;
    in >> doc;
    CHECK(doc["step"] == 1);
    CHECK(std::fabs(doc["time"].get<double>() - 1e-5) < 1e-18);
    CHECK(doc["supported"].get<bool>() == true);
    CHECK(doc["contacts"].is_array());
    CHECK(doc["contacts"].size() == entries.size());
    const nlohmann::json& c = doc["contacts"][0];
    CHECK(c.contains("a") && c.contains("b"));
    CHECK(c["position"].is_array() && c["position"].size() == 3);
    CHECK(c["normal"].is_array() && c["normal"].size() == 3);
    CHECK(c.contains("depth"));
    CHECK(c.contains("triangleA") && c.contains("triangleB"));
    CHECK(c.contains("featureA") && c.contains("featureB"));
    CHECK(c.contains("manifoldId") && c.contains("manifoldCount"));
    CHECK(c.contains("master") && c.contains("slave"));
  }

  const std::vector<delta::core::io::ContactLogEntry> none;
  delta::core::io::writeContactLog("contact_log_tmp/contacts_0.json", 0,
                                   0.0, false, none);
  {
    std::ifstream in("contact_log_tmp/contacts_0.json");
    CHECK(in.is_open());
    nlohmann::json doc;
    in >> doc;
    CHECK(doc["step"] == 0);
    CHECK(doc["time"].get<double>() == 0.0);
    CHECK(doc["supported"].get<bool>() == false);
    CHECK(doc["contacts"].is_array() && doc["contacts"].empty());
  }

  std::printf("contact_log_test OK: %zu entries\n", entries.size());
  return 0;
}
