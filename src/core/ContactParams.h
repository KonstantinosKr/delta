/*
 * ContactParams.h
 *
 * Runtime contact-law parameters, shared by the 2D and 3D solvers.
 *
 * The 3D core used to compile these in as SSPRING/SDAMPER macros, which meant a
 * scenario file's SPRING/DASHPOT block was read, printed, and then ignored. The
 * defaults below are exactly the old macro values, so a run that does not set
 * anything is bit-identical to before.
 *
 * Dimension-free on purpose: the 2D core keeps its own ContactParams2D because
 * it also carries a tangential stiffness and a Vec2 gravity, and forcing one
 * struct on both would mean a union of fields neither uses.
 */

#ifndef DELTA_CORE_CONTACTPARAMS_H_
#define DELTA_CORE_CONTACTPARAMS_H_

#include <array>
#include <cmath>
#include <limits>

#if !defined(iREAL)
#define iREAL double
#endif

namespace delta {
  namespace core {

/* Tangential friction law selectable per run. PersistentTangentialSpring is
 * the Phase 2 law: a tangential spring integrated from relative surface
 * velocity and clamped to the Coulomb cone. LegacyVelocityDamping reproduces
 * the old instantaneous -mu*fn*vt damping for regression comparisons. */
enum class ContactLaw
{
  PersistentTangentialSpring = 0,
  LegacyVelocityDamping = 1
};

/* ---- Phase 3 calibration helpers -----------------------------------------
 *
 * The contact law itself stays the linear spring-dashpot (plus Coulomb and
 * optional rolling resistance). These pure functions map physical material
 * inputs onto its coefficients:
 *
 *   k_n = E * L                      (E Young's modulus, L characteristic size)
 *   e   = exp(-zeta*pi/sqrt(1-zeta^2))  (linear 1-DOF restitution)
 *   zeta = -ln(e)/sqrt(pi^2 + ln(e)^2)  (inverse of the above)
 *   dt <= fraction * sqrt(m_eff / k_n)  (explicit step stability)
 *
 * They are shared by the serial Engine, the chapter-7 DtController and the
 * tests so there is one definition of each mapping. */
inline iREAL normalStiffnessFromYoung(iREAL youngModulus,
                                      iREAL characteristicSize)
{
  if (!(youngModulus > 0.0) || !(characteristicSize > 0.0)) {return 0.0;}
  return youngModulus * characteristicSize;
}

inline iREAL restitutionFromDampingRatio(iREAL dampingRatio)
{
  if (!(dampingRatio > 0.0)) {return 1.0;}
  if (dampingRatio >= 1.0) {return 0.0;}
  const iREAL pi = 3.14159265358979323846;
  return std::exp(-dampingRatio * pi /
                  std::sqrt(1.0 - dampingRatio * dampingRatio));
}

inline iREAL dampingRatioFromRestitution(iREAL restitution)
{
  if (!(restitution >= 0.0)) {return 0.5;}  /* sentinel: keep caller's ratio */
  if (restitution >= 1.0) {return 0.0;}
  if (restitution <= 0.0) {return 1.0;}      /* critically damped, no rebound */
  const iREAL pi = 3.14159265358979323846;
  const iREAL lnE = std::log(restitution);
  return -lnE / std::sqrt(pi * pi + lnE * lnE);
}

inline iREAL contactStabilityStep(iREAL stiffness, iREAL effectiveMass,
                                  iREAL fraction)
{
  if (!(stiffness > 0.0) || !(effectiveMass > 0.0) || !(fraction > 0.0))
    return std::numeric_limits<iREAL>::infinity();
  return fraction * std::sqrt(effectiveMass / stiffness);
}

struct ContactParams
{
  /* Normal spring stiffness and the dimensionless damping ratio. The damper
   * coefficient is 2 * dampingRatio * sqrt(stiffness * m_effective), the same
   * form both solvers already used. */
  iREAL spring      = 2.0e5;   /* was #define SSPRING 2E5  */
  iREAL dashpot     = 0.5;     /* was #define SDAMPER 0.5 */

  /* Coulomb limit, applied to the tangential force as mu * |normal force|.
   * Existing scenarios keep this single coefficient; Phase 3 calibration can
   * split it into static/dynamic values below. */
  iREAL friction    = 0.5;     /* was #define FRICTION 0.5 */

  /* Tangential spring stiffness for the persistent friction law. A value <= 0
   * derives a sensible default from the resolved normal stiffness (half of
   * spring), matching the usual DEM k_t ~ 0.5 k_n choice. */
  iREAL tangentialStiffness = 0.0;

  /* Friction-law selector; defaults to the persistent spring. */
  ContactLaw frictionLaw = ContactLaw::PersistentTangentialSpring;

  /* Body force; zero keeps gravity off, which is what the serial engine's
   * default was. */
  std::array<iREAL, 3> gravity = {{0.0, 0.0, 0.0}};

  /* ---- Phase 3 physical calibration inputs ------------------------------
   * Sentinels (0 / -1) leave the legacy fields above in charge, so an
   * unconfigured run is bit-identical to before. Setting a physical field
   * changes only the coefficient it calibrates. */
  iREAL youngModulus       = 0.0;   /* E (Pa); needs characteristicSize > 0 */
  iREAL characteristicSize = 0.0;   /* L (m), e.g. sphere diameter / mesh size */
  iREAL restitution        = -1.0;  /* e in [0,1]; < 0 keeps dashpot */
  iREAL staticFriction     = -1.0;  /* mu_s; < 0 falls back to friction */
  iREAL dynamicFriction    = -1.0;  /* mu_d; < 0 falls back to static/friction */
  iREAL rollingFriction    = 0.0;   /* dimensionless mu_r; 0 disables */

  /* Explicit stability fraction c in dt <= c * sqrt(m_eff / k_n). <= 0 disables
   * the bound; 0.2 is the usual DEM explicit-Euler choice. */
  iREAL stabilityFraction  = 0.2;

  iREAL resolvedNormalStiffness() const
  {
    if (youngModulus > 0.0 && characteristicSize > 0.0)
    {
      const iREAL k = normalStiffnessFromYoung(youngModulus, characteristicSize);
      if (k > 0.0) {return k;}
    }
    return (spring > 0.0) ? spring : 0.0;
  }

  iREAL resolvedDampingRatio() const
  {
    if (restitution >= 0.0) {return dampingRatioFromRestitution(restitution);}
    return (dashpot > 0.0) ? dashpot : 0.0;
  }

  iREAL resolvedStaticFriction() const
  {
    if (staticFriction >= 0.0) {return staticFriction;}
    if (dynamicFriction >= 0.0) {return dynamicFriction;}
    return (friction > 0.0) ? friction : 0.0;
  }

  iREAL resolvedDynamicFriction() const
  {
    if (dynamicFriction >= 0.0) {return dynamicFriction;}
    if (staticFriction >= 0.0) {return staticFriction;}
    return (friction > 0.0) ? friction : 0.0;
  }

  iREAL resolvedTangentialStiffness() const
  {
    if (tangentialStiffness > 0.0) {return tangentialStiffness;}
    return 0.5 * resolvedNormalStiffness();
  }
};

  }  /* namespace core */
}  /* namespace delta */

#endif /* DELTA_CORE_CONTACTPARAMS_H_ */
