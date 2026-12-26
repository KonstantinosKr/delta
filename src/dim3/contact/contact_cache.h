/*
 * Persistent contact cache and static friction state for the serial Engine.
 *
 * Contacts are grouped by a canonical body-pair key (global ids i < j) plus a
 * feature identity on each body (type/index/triangle). A matching contact
 * within the separation threshold inherits its tangential displacement xi
 * (two components in the contact tangent frame) and normal-force history.
 * Entries that do not survive the next detection pass are dropped, so history
 * never leaks across separation, recontact or rebuilds.
 *
 * The cache is updated serially in deterministic candidate order between the
 * parallel narrow-phase and parallel force passes. The parallel force pass only
 * reads the state copied onto contact points, so there are no shared writes or
 * races under OpenMP.
 */

#ifndef DELTA_CONTACT_CACHE_H_
#define DELTA_CONTACT_CACHE_H_

#include "dim3/contact/contactpoint.h"
#include "core/data/Meta.h"
#include "core/data/ParticleRecord.h"

#include <cstddef>
#include <map>
#include <unordered_map>
#include <vector>

namespace delta {
namespace contact {

struct ContactFeatureId
{
  int typeA = 0;
  int indexA = -1;
  int triangleA = -1;
  int typeB = 0;
  int indexB = -1;
  int triangleB = -1;

  bool operator==(const ContactFeatureId& other) const
  {
    return typeA == other.typeA && indexA == other.indexA &&
           triangleA == other.triangleA && typeB == other.typeB &&
           indexB == other.indexB && triangleB == other.triangleB;
  }
  bool operator<(const ContactFeatureId& other) const;
};

struct ContactCacheKey
{
  int bodyLow = -1;
  int bodyHigh = -1;
  /* Local particle indices disambiguate pairs sharing global IDs (all
   * default-ID bodies use 0; convex pieces share their body ID). */
  int localLow = -1;
  int localHigh = -1;
  ContactFeatureId feature;

  bool operator<(const ContactCacheKey& other) const;
};

struct CachedContact
{
  long long uid = -1;
  int localLow = -1;
  int localHigh = -1;
  iREAL point[3] = {0.0, 0.0, 0.0};
  iREAL localAnchorLow[3] = {0.0, 0.0, 0.0};
  iREAL localAnchorHigh[3] = {0.0, 0.0, 0.0};
  iREAL normal[3] = {0.0, 0.0, 1.0};
  iREAL depth = 0.0;
  int manifoldCount = 1;
  bool friction = true;
  delta::contact::PersistentContactState state;
  bool consumed = false;
};

class ContactCache
{
 public:
  ContactCache();

  /* Remove all history (e.g. after a rebuild or geometry replacement). */
  void clear();
  std::size_t size() const;

  /* Start a new detection pass. If particleCount differs from the count this
   * cache was built for, old entries are discarded. */
  void beginStep(int particleCount);

  /* Match the freshly detected contacts of one candidate pair against the
   * current cache generation, attach persistent state to each contact point
   * and stage this step's entries for the next generation. Must be called
   * serially in deterministic candidate order. */
  void preparePair(int localA, int localB,
                   delta::core::data::ParticleRecord& particleA,
                   delta::core::data::ParticleRecord& particleB,
                   std::vector<contactpoint>& contacts,
                   iREAL dt);

  /* Promote the staged generation and drop entries that did not survive. */
  void finishStep();

  /* Update every cached contact's xi/normal-force history once using current
   * particle states. Serially called before the parallel force pass. */
  void updateHistory(std::vector<delta::core::data::ParticleRecord>& particles,
                     iREAL dt);

  /* Copy the updated history onto both endpoints' contact-point copies. */
  void applyToActiveCollisions(
      std::vector<std::vector<delta::core::data::Meta::Collisions> >& active);

  const std::map<ContactCacheKey, std::vector<CachedContact> >& entries() const
  {
    return _current;
  }

 private:
  std::map<ContactCacheKey, std::vector<CachedContact> > _current;
  std::map<ContactCacheKey, std::vector<CachedContact> > _next;
  std::unordered_map<long long, CachedContact*> _byUid;
  long long _nextUid;
  int _particleCount;
};

}  // namespace contact
}  // namespace delta

#endif  // DELTA_CONTACT_CACHE_H_
