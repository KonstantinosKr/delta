/*
 * contact_log.cpp
 */

#include "contact_log.h"

#include "core/io/json.hpp"

#include <fstream>
#include <stdexcept>

namespace delta {
namespace core {
namespace io {

std::vector<ContactLogEntry> collectContacts(
    const std::vector<std::vector<delta::core::data::Meta::Collisions> >& active,
    std::vector<delta::core::data::ParticleRecord>& records)
{
  std::vector<ContactLogEntry> entries;
  for (std::size_t i = 0; i < records.size(); ++i)
  {
    if (i >= active.size() || active[i].empty()) continue;
    const int a = records[i].getGlobalParticleID();
    for (std::size_t c = 0; c < active[i].size(); ++c)
    {
      const delta::core::data::Meta::Collisions& collision = active[i][c];
      const delta::core::data::Meta::CollisionPartner& partner = collision._partner;
      const int localB = partner.localParticleIndex;
      /* Never log both endpoint copies: keep the lower local index side. */
      if (localB >= 0 && static_cast<int>(i) > localB) continue;
      const int b = partner.globalParticleID;
      for (std::size_t k = 0; k < collision._contactPoints.size(); ++k)
      {
        const delta::contact::contactpoint& cp = collision._contactPoints[k];
        ContactLogEntry e;
        e.a = a;
        e.b = b;
        for (int d = 0; d < 3; ++d)
        {
          e.position[d] = static_cast<double>(cp.x[d]);
          e.normal[d] = static_cast<double>(cp.normal[d]);
        }
        e.depth = static_cast<double>(cp.depth);
        e.triangleA = cp.triangleA;
        e.triangleB = cp.triangleB;
        e.featureA = cp.featureIndexA;
        e.featureB = cp.featureIndexB;
        e.manifoldId = cp.manifoldId;
        e.manifoldCount = cp.manifoldCount;
        e.master = cp.master;
        e.slave = cp.slave;
        entries.push_back(e);
      }
    }
  }
  return entries;
}

void writeContactLog(const std::string& path,
                     int step,
                     double time,
                     bool supported,
                     const std::vector<ContactLogEntry>& contacts)
{
  nlohmann::ordered_json root;
  root["step"] = step;
  root["time"] = time;
  root["supported"] = supported;
  root["contacts"] = nlohmann::ordered_json::array();
  if (supported)
  {
    for (std::size_t i = 0; i < contacts.size(); ++i)
    {
      const ContactLogEntry& c = contacts[i];
      nlohmann::ordered_json item;
      item["a"] = c.a;
      item["b"] = c.b;
      item["position"] = nlohmann::ordered_json::array(
          {c.position[0], c.position[1], c.position[2]});
      item["normal"] = nlohmann::ordered_json::array(
          {c.normal[0], c.normal[1], c.normal[2]});
      item["depth"] = c.depth;
      item["triangleA"] = c.triangleA;
      item["triangleB"] = c.triangleB;
      item["featureA"] = c.featureA;
      item["featureB"] = c.featureB;
      item["manifoldId"] = c.manifoldId;
      item["manifoldCount"] = c.manifoldCount;
      item["master"] = c.master;
      item["slave"] = c.slave;
      root["contacts"].push_back(item);
    }
  }

  std::ofstream out(path.c_str());
  if (!out.is_open())
    throw std::runtime_error("writeContactLog: cannot open '" + path + "'");
  out << root.dump(2) << "\n";
  if (!out.good())
    throw std::runtime_error("writeContactLog: failed writing '" + path + "'");
}

}  // namespace io
}  // namespace core
}  // namespace delta
