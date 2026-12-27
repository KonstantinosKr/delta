/*
 * contact_log.h
 *
 * JSON contact snapshot writer for `--contact-log-every`. The serial Engine is
 * the only backend that exposes its active collision list, so AMReX/GPU emit
 * the same schema with supported:false and no contacts.
 */

#ifndef DELTA_DIM3_IO_CONTACT_LOG_H_
#define DELTA_DIM3_IO_CONTACT_LOG_H_

#include <string>
#include <vector>

#include "core/data/Meta.h"
#include "core/data/ParticleRecord.h"

namespace delta {
namespace core {
namespace io {

struct ContactLogEntry
{
  int    a = 0;
  int    b = 0;
  double position[3] = {0.0, 0.0, 0.0};
  double normal[3] = {0.0, 0.0, 0.0};
  double depth = 0.0;
  int    triangleA = -1;
  int    triangleB = -1;
  int    featureA = -1;
  int    featureB = -1;
  int    manifoldId = 0;
  int    manifoldCount = 1;
  int    master = 0;
  int    slave = 0;
};

/* One canonical endpoint copy per pair (local index i < partner local index),
 * keeping every contact/manifold point on that pair. */
std::vector<ContactLogEntry> collectContacts(
    const std::vector<std::vector<delta::core::data::Meta::Collisions> >& active,
    std::vector<delta::core::data::ParticleRecord>& records);

void writeContactLog(const std::string& path,
                     int step,
                     double time,
                     bool supported,
                     const std::vector<ContactLogEntry>& contacts);

}  // namespace io
}  // namespace core
}  // namespace delta

#endif /* DELTA_DIM3_IO_CONTACT_LOG_H_ */
