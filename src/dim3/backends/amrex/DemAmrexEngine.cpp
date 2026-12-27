/*
 The MIT License (MIT)

 Copyright (c) 2022 Konstantinos Krestenitis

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

#include "DemAmrexEngine.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>

#include <AMReX.H>
#include <AMReX_MFIter.H>
#include <AMReX_ParallelDescriptor.H>
#ifdef AMREX_USE_MPI
#include <mpi.h>
#endif

#include "dim3/io/write.h"
#include "dim3/contact/detection/sphere.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/dynamics/dynamics.h"

namespace {

/*
 * ParticleRecord's accessors are not const-qualified even though none of them
 * mutate, and ParticleRecord.h is read-only for this change, so a const_cast is
 * used to read them from the const input vector. Safe: only getters are called.
 */
inline delta::core::data::ParticleRecord& readable(const delta::core::data::ParticleRecord& r)
{
  return const_cast<delta::core::data::ParticleRecord&>(r);
}

using delta::core::parallel::DemIntComp;
using delta::core::parallel::DemParticleContainer;
using delta::core::parallel::DemRealComp;

/*
 * AMReX CheckPair functor. AMReX calls it as check_pair(src[i], dst[j]) where
 * ParticleTileData::operator[] yields the AoS particle; for Particle<0,0> that
 * carries position and id/cpu only, which is all this reach test needs.
 *
 * The test is a superset of the exact kernel condition
 * |d - (rA+rB)| <= epsA+epsB (it uses the (diameter+2*eps)*1.1 halo reach), so
 * the kernel still decides whether a candidate really contacts. That is what
 * makes the pair set independent of the broad phase.
 */
struct DemCheckPair
{
  amrex::Real reach2;

  template <class P1, class P2>
  AMREX_GPU_HOST_DEVICE bool operator()(const P1& p1, const P2& p2) const noexcept
  {
    const amrex::ParticleReal dx = p1.pos(0) - p2.pos(0);
#if AMREX_SPACEDIM > 1
    const amrex::ParticleReal dy = p1.pos(1) - p2.pos(1);
#endif
#if AMREX_SPACEDIM > 2
    const amrex::ParticleReal dz = p1.pos(2) - p2.pos(2);
#endif
    const amrex::ParticleReal d2 = AMREX_D_TERM(dx*dx, + dy*dy, + dz*dz);
    return d2 <= reach2;
  }
};

/*
 * Everything the delta kernels need per particle. The SoA components are
 * separate single-component arrays, so the 3- and 9-vectors the kernels take as
 * pointers have to be gathered per particle.
 */
struct ParticleView
{
  iREAL pos[3];
  iREAL linVel[3];
  iREAL angVel[3];
  iREAL refAngVel[3];
  iREAL orient[9];
  iREAL inverse[9];
  iREAL inertia[9];
  iREAL mass;
  iREAL epsilon;
  iREAL diameter;
  int   material;
  bool  friction;
  long long gid;

  ParticleView() : mass(0.0), epsilon(0.0), diameter(0.0), material(0), friction(false), gid(0) {}
};

/* Object/Object.cpp inlines the halo diameter as (_diameter+epsilon*2)*1.1. */
inline iREAL haloDiameter(iREAL diameter, iREAL epsilon)
{
  return (diameter + epsilon*2) * 1.1;
}

template <class PTD>
void loadView(const PTD& ptd, int i, ParticleView& v)
{
  for (int d = 0; d < 3; ++d) {
    v.pos[d]       = ptd.pos(d, i);
    v.linVel[d]    = ptd.rdata(DemRealComp::linVel + d)[i];
    v.angVel[d]    = ptd.rdata(DemRealComp::angVel + d)[i];
    v.refAngVel[d] = ptd.rdata(DemRealComp::refAngVel + d)[i];
  }
  for (int d = 0; d < 9; ++d) {
    v.orient[d]  = ptd.rdata(DemRealComp::orientation + d)[i];
    v.inverse[d] = ptd.rdata(DemRealComp::inverse + d)[i];
    v.inertia[d] = ptd.rdata(DemRealComp::inertia + d)[i];
  }
  v.mass     = ptd.rdata(DemRealComp::mass)[i];
  v.epsilon  = ptd.rdata(DemRealComp::epsilon)[i];
  v.diameter = ptd.rdata(DemRealComp::diameter)[i];
  v.material = ptd.idata(DemIntComp::material)[i];
  v.friction = ptd.idata(DemIntComp::friction)[i] != 0;
  v.gid      = ptd.idata(DemIntComp::globalId)[i];
}

/*
 * B side of a pair is an obstacle: it lives in the replicated ParticleRecord
 * rather than in the container, so it needs its own loader. Uses the stored
 * _xCoordinates as the mesh and _centreOfMass as the contact reference, exactly
 * like Engine::evaluateCandidates does for the sphereWithBarrierAB branch.
 */
void loadObstacleView(const delta::core::data::ParticleRecord& o, ParticleView& v)
{
  delta::core::data::ParticleRecord& rr = readable(o);

  for (int d = 0; d < 3; ++d) {
    v.pos[d]       = o._centreOfMass[d];
    v.linVel[d]    = o._linearVelocity[d];
    v.angVel[d]    = o._angularVelocity[d];
    v.refAngVel[d] = o._refAngularVelocity[d];
  }
  for (int d = 0; d < 9; ++d) {
    v.orient[d]  = o._orientation[d];
  }
  const std::array<iREAL, 9> inv = rr.getInverse();
  const std::array<iREAL, 9> inr = rr.getInertia();
  for (int d = 0; d < 9; ++d) {
    v.inverse[d] = inv[d];
    v.inertia[d] = inr[d];
  }
  v.mass     = rr.getMass();
  v.epsilon  = rr.getEpsilon();
  v.diameter = rr.getDiameter();
  v.material = static_cast<int>(rr.getMaterial());
  v.friction = rr.getIsFriction();
  v.gid      = rr.getGlobalParticleID();
}

/*
 * Serial Engine::deriveForces body for one (local particle A, partner B) pair.
 * A is always the local real particle and the normals are used as the detection
 * produced them: serial stores every contact twice with the B copy's normal
 * negated, and sphere(A,B) is the bit-exact mirror of sphere(B,A), so this
 * reproduces serial's per-endpoint force without exchanging ghost forces.
 *
 * Phase 2 gap: this backend has no persistent per-pair contact cache/static
 * friction state (pairs span tiles/ranks and redistribute every step), so the
 * contact points carry no persistent history and getContactsForces() falls back
 * to the legacy instantaneous Coulomb damping law. Only the serial Engine
 * implements Phase 2 stick/slip; see docs/ARCHITECTURE.md. */
void accumulateContacts(ParticleView& a, ParticleView& b,
                        std::vector<delta::contact::contactpoint>& pts,
                        iREAL* force, iREAL* torque)
{
  iREAL rforce[3]  = {0.0, 0.0, 0.0};
  iREAL rtorque[3] = {0.0, 0.0, 0.0};

  delta::contact::forces::getContactsForces(
      pts,
      a.pos, a.pos, a.angVel, a.refAngVel, a.linVel, a.mass, a.inverse, a.orient, a.material,
      b.pos, b.pos, b.angVel, b.refAngVel, b.linVel, b.mass, b.inverse, b.orient, b.material,
      rforce, rtorque, true);

  for (int d = 0; d < 3; ++d) {
    force[d]  += rforce[d];
    torque[d] += rtorque[d];
  }
}

void abortHere(const std::string& what)
{
  std::fprintf(stderr, "delta DemAmrexEngine: %s\n", what.c_str());
  amrex::Abort(what.c_str());
}

}  // namespace

delta::core::parallel::DemAmrexEngine::DemAmrexEngine(
    const std::vector<Record>& records, const DemParallelConfig& config)
{
  initFrom(records, config);
}

delta::core::parallel::DemAmrexEngine::~DemAmrexEngine() = default;

void delta::core::parallel::DemAmrexEngine::initFrom(
    const std::vector<Record>& records, const DemParallelConfig& config)
{
  static_assert(sizeof(iREAL) == sizeof(amrex::Real),
                "delta iREAL and amrex::Real must agree in precision; the particles store iREAL");

  _config = config;
  /* The AMReX backend has no persistent per-pair contact cache, so it always
   * runs the legacy instantaneous friction law. Warn once instead of silently
   * diverging from the serial/GPU default. */
  if (delta::contact::forces::params().frictionLaw !=
          delta::core::ContactLaw::LegacyVelocityDamping &&
      amrex::ParallelDescriptor::IOProcessor())
  {
    static bool warned = false;
    if (!warned)
    {
      warned = true;
      std::fprintf(stderr,
          "delta DemAmrexEngine: warning: frictionLaw=PersistentTangentialSpring "
          "is not implemented on the AMReX backend; contacts use "
          "LegacyVelocityDamping instead (serial/GPU friction differs).\n");
    }
  }
  _obstacles.clear();
  _indexOfGlobalId.clear();
  _freeRecord.clear();
  _recordToFree.clear();
  _gidOfFree.clear();
  _pairList.clear();
  _maxForce = 0.0;
  _maxTorque = 0.0;
  _reach = 0.0;
  _currentDt = 0.0;
  _hMin = 0.0;
  _bodies.clear();
  _hierarchyPairs.clear();
  _dtControllerSeeded = false;
  _dtController = DtController(_config.dtState);
  /* Build the hierarchy once with mode-mapped params so repeated force passes
   * rebuild on the retained member and countRefinementDeltas sees build-to-build
   * level moves instead of always taking the first-build branch. */
  GridParams hierarchyParams = _config.grid;
  hierarchyParams.mode = (_config.mode == GridMode::Reluctant) ? HierarchyMode::Reluctant
                                                              : HierarchyMode::Adaptive;
  _hierarchy = GridHierarchy(hierarchyParams);
  _minReach = std::numeric_limits<iREAL>::max();
  _minFreeMass = std::numeric_limits<iREAL>::max();
  _maxHalo = 0.0;

  std::vector<const Record*> freeParticles;
  freeParticles.reserve(records.size());
  for (std::size_t k = 0; k < records.size(); ++k) {
    const Record& r = records[k];
    Record& rr = readable(r);
    _indexOfGlobalId[rr.getGlobalParticleID()] = static_cast<int>(k);
    if (rr.getIsObstacle()) {
      /* Obstacles stay out of the container in phase 1: AMReX's cross-container
       * pair path requires compatible iterators, and the serial obstacle scan is
       * a local sphere x mesh loop. They are replicated read-only instead. */
      _obstacles.push_back(r);
      continue;
    }
    _freeRecord.push_back(static_cast<int>(k));
    freeParticles.push_back(&r);
    const iREAL bodyMass = rr.getMass();
    if (std::isfinite(bodyMass) && bodyMass > 0.0) {
      _minFreeMass = std::min(_minFreeMass, bodyMass);
    }
    const iREAL bodyReach = 0.5 * rr.getDiameter() + rr.getEpsilon();
    _reach = std::max(_reach, bodyReach);
    _minReach = std::min(_minReach, bodyReach);
    _maxHalo = std::max(_maxHalo, rr.getHaloDiameter());
  }
  if (freeParticles.empty()) {_minReach = 0.0;}
  if (_minFreeMass == std::numeric_limits<iREAL>::max()) {_minFreeMass = 0.0;}
  _reach *= 2.0;
  _minReach *= 2.0;

  /* Fail fast on duplicate global ids: _indexOfGlobalId, freeOrdinalOf and the
   * global body snapshot all key by gid, so two free particles (or a free
   * particle and an obstacle) sharing an id would silently collapse onto one
   * slot - forces applied to the wrong body, a phantom averaged body in the
   * hierarchy, and undercounted contact pairs - with rank-consistent
   * diagnostics that no parity test can catch. Shared-ID seam pieces remain a
   * serial-Engine/GPU feature; the AMReX backend requires unique ids. */
  {
    std::map<int, std::string> seen;
    for (std::size_t k = 0; k < records.size(); ++k) {
      const Record& r = records[k];
      const int gid = readable(r).getGlobalParticleID();
      const std::string kind = readable(r).getIsObstacle() ? "obstacle" : "particle";
      std::map<int, std::string>::const_iterator dup = seen.find(gid);
      if (dup != seen.end()) {
        char msg[256];
        std::snprintf(msg, sizeof(msg),
                      "duplicate global id %d (input index %zu, %s) collides with "
                      "input index %s: the AMReX backend keys every lookup by "
                      "global id and requires unique ids; use the serial or GPU "
                      "backend for shared-ID body pieces",
                      gid, k, kind.c_str(), dup->second.c_str());
        abortHere(msg);
      }
      char kindBuf[16];
      std::snprintf(kindBuf, sizeof(kindBuf), "%zu:%s", k, kind.c_str());
      seen[gid] = kindBuf;
    }
  }

  _recordToFree.assign(records.size(), -1);
  _gidOfFree.reserve(_freeRecord.size());
  for (std::size_t f = 0; f < _freeRecord.size(); ++f) {
    _recordToFree[static_cast<std::size_t>(_freeRecord[f])] = static_cast<int>(f);
    _gidOfFree.push_back(readable(records[static_cast<std::size_t>(_freeRecord[f])])
                             .getGlobalParticleID());
  }
  _expectedParticles = static_cast<long long>(freeParticles.size());

  buildGrid(freeParticles);
  seedParticles(freeParticles);
}

void delta::core::parallel::DemAmrexEngine::buildGrid(
    const std::vector<const Record*>& freeParticles)
{
  iREAL lo[3] = {std::numeric_limits<iREAL>::max(), std::numeric_limits<iREAL>::max(),
                 std::numeric_limits<iREAL>::max()};
  iREAL hi[3] = {std::numeric_limits<iREAL>::lowest(), std::numeric_limits<iREAL>::lowest(),
                 std::numeric_limits<iREAL>::lowest()};
  for (std::size_t k = 0; k < freeParticles.size(); ++k) {
    const Record& r = *freeParticles[k];
    for (int d = 0; d < 3; ++d) {
      lo[d] = std::min(lo[d], r._centre[d]);
      hi[d] = std::max(hi[d], r._centre[d]);
    }
  }

  const iREAL margin = (_config.margin >= 0.0) ? static_cast<iREAL>(_config.margin)
                                               : 2.0 * _maxHalo;
  for (int d = 0; d < 3; ++d) {
    lo[d] -= margin;
    hi[d] += margin;
  }

  /* dx aims at (mode reach)/cellsPerReach and floor() keeps it >= that reach
   * for cellsPerReach = 1. nx >= 1 always, so a box smaller than the reach
   * yields dx < reach and the sizing diagnostic below catches it.
   *
   * NoGrid resolves to the largest body, which is the original behaviour.
   * Regular resolves to the smallest one (thesis 6.3), so a single large body
   * cannot coarsen the grid for everybody; the halo is then widened to cover
   * the largest reach, since dx < reach. NoGrid keeps the configured
   * nneighbor on purpose: the sizing test needs to build an unsound grid. */
  iREAL gridReach = _reach;
  if (_config.mode == GridMode::Regular && _minReach > 0.0) {gridReach = _minReach;}
  const iREAL target = gridReach / std::max(_config.cellsPerReach, 1.0e-12);
  int nx[3] = {1, 1, 1};
  iREAL dx[3] = {1.0, 1.0, 1.0};

  for (int d = 0; d < 3; ++d) {
    iREAL length = hi[d] - lo[d];
    if (!(length > 0.0)) {
      lo[d] -= _reach;
      hi[d] += _reach;
      length = hi[d] - lo[d];
    }
    if (!(length > 0.0)) {
      abortHere("degenerate particle bounding box: the domain would have zero extent");
    }
    nx[d] = std::max(1, static_cast<int>(std::floor(length / target)));
    dx[d] = length / static_cast<iREAL>(nx[d]);
  }
  _dxMin = std::min(dx[0], std::min(dx[1], dx[2]));

  const amrex::IntVect domLo(0, 0, 0);
  const amrex::IntVect domHi(nx[0] - 1, nx[1] - 1, nx[2] - 1);
  const amrex::Box domain(domLo, domHi);
  const amrex::RealBox realBox({lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]});
  const int periodic[3] = {0, 0, 0};

  _geom = amrex::Geometry(domain, &realBox, 0, periodic);
  _ba = amrex::BoxArray(domain);
  if (_config.maxGridSize > 0) {
    _ba.maxSize(_config.maxGridSize);
  }
  _dmap = amrex::DistributionMapping(_ba);

  if (_config.mode == GridMode::Regular)
  {
    /* nneighbor*dx >= reach is the soundness condition; with dx below the
     * largest reach one ghost cell is not enough, so widen the halo instead of
     * aborting in the diagnostic below. */
    const int required = static_cast<int>(std::ceil(_reach / std::max(_dxMin, 1.0e-30)));
    if (required > _config.nneighbor) {_config.nneighbor = required;}
  }

  _pc.reset(new DemParticleContainer(_geom, _dmap, _ba, _config.nneighbor));

  /* buildNeighborList(CheckPair, bin_size) is called with bin_size = 2*reach
   * (see forcePass); both conditions are still verified because AMReX's own
   * guard is an AMREX_ASSERT and this AMReX is built with assertions off. */
  const char* why = DemParticleContainer::sizingDiagnostic(
      _reach, _dxMin, _config.nneighbor, 2.0 * _reach);
  _sizingDiagnostic = (why != nullptr) ? std::string(why) : std::string();
  if (why != nullptr && _config.enforceSizing) {
    abortHere(std::string("unsound neighbour sizing: ") + why +
              "; increase cellsPerReach/nneighbor or disable enforceSizing");
  }
}

void delta::core::parallel::DemAmrexEngine::seedParticles(
    const std::vector<const Record*>& freeParticles)
{
  /* Seeded on one rank only, then Redistribute() spreads them. The seeding rank
   * is the owner of grid 0, which is rank 0 for the default mapping. */
  const int seedRank = _dmap[0];
  if (amrex::ParallelDescriptor::MyProc() == seedRank) {
    auto& ptile = _pc->DefineAndReturnParticleTile(0, 0, 0);
    ptile.resize(freeParticles.size());
    auto ptd = ptile.getParticleTileData();

    for (std::size_t k = 0; k < freeParticles.size(); ++k) {
      const Record& r = *freeParticles[k];
      Record& rr = readable(r);
      const int i = static_cast<int>(k);
      /* AMReX identifies a particle by its (id, cpu) pair when it builds the
       * Redistribute plan, so resize()'d particles must get unique ids before
       * they are moved. Delta's own identity is the globalId component. */
      ptd.id(i) = DemParticleContainer::ParticleType::NextID();
      ptd.cpu(i) = amrex::ParallelDescriptor::MyProc();
      /* Positions come from _centre, which is what the serial detection uses and
       * is bit-identical to _centreOfMass (both get the same increments). */
      ptd.pos(0, i) = r._centre[0];
      ptd.pos(1, i) = r._centre[1];
      ptd.pos(2, i) = r._centre[2];
      for (int d = 0; d < 3; ++d) {
        ptd.rdata(DemRealComp::linVel + d)[i]    = r._linearVelocity[d];
        ptd.rdata(DemRealComp::angVel + d)[i]    = r._angularVelocity[d];
        ptd.rdata(DemRealComp::refAngVel + d)[i] = r._refAngularVelocity[d];
        ptd.rdata(DemRealComp::force + d)[i]     = 0.0;
        ptd.rdata(DemRealComp::torque + d)[i]    = 0.0;
      }
      for (int d = 0; d < 9; ++d) {
        ptd.rdata(DemRealComp::orientation + d)[i] = r._orientation[d];
        ptd.rdata(DemRealComp::inverse + d)[i]     = rr.getInverse()[d];
        ptd.rdata(DemRealComp::inertia + d)[i]     = rr.getInertia()[d];
      }
      ptd.rdata(DemRealComp::mass)[i]     = rr.getMass();
      ptd.rdata(DemRealComp::epsilon)[i]  = rr.getEpsilon();
      ptd.rdata(DemRealComp::diameter)[i] = rr.getDiameter();
      ptd.idata(DemIntComp::material)[i]  = static_cast<int>(rr.getMaterial());
      ptd.idata(DemIntComp::friction)[i]  = rr.getIsFriction() ? 1 : 0;
      ptd.idata(DemIntComp::globalId)[i]  = rr.getGlobalParticleID();
    }
  }

  _pc->Redistribute();
  checkParticleCount("initFrom");
}

void delta::core::parallel::DemAmrexEngine::checkParticleCount(const char* where) const
{
  const long long n = particleCount();
  if (n != _expectedParticles) {
    char msg[512];
    std::snprintf(msg, sizeof(msg),
                  "particle count %lld != expected %lld after %s "
                  "(a particle left the domain or was lost in the neighbour exchange)",
                  n, _expectedParticles, where);
    abortHere(msg);
  }
}

long long delta::core::parallel::DemAmrexEngine::particleCount() const
{
  return static_cast<long long>(_pc->TotalNumberOfParticles(true, false));
}

void delta::core::parallel::DemAmrexEngine::seedDtController()
{
  if (!_config.dynamicDt || _dtControllerSeeded) {return;}
  DtState state = _config.dtState;
  /* Align the controller with the actual current step; the caller may pass a
   * dt different from the config default on its first step. */
  if (_currentDt > 0.0) {state.dt = _currentDt;}
  /* Populate the optional contact-stability cap from the shared calibrated
   * ContactParams and the smallest free mass. Half the minimum mass is a lower
   * bound on any pair reduced mass (min mA*mB/(mA+mB) = minMass/2 for two
   * equal minimum-mass bodies), so the cap is never looser than a per-pair
   * reduced-mass cap. */
  const delta::core::ContactParams& cp = delta::contact::forces::params();
  state.contactStiffness = cp.resolvedNormalStiffness();
  state.minEffectiveMass = 0.5 * _minFreeMass;
  state.stabilityFraction = cp.stabilityFraction;
  _dtController.setState(state);
  _dtControllerSeeded = true;
}

void delta::core::parallel::DemAmrexEngine::step(iREAL dt, const std::array<iREAL, 3>& gravity)
{
  /* With the chapter-7 controller the engine owns the step: the first call seeds
   * it with the caller's dt, later calls use the decision of the last pass. */
  if (_config.dynamicDt && _currentDt <= 0.0) {_currentDt = dt;}
  if (_config.dynamicDt) {seedDtController();}
  const iREAL useDt = (_config.dynamicDt && _currentDt > 0.0) ? _currentDt : dt;
  _lastDt = useDt;

  detectAndDeriveForces(useDt);
  integrate(useDt, gravity);
}

void delta::core::parallel::DemAmrexEngine::detectAndDeriveForces(iREAL dt)
{
  if (_config.dynamicDt) {
    if (_currentDt <= 0.0) {_currentDt = dt;}
    seedDtController();
  }
  _pc->clearNeighbors();
  /* Redistribute() also rebuilds the neighbour machinery, so it has to happen
   * before the halo exchange: a particle that moved to another box would
   * otherwise be matched against the wrong tiles. */
  _pc->Redistribute();
  checkParticleCount("step");

  _pc->fillNeighbors();
  _pc->updateNeighbors();
  /* 2 * reach, not reach: see DemParticleContainer::sizingDiagnostic. AMReX
   * computes the bin width as extent/ceil(extent/bin_size), which can be half of
   * what is requested, and the +/-1 bin scan only covers every partner of
   * distance <= reach if the *actual* width is >= reach. */
  _pc->buildNeighborList(DemCheckPair{_reach * _reach}, 2.0 * _reach);

  forcePass(dt);
}

void delta::core::parallel::DemAmrexEngine::forcePass(iREAL dt)
{
  if (_config.mode == GridMode::Adaptive || _config.mode == GridMode::Reluctant) {
    forcePassByPairs(dt);
    return;
  }
  forcePassNeighborList(dt);
}

void delta::core::parallel::DemAmrexEngine::forcePassNeighborList(iREAL dt)
{
  _maxForce = 0.0;
  _maxTorque = 0.0;
  _pairList.clear();

  /* Two loops on purpose. Serial deriveForces computes every particle's force
   * from a partner state frozen at detection time and only then moves on to the
   * next particle; applying the contact impulse inside the accumulation loop
   * would feed already-updated velocities into later pairs. The first loop
   * resolves contacts off the pre-step state into _forceCache, the second
   * applies them in serial deriveForces order. */
  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    const int grid = mfi.index();
    const int tile = mfi.LocalTileIndex();
    const DemParticleContainer::PairIndex key(grid, tile);
    /* Empty boxes have no particle tile and no neighbour list; skip them before
     * ParticlesAt() would materialise an empty tile. */
    if (!_pc->hasNeighborList(0, key)) {continue;}

    auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getParticleTileData();
    const int npReal = static_cast<int>(ptile.numRealParticles());
    const int npTotal = static_cast<int>(ptile.numTotalParticles());

    const auto& nlist = _pc->neighborList(0, key);
    const auto& counts = nlist.GetCounts();   /* one per real particle */
    const auto& list = nlist.GetList();       /* 0-based tile indices */

    std::vector<iREAL> frc(3 * static_cast<std::size_t>(npReal), 0.0);
    std::vector<iREAL> trq(3 * static_cast<std::size_t>(npReal), 0.0);

    unsigned int offset = 0;
    for (int i = 0; i < npReal; ++i)
    {
      ParticleView a;
      loadView(ptd, i, a);
      iREAL force[3]  = {0.0, 0.0, 0.0};
      iREAL torque[3] = {0.0, 0.0, 0.0};

      const unsigned int count = counts[i];
      for (unsigned int q = offset; q < offset + count; ++q)
      {
        const int j = static_cast<int>(list[q]);
        if (j < 0 || j >= npTotal || j == i) {continue;}

        ParticleView b;
        loadView(ptd, j, b);

        std::vector<delta::contact::contactpoint> pts = delta::contact::detection::sphere(
            a.pos[0], a.pos[1], a.pos[2], a.diameter, a.epsilon, a.friction,
            static_cast<int>(a.gid),
            b.pos[0], b.pos[1], b.pos[2], b.diameter, b.epsilon, b.friction,
            static_cast<int>(b.gid));
        if (pts.empty()) {continue;}

        accumulateContacts(a, b, pts, force, torque);

        /* Unique global pair key: only the endpoint with the smaller global id
         * reports it. Every particle is real on exactly one rank and the halo
         * exchange is symmetric, so each pair is reported exactly once. */
        if (a.gid < b.gid) {
          _pairList.push_back(std::make_pair(a.gid, b.gid));
        }
      }
      offset += count;

      /* Static obstacles: replicated read-only records, sphere x mesh scan. */
      for (std::size_t o = 0; o < _obstacles.size(); ++o)
      {
        const Record& obstacle = _obstacles[o];
        Record& obs = readable(obstacle);
        if (!delta::contact::detection::isSphereOverlayInContact(
                a.pos[0], a.pos[1], a.pos[2], haloDiameter(a.diameter, a.epsilon),
                obstacle._centreOfMass[0], obstacle._centreOfMass[1], obstacle._centreOfMass[2],
                obs.getHaloDiameter())) {continue;}

        std::vector<delta::contact::contactpoint> pts = delta::contact::detection::sphereWithBarrierAB(
            a.pos[0], a.pos[1], a.pos[2], a.diameter, a.epsilon, a.friction,
            static_cast<int>(a.gid),
            obstacle._xCoordinates.data(), obstacle._yCoordinates.data(),
            obstacle._zCoordinates.data(), obs.getNumberOfTriangles(),
            obs.getEpsilon(), obs.getIsFriction(),
            obs.getGlobalParticleID());
        if (pts.empty()) {continue;}

        ParticleView b;
        loadObstacleView(obstacle, b);
        accumulateContacts(a, b, pts, force, torque);

        const long long obsGid = obs.getGlobalParticleID();
        _pairList.push_back(obsGid < a.gid ? std::make_pair(obsGid, a.gid)
                                           : std::make_pair(a.gid, obsGid));
      }

      const std::size_t base = 3 * static_cast<std::size_t>(i);
      for (int d = 0; d < 3; ++d) {
        frc[base + d] = force[d];
        trq[base + d] = torque[d];
      }

      const iREAL fmag = std::sqrt(force[0]*force[0] + force[1]*force[1] + force[2]*force[2]);
      if (fmag > _maxForce) {_maxForce = fmag;}
      const iREAL tmag = std::sqrt(torque[0]*torque[0] + torque[1]*torque[1] + torque[2]*torque[2]);
      if (tmag > _maxTorque) {_maxTorque = tmag;}

    }

    std::vector<iREAL>& acc = _forceCache[key];
    acc.resize(6 * static_cast<std::size_t>(npReal));
    for (int i = 0; i < npReal; ++i) {
      for (int d = 0; d < 3; ++d) {
        acc[6 * static_cast<std::size_t>(i) + d] = frc[3 * static_cast<std::size_t>(i) + d];
        acc[6 * static_cast<std::size_t>(i) + 3 + d] = trq[3 * static_cast<std::size_t>(i) + d];
      }
    }
  }

  /* Every pair is recorded exactly once globally (smaller global id wins), so
   * summing this over ranks is the unique global pair count. */

  applyForceCache(dt);
}

void delta::core::parallel::DemAmrexEngine::forcePassByPairs(iREAL dt)
{
  _maxForce = 0.0;
  _maxTorque = 0.0;
  _pairList.clear();
  _forceCache.clear();

  struct Slot {int grid; int tile; int local;};

  const int freeCount = static_cast<int>(_freeRecord.size());
  std::vector<ParticleView> localViews(static_cast<std::size_t>(freeCount));
  std::vector<ParticleView> ghostViews(static_cast<std::size_t>(freeCount));
  std::vector<char> isLocal(static_cast<std::size_t>(freeCount), 0);
  std::vector<char> hasGhost(static_cast<std::size_t>(freeCount), 0);
  std::vector<Slot> slots(static_cast<std::size_t>(freeCount), Slot{-1, -1, -1});

  auto freeOrdinalOf = [&](long long gid) -> int {
    const std::map<int, int>::const_iterator rec =
        _indexOfGlobalId.find(static_cast<int>(gid));
    if (rec == _indexOfGlobalId.end()) {return -1;}
    return _recordToFree[static_cast<std::size_t>(rec->second)];
  };

  /* Snapshot local real particles and their ghost copies. AMReX appends ghost
   * partners after the real segment of each tile, so the same ParticleView
   * loader covers both. Globals not owned here but within the halo are then
   * available as the B endpoint of cross-rank pairs. */
  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getConstParticleTileData();
    const int npReal = static_cast<int>(ptile.numRealParticles());
    const int npTotal = static_cast<int>(ptile.numTotalParticles());

    for (int i = 0; i < npReal; ++i)
    {
      ParticleView v;
      loadView(ptd, i, v);
      const int o = freeOrdinalOf(v.gid);
      if (o < 0) {continue;}

      localViews[static_cast<std::size_t>(o)] = v;
      isLocal[static_cast<std::size_t>(o)] = 1;
      slots[static_cast<std::size_t>(o)].grid  = mfi.index();
      slots[static_cast<std::size_t>(o)].tile  = mfi.LocalTileIndex();
      slots[static_cast<std::size_t>(o)].local = i;
    }

    for (int i = npReal; i < npTotal; ++i)
    {
      ParticleView v;
      loadView(ptd, i, v);
      const int o = freeOrdinalOf(v.gid);
      if (o < 0) {continue;}
      ghostViews[static_cast<std::size_t>(o)] = v;
      hasGhost[static_cast<std::size_t>(o)] = 1;
    }
  }

  /* Gather the global body snapshot: every rank owns exactly one copy of each
   * real particle, so the zero-padded sum is exact and identical on all ranks.
   * Building the hierarchy on the same global body list gives every rank the
   * same candidate pairs, stats, hMin and DtController decision (rank-consistent
   * dynamicDt). */
  const int bodyFields = 8;
  std::vector<iREAL> bodyBuffer(
      static_cast<std::size_t>(bodyFields) * static_cast<std::size_t>(freeCount), 0.0);
  for (int o = 0; o < freeCount; ++o)
  {
    if (isLocal[static_cast<std::size_t>(o)] == 0) {continue;}
    const ParticleView& v = localViews[static_cast<std::size_t>(o)];
    iREAL* dst = &bodyBuffer[static_cast<std::size_t>(bodyFields) * static_cast<std::size_t>(o)];
    for (int d = 0; d < 3; ++d) {
      dst[d]     = v.pos[d];
      dst[3 + d] = v.linVel[d];
    }
    dst[6] = v.diameter;
    dst[7] = 0.5 * v.diameter + v.epsilon;
  }
  if (freeCount > 0) {
    amrex::ParallelDescriptor::ReduceRealSum(
        bodyBuffer.data(), bodyFields * freeCount);
  }

  std::vector<GridBody> bodies(static_cast<std::size_t>(freeCount));
  for (int o = 0; o < freeCount; ++o)
  {
    const iREAL* src = &bodyBuffer[static_cast<std::size_t>(bodyFields) * static_cast<std::size_t>(o)];
    GridBody& b = bodies[static_cast<std::size_t>(o)];
    for (int d = 0; d < 3; ++d) {
      b.pos[d] = src[d];
      b.vel[d] = src[3 + d];
    }
    b.diameter = src[6];
    b.reach    = src[7];
  }

  const iREAL lo[3] = {_geom.ProbLo(0), _geom.ProbLo(1), _geom.ProbLo(2)};
  const iREAL hi[3] = {_geom.ProbHi(0), _geom.ProbHi(1), _geom.ProbHi(2)};
  const std::array<iREAL, 3> domLo = {{lo[0], lo[1], lo[2]}};
  const std::array<iREAL, 3> domHi = {{hi[0], hi[1], hi[2]}};

  _hierarchy.build(bodies, domLo, domHi, _reach);

  std::vector<iREAL> frc(3 * static_cast<std::size_t>(freeCount), 0.0);
  std::vector<iREAL> trq(3 * static_cast<std::size_t>(freeCount), 0.0);

  const std::vector<std::pair<int, int> >& pairs = _hierarchy.candidatePairs();
  _bodies = bodies;
  _hierarchyPairs = pairs;
  _hMin = _hierarchy.minCellEdge();

  auto viewOf = [&](int o, ParticleView*& out) -> bool {
    if (isLocal[static_cast<std::size_t>(o)]) {
      out = &localViews[static_cast<std::size_t>(o)];
      return true;
    }
    if (hasGhost[static_cast<std::size_t>(o)]) {
      out = &ghostViews[static_cast<std::size_t>(o)];
      return true;
    }
    return false;
  };

  for (std::size_t k = 0; k < pairs.size(); ++k)
  {
    const int ia = pairs[k].first;
    const int ib = pairs[k].second;
    const bool localA = isLocal[static_cast<std::size_t>(ia)] != 0;
    const bool localB = isLocal[static_cast<std::size_t>(ib)] != 0;
    if (!localA && !localB) {continue;}

    ParticleView* aView = nullptr;
    ParticleView* bView = nullptr;
    if (!viewOf(ia, aView) || !viewOf(ib, bView)) {continue;}

    /* Both endpoints, exactly as the serial engine stores each contact twice
     * (its B copy carries the negated normal): the force a body feels is the
     * one computed with it in the A slot. Each rank evaluates only its own real
     * endpoints; the remote owner evaluates the opposite endpoint from its own
     * ghost copy. */
    bool contactA = false;
    bool contactB = false;
    if (localA)
    {
      std::vector<delta::contact::contactpoint> pts = delta::contact::detection::sphere(
          aView->pos[0], aView->pos[1], aView->pos[2],
          aView->diameter, aView->epsilon, aView->friction,
          static_cast<int>(aView->gid),
          bView->pos[0], bView->pos[1], bView->pos[2],
          bView->diameter, bView->epsilon, bView->friction,
          static_cast<int>(bView->gid));
      if (!pts.empty()) {
        accumulateContacts(*aView, *bView, pts,
                           &frc[3 * static_cast<std::size_t>(ia)],
                           &trq[3 * static_cast<std::size_t>(ia)]);
        contactA = true;
      }
    }
    if (localB)
    {
      std::vector<delta::contact::contactpoint> pts = delta::contact::detection::sphere(
          bView->pos[0], bView->pos[1], bView->pos[2],
          bView->diameter, bView->epsilon, bView->friction,
          static_cast<int>(bView->gid),
          aView->pos[0], aView->pos[1], aView->pos[2],
          aView->diameter, aView->epsilon, aView->friction,
          static_cast<int>(aView->gid));
      if (!pts.empty()) {
        accumulateContacts(*bView, *aView, pts,
                           &frc[3 * static_cast<std::size_t>(ib)],
                           &trq[3 * static_cast<std::size_t>(ib)]);
        contactB = true;
      }
    }

    /* Report the pair only on the rank owning its smaller global id, so the
     * union over ranks is the unique global contact set. */
    if (contactA || contactB) {
      const long long gidA = _gidOfFree[static_cast<std::size_t>(ia)];
      const long long gidB = _gidOfFree[static_cast<std::size_t>(ib)];
      if (localA && gidA < gidB && contactA) {
        _pairList.push_back(std::make_pair(gidA, gidB));
      } else if (localB && gidB < gidA && contactB) {
        _pairList.push_back(std::make_pair(gidB, gidA));
      }
    }
  }

  /* Static obstacles: replicated read-only records, sphere x mesh scan. Same as
   * the neighbour-list path, independent of the broadphase. Only local real
   * particles exist here, so each obstacle pair is still resolved once. */
  for (int o = 0; o < freeCount; ++o)
  {
    if (isLocal[static_cast<std::size_t>(o)] == 0) {continue;}
    const ParticleView& a = localViews[static_cast<std::size_t>(o)];
    iREAL force[3]  = {frc[3 * static_cast<std::size_t>(o)],
                       frc[3 * static_cast<std::size_t>(o) + 1],
                       frc[3 * static_cast<std::size_t>(o) + 2]};
    iREAL torque[3] = {trq[3 * static_cast<std::size_t>(o)],
                       trq[3 * static_cast<std::size_t>(o) + 1],
                       trq[3 * static_cast<std::size_t>(o) + 2]};

    for (std::size_t b = 0; b < _obstacles.size(); ++b)
    {
      const Record& obstacle = _obstacles[b];
      Record& obs = readable(obstacle);
      if (!delta::contact::detection::isSphereOverlayInContact(
              a.pos[0], a.pos[1], a.pos[2], haloDiameter(a.diameter, a.epsilon),
              obstacle._centreOfMass[0], obstacle._centreOfMass[1], obstacle._centreOfMass[2],
              obs.getHaloDiameter())) {continue;}

      std::vector<delta::contact::contactpoint> pts = delta::contact::detection::sphereWithBarrierAB(
          a.pos[0], a.pos[1], a.pos[2], a.diameter, a.epsilon, a.friction,
          static_cast<int>(a.gid),
          obstacle._xCoordinates.data(), obstacle._yCoordinates.data(),
          obstacle._zCoordinates.data(), obs.getNumberOfTriangles(),
          obs.getEpsilon(), obs.getIsFriction(),
          obs.getGlobalParticleID());
      if (pts.empty()) {continue;}

      ParticleView bView;
      loadObstacleView(obstacle, bView);
      ParticleView aCopy = a;
      accumulateContacts(aCopy, bView, pts, force, torque);

      const long long obsGid = obs.getGlobalParticleID();
      const long long gid = a.gid;
      _pairList.push_back(obsGid < gid ? std::make_pair(obsGid, gid)
                                       : std::make_pair(gid, obsGid));
    }

    for (int d = 0; d < 3; ++d) {
      frc[3 * static_cast<std::size_t>(o) + d] = force[d];
      trq[3 * static_cast<std::size_t>(o) + d] = torque[d];
    }

    const iREAL fmag = std::sqrt(force[0]*force[0] + force[1]*force[1] + force[2]*force[2]);
    if (fmag > _maxForce) {_maxForce = fmag;}
    const iREAL tmag = std::sqrt(torque[0]*torque[0] + torque[1]*torque[1] + torque[2]*torque[2]);
    if (tmag > _maxTorque) {_maxTorque = tmag;}
  }

  /* Hand the accumulated forces to the shared apply pass, keyed like the
   * neighbour-list path so both modes go through the same serial ordering. */
  /* The cache is indexed per tile, so fill it tile by tile: sizes differ
   * between tiles and empty tiles exist. */
  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    const DemParticleContainer::PairIndex key(mfi.index(), mfi.LocalTileIndex());
    auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getConstParticleTileData();
    const int npReal = static_cast<int>(ptile.numRealParticles());
    std::vector<iREAL>& acc = _forceCache[key];
    acc.assign(6 * static_cast<std::size_t>(npReal), 0.0);
    const int* gids = ptd.idata(DemIntComp::globalId);
    for (int i = 0; i < npReal; ++i) {
      const int ordinal = freeOrdinalOf(gids[i]);
      if (ordinal < 0) {continue;}
      for (int d = 0; d < 3; ++d) {
        acc[6 * static_cast<std::size_t>(i) + d]           = frc[3 * static_cast<std::size_t>(ordinal) + d];
        acc[6 * static_cast<std::size_t>(i) + 3 + d]       = trq[3 * static_cast<std::size_t>(ordinal) + d];
      }
    }
  }

  applyForceCache(dt);

  if (_config.dynamicDt) {
    seedDtController();
    _lastDtDecision = _dtController.update(_bodies, _hierarchyPairs, _hMin);
    _currentDt = _lastDtDecision.dtNext;
  }
}

void delta::core::parallel::DemAmrexEngine::applyForceCache(iREAL dt)
{
  /* Pass B: apply the accumulated contact impulse, in serial deriveForces order
   * (linear velocity first, then updateAngular). */
  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    const int tile = mfi.LocalTileIndex();
    const DemParticleContainer::PairIndex key(mfi.index(), tile);
    const auto cached = _forceCache.find(key);
    if (cached == _forceCache.end()) {continue;}
    const std::vector<iREAL>& acc = cached->second;

    auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getParticleTileData();
    const int npReal = static_cast<int>(ptile.numRealParticles());

    for (int i = 0; i < npReal; ++i)
    {
      const std::size_t base = 6 * static_cast<std::size_t>(i);
      iREAL force[3];
      iREAL torque[3];
      for (int d = 0; d < 3; ++d) {
        force[d]  = acc[base + d];
        torque[d] = acc[base + 3 + d];
        ptd.rdata(DemRealComp::force + d)[i]  = force[d];
        ptd.rdata(DemRealComp::torque + d)[i] = torque[d];
      }

      ParticleView a;
      loadView(ptd, i, a);
      if (!(a.mass > 0.0)) {continue;}

      for (int d = 0; d < 3; ++d) {
        ptd.rdata(DemRealComp::linVel + d)[i] = a.linVel[d] + dt * (force[d] / a.mass);
      }
      iREAL refAng[3] = {a.refAngVel[0], a.refAngVel[1], a.refAngVel[2]};
      delta::dynamics::updateAngular(refAng, a.orient, a.inertia, a.inverse, torque, dt);
      for (int d = 0; d < 3; ++d) {
        ptd.rdata(DemRealComp::refAngVel + d)[i] = refAng[d];
      }
    }
  }
}

void delta::core::parallel::DemAmrexEngine::integrate(iREAL dt,
                                                     const std::array<iREAL, 3>& gravity)
{
  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getParticleTileData();
    const int npReal = static_cast<int>(ptile.numRealParticles());

    for (int i = 0; i < npReal; ++i)
    {
      iREAL linVel[3];
      for (int d = 0; d < 3; ++d) {
        linVel[d] = ptd.rdata(DemRealComp::linVel + d)[i] + dt * gravity[d];
        ptd.rdata(DemRealComp::linVel + d)[i] = linVel[d];
      }
      for (int d = 0; d < 3; ++d) {
        ptd.pos(d, i) += dt * linVel[d];
      }
      iREAL angVel[3];
      iREAL refAng[3];
      iREAL orient[9];
      for (int d = 0; d < 3; ++d) {
        angVel[d] = ptd.rdata(DemRealComp::angVel + d)[i];
        refAng[d] = ptd.rdata(DemRealComp::refAngVel + d)[i];
      }
      for (int d = 0; d < 9; ++d) {
        orient[d] = ptd.rdata(DemRealComp::orientation + d)[i];
      }
      /* updateRotationMatrix() also writes the world-frame angular velocity
       * (rotated referential one), exactly like Engine::updatePosition. */
      delta::dynamics::updateRotationMatrix(angVel, refAng, orient, dt);
      for (int d = 0; d < 3; ++d) {
        ptd.rdata(DemRealComp::angVel + d)[i] = angVel[d];
      }
      for (int d = 0; d < 9; ++d) {
        ptd.rdata(DemRealComp::orientation + d)[i] = orient[d];
      }
    }
  }
}

void delta::core::parallel::DemAmrexEngine::syncTo(std::vector<Record>& out) const
{
  /* Every rank has to end up with the full state for the equivalence tests, so
   * each rank writes only the particles it owns and the buffers are summed
   * (zero-filled elsewhere). ponytail: O(N) allreduce of the whole state per
   * call; if a real run needs per-step output, gather only the requested ids. */
  const int N = static_cast<int>(out.size());
  const int fields = 22;
  std::vector<iREAL> buffer(static_cast<std::size_t>(N) * fields, 0.0);

  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getConstParticleTileData();
    const int npReal = static_cast<int>(ptile.numRealParticles());
    const int* gids = ptd.idata(DemIntComp::globalId);

    for (int i = 0; i < npReal; ++i)
    {
      std::map<int, int>::const_iterator it = _indexOfGlobalId.find(gids[i]);
      if (it == _indexOfGlobalId.end() || it->second < 0 || it->second >= N) {continue;}
      const std::size_t base = static_cast<std::size_t>(it->second) * fields;
      for (int d = 0; d < 3; ++d) {
        buffer[base + 0 + d]  = ptd.pos(d, i);
        buffer[base + 12 + d] = ptd.rdata(DemRealComp::linVel + d)[i];
        buffer[base + 15 + d] = ptd.rdata(DemRealComp::angVel + d)[i];
        buffer[base + 18 + d] = ptd.rdata(DemRealComp::refAngVel + d)[i];
      }
      for (int d = 0; d < 9; ++d) {
        buffer[base + 3 + d] = ptd.rdata(DemRealComp::orientation + d)[i];
      }
      buffer[base + 21] = 1.0;
    }
  }

  if (N > 0) {
    amrex::ParallelDescriptor::ReduceRealSum(buffer.data(), N * fields);
  }

  for (int k = 0; k < N; ++k)
  {
    /* Obstacles are never in the container (they are replicated read-only and
     * not moved), so they carry no marker and their state is already correct in
     * `out`. Without this every scene with a static wall aborted here. */
    if (out[k].getIsObstacle()) {continue;}
    const std::size_t base = static_cast<std::size_t>(k) * fields;
    if (buffer[base + 21] != 1.0) {
      char msg[512];
      std::snprintf(msg, sizeof(msg),
                    "particle %d (global id %d) was not found on exactly one rank "
                    "(marker %g); the container lost or duplicated it",
                    k, out[k].getGlobalParticleID(), buffer[base + 21]);
      abortHere(msg);
    }
    for (int d = 0; d < 3; ++d) {
      out[k]._centre[d] = buffer[base + 0 + d];
      out[k]._centreOfMass[d] = buffer[base + 0 + d];
      out[k]._linearVelocity[d] = buffer[base + 12 + d];
      out[k]._angularVelocity[d] = buffer[base + 15 + d];
      out[k]._refAngularVelocity[d] = buffer[base + 18 + d];
    }
    for (int d = 0; d < 9; ++d) {
      out[k]._orientation[d] = buffer[base + 3 + d];
    }
  }
}

long long delta::core::parallel::DemAmrexEngine::contactPairCount() const
{
  std::vector<std::pair<long long, long long> > pairs;
  contactPairs(pairs);
  return static_cast<long long>(pairs.size());
}

void delta::core::parallel::DemAmrexEngine::contactPairs(
    std::vector<std::pair<long long, long long> >& out) const
{
  std::set<std::pair<long long, long long> > local;
  for (std::size_t k = 0; k < _pairList.size(); ++k) {
    const long long a = std::min(_pairList[k].first, _pairList[k].second);
    const long long b = std::max(_pairList[k].first, _pairList[k].second);
    local.insert(std::make_pair(a, b));
  }

  std::vector<long long> send;
  send.reserve(2 * local.size());
  for (std::set<std::pair<long long, long long> >::const_iterator it = local.begin();
       it != local.end(); ++it) {
    send.push_back(it->first);
    send.push_back(it->second);
  }

#ifdef AMREX_USE_MPI
  const int nProcs = static_cast<int>(amrex::ParallelDescriptor::NProcs());
  const int localCount = static_cast<int>(send.size());
  std::vector<int> counts(static_cast<std::size_t>(nProcs), 0);
  MPI_Allgather(&localCount, 1, MPI_INT, counts.empty() ? nullptr : counts.data(), 1,
                MPI_INT, amrex::ParallelDescriptor::Communicator());

  std::vector<int> displs(static_cast<std::size_t>(nProcs), 0);
  int total = 0;
  for (int r = 0; r < nProcs; ++r) {
    displs[static_cast<std::size_t>(r)] = total;
    total += counts[static_cast<std::size_t>(r)];
  }
  std::vector<long long> gathered(static_cast<std::size_t>(total), 0);
  MPI_Allgatherv(send.empty() ? nullptr : send.data(), localCount, MPI_LONG_LONG,
                 gathered.empty() ? nullptr : gathered.data(),
                 counts.empty() ? nullptr : counts.data(),
                 displs.empty() ? nullptr : displs.data(), MPI_LONG_LONG,
                 amrex::ParallelDescriptor::Communicator());
  local.clear();
  for (int i = 0; i + 1 < total; i += 2) {
    const long long a = std::min(gathered[i], gathered[i + 1]);
    const long long b = std::max(gathered[i], gathered[i + 1]);
    local.insert(std::make_pair(a, b));
  }
#endif

  out.assign(local.begin(), local.end());
}

iREAL delta::core::parallel::DemAmrexEngine::maxForceMagnitude() const
{
  iREAL value = _maxForce;
  amrex::ParallelDescriptor::ReduceRealMax(value);
  return value;
}

iREAL delta::core::parallel::DemAmrexEngine::maxTorqueMagnitude() const
{
  iREAL value = _maxTorque;
  amrex::ParallelDescriptor::ReduceRealMax(value);
  return value;
}

bool delta::core::parallel::DemAmrexEngine::findParticle(int globalId, int& lev, int& grid,
                                                         int& tile, int& index) const
{
  for (amrex::MFIter mfi = _pc->MakeMFIter(0); mfi.isValid(); ++mfi)
  {
    const auto& ptile = _pc->ParticlesAt(0, mfi);
    auto ptd = ptile.getConstParticleTileData();
    const int* gids = ptd.idata(DemIntComp::globalId);
    const int npReal = static_cast<int>(ptile.numRealParticles());
    for (int i = 0; i < npReal; ++i) {
      if (gids[i] == globalId) {
        lev = 0;
        grid = mfi.index();
        tile = mfi.LocalTileIndex();
        index = i;
        return true;
      }
    }
  }
  return false;
}

void delta::core::parallel::DemAmrexEngine::writeToVTK(const std::string& path, int step) const
{
  /* Same physical-coordinate mapping as buildGrid: index i spans
   * [ProbLo + i*dx, ProbLo + (i+1)*dx). The BoxArray is replicated, so the I/O
   * rank alone reconstructs the whole decomposition. */
  if (!amrex::ParallelDescriptor::IOProcessor()) {return;}

  std::vector<std::array<iREAL, 6> > boxes;
  boxes.reserve(static_cast<std::size_t>(_ba.size()));
  for (int i = 0; i < static_cast<int>(_ba.size()); ++i)
  {
    const amrex::Box& b = _ba[i];
    std::array<iREAL, 6> v;
    for (int d = 0; d < 3; ++d)
    {
      v[d]     = _geom.ProbLo(d) +  b.smallEnd(d)        * _geom.CellSize(d);
      v[3 + d] = _geom.ProbLo(d) + (b.bigEnd(d) + 1)     * _geom.CellSize(d);
    }
    boxes.push_back(v);
  }
  delta::core::io::writeSpaceDecompositionToVTK(path, step, boxes);
}
