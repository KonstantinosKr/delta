#include "dim3/contact/contact_cache.h"
#include "dim3/contact/forces/forces.h"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace {

using delta::contact::ContactCacheKey;
using delta::contact::ContactFeatureId;
using delta::contact::contactpoint;

inline iREAL dot3(const iREAL a[3], const iREAL b[3])
{
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void normalize3(const iREAL in[3], iREAL out[3])
{
  const iREAL len2 = dot3(in, in);
  if (len2 > 1e-30)
  {
    const iREAL inv = 1.0 / std::sqrt(len2);
    out[0] = in[0] * inv;
    out[1] = in[1] * inv;
    out[2] = in[2] * inv;
  }
  else
  {
    out[0] = 0.0;
    out[1] = 0.0;
    out[2] = 1.0;
  }
}

inline void tangentBasis(const iREAL n[3], iREAL t1[3], iREAL t2[3])
{
  iREAL r[3] = {0.0, 0.0, 0.0};
  if (std::fabs(n[0]) <= 0.9) { r[0] = 1.0; r[1] = 0.0; r[2] = 0.0; }
  else { r[0] = 0.0; r[1] = 1.0; r[2] = 0.0; }
  iREAL raw1[3] = {n[1] * r[2] - n[2] * r[1],
                   n[2] * r[0] - n[0] * r[2],
                   n[0] * r[1] - n[1] * r[0]};
  normalize3(raw1, t1);
  iREAL raw2[3] = {n[1] * t1[2] - n[2] * t1[1],
                   n[2] * t1[0] - n[0] * t1[2],
                   n[0] * t1[1] - n[1] * t1[0]};
  normalize3(raw2, t2);
}

inline iREAL pointDistance(const iREAL a[3], const iREAL b[3])
{
  const iREAL dx = a[0] - b[0];
  const iREAL dy = a[1] - b[1];
  const iREAL dz = a[2] - b[2];
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void canonicalFeature(const contactpoint& cp, bool swapped, ContactFeatureId& out)
{
  const int typeA = swapped ? cp.featureTypeB : cp.featureTypeA;
  const int indexA = swapped ? cp.featureIndexB : cp.featureIndexA;
  const int triA = swapped ? cp.triangleB : cp.triangleA;
  const int typeB = swapped ? cp.featureTypeA : cp.featureTypeB;
  const int indexB = swapped ? cp.featureIndexA : cp.featureIndexB;
  const int triB = swapped ? cp.triangleA : cp.triangleB;
  /* A sphere is one point support; ignore index differences between paths. */
  out.typeA = typeA;
  out.indexA = (typeA == delta::contact::ContactFeatureSphere) ? 0 : indexA;
  out.triangleA = (typeA == delta::contact::ContactFeatureSphere) ? -1 : triA;
  out.typeB = typeB;
  out.indexB = (typeB == delta::contact::ContactFeatureSphere) ? 0 : indexB;
  out.triangleB = (typeB == delta::contact::ContactFeatureSphere) ? -1 : triB;
}

iREAL separationThreshold(delta::core::data::ParticleRecord& a,
                          delta::core::data::ParticleRecord& b,
                          iREAL dt)
{
  const iREAL scale = std::max(a.getHaloDiameter(), b.getHaloDiameter());
  iREAL base = 0.05 * scale;
  if (!(base > 1e-6)) { base = 1e-6; }
  /* Contacts move with the bodies; allow the per-step surface motion. */
  iREAL motion = 0.0;
  if (dt > 0.0)
  {
    const iREAL* va = a._linearVelocity.data();
    const iREAL* vb = b._linearVelocity.data();
    const iREAL* wa = a._angularVelocity.data();
    const iREAL* wb = b._angularVelocity.data();
    const iREAL sa = std::sqrt(dot3(va, va));
    const iREAL sb = std::sqrt(dot3(vb, vb));
    const iREAL saW = std::sqrt(dot3(wa, wa));
    const iREAL sbW = std::sqrt(dot3(wb, wb));
    const iREAL surfaceMotion = std::max(sa, sb) + 0.5 * scale * (saW + sbW);
    motion = surfaceMotion * dt;
  }
  return base + 2.0 * motion;
}

}  // namespace

bool delta::contact::ContactFeatureId::operator<(const ContactFeatureId& o) const
{
  return std::tie(typeA, indexA, triangleA, typeB, indexB, triangleB) <
         std::tie(o.typeA, o.indexA, o.triangleA, o.typeB, o.indexB, o.triangleB);
}

bool delta::contact::ContactCacheKey::operator<(const ContactCacheKey& o) const
{
  return std::tie(bodyLow, bodyHigh, localLow, localHigh, feature) <
         std::tie(o.bodyLow, o.bodyHigh, o.localLow, o.localHigh, o.feature);
}

delta::contact::ContactCache::ContactCache()
  : _nextUid(1), _particleCount(-1)
{
}

void delta::contact::ContactCache::clear()
{
  _current.clear();
  _next.clear();
  _byUid.clear();
  _particleCount = -1;
}

std::size_t delta::contact::ContactCache::size() const
{
  std::size_t total = 0;
  for (std::map<ContactCacheKey, std::vector<CachedContact> >::const_iterator it =
         _current.begin(); it != _current.end(); ++it)
    total += it->second.size();
  return total;
}

void delta::contact::ContactCache::beginStep(int particleCount)
{
  if (particleCount != _particleCount)
  {
    _current.clear();
    _byUid.clear();
    _particleCount = particleCount;
  }
  _next.clear();
  for (std::map<ContactCacheKey, std::vector<CachedContact> >::iterator it =
         _current.begin(); it != _current.end(); ++it)
    for (std::size_t i = 0; i < it->second.size(); ++i)
      it->second[i].consumed = false;
}

void delta::contact::ContactCache::preparePair(
    int localA, int localB,
    delta::core::data::ParticleRecord& particleA,
    delta::core::data::ParticleRecord& particleB,
    std::vector<contactpoint>& contacts,
    iREAL dt)
{
  if (contacts.empty()) return;

  const int gidA = particleA.getGlobalParticleID();
  const int gidB = particleB.getGlobalParticleID();
  /* Global IDs can tie (default ID 0, or convex pieces sharing one body ID);
   * break the tie on canonical local particle indices so pair identity and
   * canonical feature ordering stay deterministic. */
  const bool swapped =
      (gidA > gidB) || (gidA == gidB && localA > localB);
  const int bodyLow = std::min(gidA, gidB);
  const int bodyHigh = std::max(gidA, gidB);
  const int localLow = swapped ? localB : localA;
  const int localHigh = swapped ? localA : localB;
  const iREAL threshold = separationThreshold(particleA, particleB, dt);

  for (std::size_t k = 0; k < contacts.size(); ++k)
  {
    contactpoint& cp = contacts[k];
    ContactCacheKey key;
    key.bodyLow = bodyLow;
    key.bodyHigh = bodyHigh;
    key.localLow = localLow;
    key.localHigh = localHigh;
    canonicalFeature(cp, swapped, key.feature);

    iREAL nCanon[3];
    for (int d = 0; d < 3; ++d)
      nCanon[d] = swapped ? -cp.normal[d] : cp.normal[d];
    iREAL unitN[3];
    normalize3(nCanon, unitN);

    const iREAL localAnchorLow[3] = {
      swapped ? cp.localAnchorB[0] : cp.localAnchorA[0],
      swapped ? cp.localAnchorB[1] : cp.localAnchorA[1],
      swapped ? cp.localAnchorB[2] : cp.localAnchorA[2]};
    const iREAL localAnchorHigh[3] = {
      swapped ? cp.localAnchorA[0] : cp.localAnchorB[0],
      swapped ? cp.localAnchorA[1] : cp.localAnchorB[1],
      swapped ? cp.localAnchorA[2] : cp.localAnchorB[2]};

    CachedContact matched;
    bool found = false;
    std::map<ContactCacheKey, std::vector<CachedContact> >::iterator oldIt =
        _current.find(key);
    if (oldIt != _current.end())
    {
      iREAL best = threshold;
      std::size_t bestIdx = oldIt->second.size();
      for (std::size_t i = 0; i < oldIt->second.size(); ++i)
      {
        const CachedContact& cand = oldIt->second[i];
        if (cand.consumed) continue;
        if (cand.localLow != localLow || cand.localHigh != localHigh) continue;
        const iREAL nd = dot3(cand.normal, unitN);
        if (!(nd > 0.0)) continue;
        const iREAL dist = pointDistance(cand.point, cp.x);
        if (dist <= best)
        {
          best = dist;
          bestIdx = i;
        }
      }
      if (bestIdx < oldIt->second.size())
      {
        matched = oldIt->second[bestIdx];
        oldIt->second[bestIdx].consumed = true;
        found = true;
      }
    }

    CachedContact entry;
    if (found)
    {
      entry = matched;
      entry.consumed = false;
    }
    else
    {
      entry.uid = _nextUid++;
      entry.state.active = true;
      entry.state.xi[0] = 0.0;
      entry.state.xi[1] = 0.0;
      entry.state.normalForce = 0.0;
      entry.state.previousNormalForce = 0.0;
      tangentBasis(unitN, entry.state.t1, entry.state.t2);
    }
    entry.localLow = localLow;
    entry.localHigh = localHigh;
    for (int d = 0; d < 3; ++d)
    {
      entry.point[d] = cp.x[d];
      entry.normal[d] = unitN[d];
      entry.localAnchorLow[d] = localAnchorLow[d];
      entry.localAnchorHigh[d] = localAnchorHigh[d];
      entry.state.normal[d] = unitN[d];
    }
    entry.depth = cp.depth;
    entry.manifoldCount = cp.manifoldCount > 0 ? cp.manifoldCount : 1;
    entry.friction = cp.friction;

    cp.persistent = entry.state;
    cp.persistent.active = true;
    cp.persistent.uid = entry.uid;
    cp.persistent.canonicalSign = swapped ? -1 : 1;

    _next[key].push_back(entry);
  }
}

void delta::contact::ContactCache::finishStep()
{
  _current.swap(_next);
  _next.clear();
  _byUid.clear();
  for (std::map<ContactCacheKey, std::vector<CachedContact> >::iterator it =
         _current.begin(); it != _current.end(); ++it)
    for (std::size_t i = 0; i < it->second.size(); ++i)
      _byUid[it->second[i].uid] = &it->second[i];
}

void delta::contact::ContactCache::updateHistory(
    std::vector<delta::core::data::ParticleRecord>& particles,
    iREAL dt)
{
  for (std::map<ContactCacheKey, std::vector<CachedContact> >::iterator it =
         _current.begin(); it != _current.end(); ++it)
  {
    for (std::size_t i = 0; i < it->second.size(); ++i)
    {
      CachedContact& entry = it->second[i];
      if (entry.localLow < 0 || entry.localHigh < 0 ||
          entry.localLow >= (int)particles.size() ||
          entry.localHigh >= (int)particles.size())
        continue;
      delta::core::data::ParticleRecord& low = particles[entry.localLow];
      delta::core::data::ParticleRecord& high = particles[entry.localHigh];

      contactpoint cp;
      for (int d = 0; d < 3; ++d)
      {
        cp.x[d] = entry.point[d];
        cp.normal[d] = entry.normal[d];
      }
      cp.depth = entry.depth;
      cp.manifoldCount = entry.manifoldCount;
      cp.friction = entry.friction;
      cp.persistent = entry.state;
      cp.persistent.active = true;

      delta::contact::forces::updatePersistentContact(
          cp,
          low._centreOfMass.data(), low._angularVelocity.data(),
          low._linearVelocity.data(), low.getMass(),
          high._centreOfMass.data(), high._angularVelocity.data(),
          high._linearVelocity.data(), high.getMass(),
          dt);
      entry.state = cp.persistent;
    }
  }
}

void delta::contact::ContactCache::applyToActiveCollisions(
    std::vector<std::vector<delta::core::data::Meta::Collisions> >& active)
{
  for (std::size_t i = 0; i < active.size(); ++i)
  {
    for (std::size_t c = 0; c < active[i].size(); ++c)
    {
      std::vector<contactpoint>& pts = active[i][c]._contactPoints;
      for (std::size_t p = 0; p < pts.size(); ++p)
      {
        contactpoint& cp = pts[p];
        if (cp.persistent.uid < 0) { cp.persistent.active = false; continue; }
        std::unordered_map<long long, CachedContact*>::iterator it =
            _byUid.find(cp.persistent.uid);
        if (it == _byUid.end())
        {
          cp.persistent.active = false;
          continue;
        }
        const int sign = cp.persistent.canonicalSign;
        cp.persistent = it->second->state;
        cp.persistent.active = true;
        cp.persistent.uid = it->first;
        cp.persistent.canonicalSign = sign;
      }
    }
  }
}
