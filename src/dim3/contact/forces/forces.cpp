#include "forces.h"

namespace {
  delta::core::ContactParams& paramStore()
  {
	static delta::core::ContactParams p;
	return p;
  }
}

const delta::core::ContactParams& delta::contact::forces::params()
{
  return paramStore();
}

void delta::contact::forces::setParams(const delta::core::ContactParams& p)
{
  paramStore() = p;
}

namespace {
/* mass <= 0 is an immovable obstacle (infinite mass), whose inverse mass is
 * zero. Keeping it explicit avoids 1/(1/mA + 1/0) collapsing the reduced mass
 * (and therefore the dashpot) to zero against walls. */
inline iREAL inverseMassOf(iREAL m)
{
  return (std::isfinite(m) && m > 0.0) ? (1.0 / m) : 0.0;
}

inline iREAL reducedMassOf(iREAL mA, iREAL mB)
{
  const iREAL invSum = inverseMassOf(mA) + inverseMassOf(mB);
  return (invSum > 0.0) ? (1.0 / invSum) : 0.0;
}

/* Normal contact law: Penalty is the zero-dashpot special case of the same
 * spring-dashpot formula (fn = kn*depth). Setting params().dashpot <= 0 gives
 * the undamped linear penalty spring of SPEC 3; otherwise the damping ratio
 * gives the SpringDashpot variant. The clamp removes any adhesive pull from a
 * separating dashpot inside the epsilon shell. */
inline iREAL normalForce(iREAL depth, iREAL ma, iREAL closingVelocity,
                         int manifoldCount)
{
  const delta::core::ContactParams& p = delta::contact::forces::params();
  const iREAL kn = p.resolvedNormalStiffness();
  const iREAL damping = p.resolvedDampingRatio();
  /* A manifold's points share the load: normalise both the per-point spring
   * stiffness and the per-point damping ratio by the active point count so an
   * N-point flat contact is not N times stiffer than a single-point contact.
   * Normalising before the coefficient is formed gives the stiffness term the
   * exact 1/N per point (total unchanged) and the damping term 1/sqrt(N) total,
   * which keeps a flat face from also being over-damped as N grows. */
  const iREAL scale = 1.0 / (iREAL)(manifoldCount > 0 ? manifoldCount : 1);
  const iREAL knPoint = kn * scale;
  const iREAL dampingPoint = damping * scale;
  iREAL fn = knPoint * depth +
             2.0 * dampingPoint * std::sqrt(knPoint * ma) * closingVelocity;
  if (!(fn > 0.0)) fn = 0.0;
  return fn;
}

inline iREAL dot3(const iREAL a[3], const iREAL b[3])
{
  return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

inline void cross3(const iREAL a[3], const iREAL b[3], iREAL out[3])
{
  out[0] = a[1]*b[2] - a[2]*b[1];
  out[1] = a[2]*b[0] - a[0]*b[2];
  out[2] = a[0]*b[1] - a[1]*b[0];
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

/* Deterministic orthonormal tangent frame (t1,t2) perpendicular to unit n. */
inline void tangentBasis(const iREAL n[3], iREAL t1[3], iREAL t2[3])
{
  iREAL r[3];
  if (std::fabs(n[0]) <= 0.9) { r[0] = 1.0; r[1] = 0.0; r[2] = 0.0; }
  else { r[0] = 0.0; r[1] = 1.0; r[2] = 0.0; }
  iREAL raw1[3], raw2[3];
  cross3(n, r, raw1);
  normalize3(raw1, t1);
  cross3(n, t1, raw2);
  normalize3(raw2, t2);
}

/* Friction from the cached tangential spring state. Returns false when the
 * contact point carries no persistent state (direct callers / legacy law) so
 * the caller falls back to the instantaneous velocity-damping law. */
inline bool persistentFrictionForce(const delta::contact::contactpoint& cp,
                                    iREAL normalForceMagnitude,
                                    iREAL friction[3])
{
  const delta::core::ContactParams& p = delta::contact::forces::params();
  if (!cp.persistent.active || p.frictionLaw != delta::core::ContactLaw::PersistentTangentialSpring)
    return false;

  const int manifoldCount = cp.manifoldCount > 0 ? cp.manifoldCount : 1;
  const iREAL kt = p.resolvedTangentialStiffness() / (iREAL)manifoldCount;
  const iREAL mu = cp.persistent.slipping ? p.resolvedDynamicFriction()
                                          : p.resolvedStaticFriction();
  const iREAL x0 = cp.persistent.xi[0];
  const iREAL x1 = cp.persistent.xi[1];
  iREAL xiWorld[3];
  for (int d = 0; d < 3; ++d)
    xiWorld[d] = x0 * cp.persistent.t1[d] + x1 * cp.persistent.t2[d];
  const iREAL sign = (cp.persistent.canonicalSign < 0) ? -1.0 : 1.0;
  for (int d = 0; d < 3; ++d)
    friction[d] = -sign * kt * xiWorld[d];

  const iREAL cap = mu * (normalForceMagnitude > 0.0 ? normalForceMagnitude : 0.0);
  const iREAL mag = std::sqrt(friction[0]*friction[0] +
                              friction[1]*friction[1] +
                              friction[2]*friction[2]);
  if (mag > cap && mag > 0.0)
  {
    const iREAL scale = cap / mag;
    friction[0] *= scale;
    friction[1] *= scale;
    friction[2] *= scale;
  }
  return true;
}
}

void delta::contact::forces::updatePersistentContact(
    delta::contact::contactpoint& cp,
    const iREAL positionASpatial[3],
    const iREAL angularA[3],
    const iREAL linearA[3],
    iREAL massA,
    const iREAL positionBSpatial[3],
    const iREAL angularB[3],
    const iREAL linearB[3],
    iREAL massB,
    iREAL dt)
{
  iREAL unitN[3];
  normalize3(cp.normal, unitN);

  /* Contact-point velocities, same cross-product convention as
   * getContactsForces(): v = linear + omega x (contact - centre). */
  iREAL rA[3] = {cp.x[0] - positionASpatial[0],
                 cp.x[1] - positionASpatial[1],
                 cp.x[2] - positionASpatial[2]};
  iREAL rB[3] = {cp.x[0] - positionBSpatial[0],
                 cp.x[1] - positionBSpatial[1],
                 cp.x[2] - positionBSpatial[2]};
  iREAL wA[3], wB[3];
  cross3(angularA, rA, wA);
  cross3(angularB, rB, wB);
  iREAL vA[3] = {wA[0] + linearA[0], wA[1] + linearA[1], wA[2] + linearA[2]};
  iREAL vB[3] = {wB[0] + linearB[0], wB[1] + linearB[1], wB[2] + linearB[2]};

  /* Spring uses vij = vB - vA dotted with the normal pointing B -> A. */
  iREAL vij[3] = {vB[0] - vA[0], vB[1] - vA[1], vB[2] - vA[2]};
  const iREAL closing = dot3(vij, unitN);
  const int manifoldCount = cp.manifoldCount > 0 ? cp.manifoldCount : 1;
  const iREAL fn = normalForce(cp.depth, reducedMassOf(massA, massB),
                               closing, manifoldCount);

  iREAL t1[3], t2[3];
  tangentBasis(unitN, t1, t2);

  delta::contact::PersistentContactState& st = cp.persistent;
  iREAL oldWorld[3] = {0.0, 0.0, 0.0};
  if (st.active)
  {
    for (int d = 0; d < 3; ++d)
      oldWorld[d] = st.xi[0] * st.t1[d] + st.xi[1] * st.t2[d];
  }
  iREAL xi0 = dot3(oldWorld, t1);
  iREAL xi1 = dot3(oldWorld, t2);

  /* Tangential relative velocity of body A with respect to body B. */
  iREAL vrel[3] = {vA[0] - vB[0], vA[1] - vB[1], vA[2] - vB[2]};
  const iREAL vn = dot3(vrel, unitN);
  iREAL vt[3] = {vrel[0] - unitN[0] * vn,
                 vrel[1] - unitN[1] * vn,
                 vrel[2] - unitN[2] * vn};
  xi0 += dot3(vt, t1) * dt;
  xi1 += dot3(vt, t2) * dt;

  const delta::core::ContactParams& p = delta::contact::forces::params();
  const iREAL kt = p.resolvedTangentialStiffness() / (iREAL)manifoldCount;
  const iREAL muStatic = cp.friction ? p.resolvedStaticFriction() : 0.0;
  const iREAL muDynamic = cp.friction ? p.resolvedDynamicFriction() : 0.0;
  const iREAL mag = std::sqrt(xi0 * xi0 + xi1 * xi1);
  bool slipping = st.slipping;
  iREAL cap = 0.0;
  if (kt > 0.0)
  {
    if (!slipping)
    {
      const iREAL staticCap = (muStatic * fn) / kt;
      if (mag > staticCap) {slipping = true;}
      else {cap = staticCap;}
    }
    if (slipping)
    {
      const iREAL dynamicCap = (muDynamic * fn) / kt;
      if (mag <= dynamicCap)
      {
        slipping = false;
        cap = (muStatic * fn) / kt;
      }
      else
      {
        cap = dynamicCap;
      }
    }
  }
  if (mag > cap && mag > 0.0)
  {
    const iREAL scale = cap / mag;
    xi0 *= scale;
    xi1 *= scale;
  }

  st.previousNormalForce = st.normalForce;
  st.normalForce = fn;
  st.slipping = slipping;
  st.xi[0] = xi0;
  st.xi[1] = xi1;
  for (int d = 0; d < 3; ++d)
  {
    st.t1[d] = t1[d];
    st.t2[d] = t2[d];
    st.normal[d] = unitN[d];
  }
  st.active = true;
}

void delta::contact::forces::spring(
    iREAL normal[3],
    iREAL conpnt[3],
    iREAL depth,
    iREAL vij[3],
    iREAL positionASpatial[3],
    iREAL positionBSpatial[3],
    iREAL positionAReferential[3],
    iREAL positionBReferential[3],
    iREAL massA,
    iREAL massB,
    iREAL rotationA[9],
    iREAL rotationB[9],
    iREAL inverseA[9],
    iREAL inverseB[9],
    iREAL f[3],
    iREAL &forc,
    int manifoldCount)
{
  //RefConPoint = Rotation^T *(spatial contact point - spatial centre) + RefCentre;
  iREAL refconptA[3], refconptB[3], conptSubPosition[3];

  conptSubPosition[0] = conpnt[0] - positionASpatial[0];
  conptSubPosition[1] = conpnt[1] - positionASpatial[1];
  conptSubPosition[2] = conpnt[2] - positionASpatial[2];

  refconptA[0] = (conptSubPosition[0]*rotationA[0] + conptSubPosition[1]*rotationA[1] + conptSubPosition[2]*rotationA[2])+positionAReferential[0];
  refconptA[1] = (conptSubPosition[0]*rotationA[3] + conptSubPosition[1]*rotationA[4] + conptSubPosition[2]*rotationA[5])+positionAReferential[1];
  refconptA[2] = (conptSubPosition[0]*rotationA[6] + conptSubPosition[1]*rotationA[7] + conptSubPosition[2]*rotationA[8])+positionAReferential[2];


  conptSubPosition[0] = conpnt[0] - positionBSpatial[0];
  conptSubPosition[1] = conpnt[1] - positionBSpatial[1];
  conptSubPosition[2] = conpnt[2] - positionBSpatial[2];

  /*std::cout << "conpnt:" << std::fixed << std::setprecision(10)
                             << conpnt[0] << " " << std::fixed << std::setprecision(10)
                             << conpnt[1] << " " << std::fixed << std::setprecision(10)
                             << conpnt[2] << " " << std::fixed << std::setprecision(10) << std::endl;
  std::cout << "positionBSpatial:" << std::fixed << std::setprecision(10)
                             << positionBSpatial[0] << " " << std::fixed << std::setprecision(10)
                             << positionBSpatial[1] << " " << std::fixed << std::setprecision(10)
                             << positionBSpatial[2] << " " << std::fixed << std::setprecision(10) << std::endl;*/
  /*
	std::cout << "conptSubPosition:" << std::fixed << std::setprecision(10)
	                           << conptSubPosition[0] << " " << std::fixed << std::setprecision(10)
	                           << conptSubPosition[1] << " " << std::fixed << std::setprecision(10)
	                           << conptSubPosition[2] << " " << std::fixed << std::setprecision(10) << std::endl;*/

  refconptB[0] = (conptSubPosition[0]*rotationB[0] + conptSubPosition[1]*rotationB[1] + conptSubPosition[2]*rotationB[2])+positionBReferential[0];
  refconptB[1] = (conptSubPosition[0]*rotationB[3] + conptSubPosition[1]*rotationB[4] + conptSubPosition[2]*rotationB[5])+positionBReferential[1];
  refconptB[2] = (conptSubPosition[0]*rotationB[6] + conptSubPosition[1]*rotationB[7] + conptSubPosition[2]*rotationB[8])+positionBReferential[2];

  //H_N is a 1x6 matrix; n^T is a 1x3 "matrix" (normal vector transposed);
  //[Rotation*(RefCentre-RefConPnt)   Identity] is a 3x6 matrix; 1x3 * 3x6 = 1x6;
  iREAL rPositionContactPnti[9];//3x3
  iREAL rPositionContactPntj[9];

  rPositionContactPnti[0] = 0.0;										                rPositionContactPnti[3] = -positionAReferential[2]-refconptA[2];  rPositionContactPnti[6] = positionAReferential[1]-refconptA[1];
  rPositionContactPnti[1] = positionAReferential[2]-refconptA[2];		rPositionContactPnti[4] = 0.0;									                  rPositionContactPnti[7] = -positionAReferential[0]-refconptA[0];
  rPositionContactPnti[2] = -positionAReferential[1]-refconptA[1];	rPositionContactPnti[5] = positionAReferential[0]-refconptA[0];	  rPositionContactPnti[8] = 0.0;

  rPositionContactPntj[0] = 0.0;										                rPositionContactPntj[3] = -positionBReferential[2]-refconptB[2];  rPositionContactPntj[6] = positionBReferential[1]-refconptB[1];
  rPositionContactPntj[1] = positionBReferential[2]-refconptB[2];		rPositionContactPntj[4] = 0.0;									                  rPositionContactPntj[7] = -positionBReferential[0]-refconptB[0];
  rPositionContactPntj[2] = -positionBReferential[1]-refconptB[1];	rPositionContactPntj[5] = positionBReferential[0]-refconptB[0];	  rPositionContactPntj[8] = 0.0;

  /*std::cout << "positionBReferential:" << std::fixed << std::setprecision(10)
						 << positionBReferential[0] << " " << std::fixed << std::setprecision(10)
						 << positionBReferential[1] << " " << std::fixed << std::setprecision(10)
						 << positionBReferential[2] << " " << std::fixed << std::setprecision(10) << std::endl;

  std::cout << "refconptB:" << std::fixed << std::setprecision(10)
						   << refconptB[0] << " " << std::fixed << std::setprecision(10)
						   << refconptB[1] << " " << std::fixed << std::setprecision(10)
						   << refconptB[2] << " " << std::fixed << std::setprecision(10) << std::endl;*/

  /*std::cout << "rPositionContactPntj:" << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[0] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[1] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[2] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[3] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[4] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[5] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[6] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[7] << " " << std::fixed << std::setprecision(10)
					 << rPositionContactPntj[8] << " " << std::fixed << std::setprecision(10) << std::endl;
*/

  iREAL RIi[18];//[Rotation*(RefCentre-RefConPnt)   Identity]
  iREAL RIj[18];

  NNMUL(rotationA, rPositionContactPnti, RIi);

  RIi[9] = 1.0;		RIi[12] = 0.0;	RIi[15] = 0.0;
  RIi[10] = 0.0;	RIi[13] = 1.0;	RIi[16] = 0.0;
  RIi[11] = 0.0;	RIi[14] = 0.0;	RIi[17] = 1.0;

  NNMUL(rotationB, rPositionContactPntj, RIj);

  RIj[9] = 1.0;		RIj[12] = 0.0;	RIj[15] = 0.0;
  RIj[10] = 0.0;	RIj[13] = 1.0;	RIj[16] = 0.0;
  RIj[11] = 0.0;	RIj[14] = 0.0;	RIj[17] = 1.0;

  //H_N is a 1x6 matrix; n^T is a 1x3 "matrix" (normal vector transposed);
  //[Rotation*(RefCentre-RefConPnt)   Identity] is a 3x6 matrix; 1x3 * 3x6 = 1x6;
  iREAL Hi_n[6];
  iREAL Hj_n[6];

  //RIi[0];RIi[3];RIi[6];RIi[9];RIi[12];RIi[15];
  //RIi[1];RIi[4];RIi[7];RIi[10];RIi[13];RIi[16];
  //RIi[2];RIi[5];RIi[8];RIi[11];RIi[14];RIi[17];

  Hi_n[0] = normal[0]*RIi[0] + normal[1]*RIi[1] + normal[2]*RIi[2];
  Hi_n[1] = normal[0]*RIi[3] + normal[1]*RIi[4] + normal[2]*RIi[5];
  Hi_n[2] = normal[0]*RIi[6] + normal[1]*RIi[7] + normal[2]*RIi[8];
  Hi_n[3] = normal[0]*RIi[9] + normal[1]*RIi[10] + normal[2]*RIi[11];
  Hi_n[4] = normal[0]*RIi[12] + normal[1]*RIi[13] + normal[2]*RIi[14];
  Hi_n[5] = normal[0]*RIi[15] + normal[1]*RIi[16] + normal[2]*RIi[17];

  Hj_n[0] = normal[0]*RIj[0] + normal[1]*RIj[1] + normal[2]*RIj[2];
  Hj_n[1] = normal[0]*RIj[3] + normal[1]*RIj[4] + normal[2]*RIj[5];
  Hj_n[2] = normal[0]*RIj[6] + normal[1]*RIj[7] + normal[2]*RIj[8];
  Hj_n[3] = normal[0]*RIj[9] + normal[1]*RIj[10] + normal[2]*RIj[11];
  Hj_n[4] = normal[0]*RIj[12] + normal[1]*RIj[13] + normal[2]*RIj[14];
  Hj_n[5] = normal[0]*RIj[15] + normal[1]*RIj[16] + normal[2]*RIj[17];

  const iREAL invMassA = inverseMassOf(massA);
  const iREAL invMassB = inverseMassOf(massB);

  iREAL ui[36];
  ui[0] = inverseA[0]; ui[6] = inverseA[3];	ui[12] = inverseA[6];	ui[18] = 0.0;		  	  ui[24] = 0.0; 		    ui[30] = 0.0;
  ui[1] = inverseA[1]; ui[7] = inverseA[4];	ui[13] = inverseA[7];	ui[19] = 0.0;			    ui[25] = 0.0; 		    ui[31] = 0.0;
  ui[2] = inverseA[2]; ui[8] = inverseA[5];	ui[14] = inverseA[8];	ui[20] = 0.0;   		  ui[26] = 0.0; 		    ui[32] = 0.0;
  ui[3] = 0.0; 		   	 ui[9] = 0.0;				  ui[15] = 0.0;				  ui[21] = invMassA; ui[27] = 0.0; 		    ui[33] = 0.0;
  ui[4] = 0.0;		     ui[10] = 0.0;			  ui[16] = 0.0;				  ui[22] = 0.0;   		  ui[28] = invMassA; ui[34] = 0.0;
  ui[5] = 0.0;		     ui[11] = 0.0;			  ui[17] = 0.0;				  ui[23] = 0.0;   		  ui[29] = 0.0; 		    ui[35] = invMassA;

  iREAL uj[36];
  uj[0] = inverseB[0]; uj[6] = inverseB[3];	uj[12] = inverseB[6];	uj[18] = 0.0;			    uj[24] = 0.0; 		    uj[30] = 0.0;
  uj[1] = inverseB[1]; uj[7] = inverseB[4];	uj[13] = inverseB[7];	uj[19] = 0.0;			    uj[25] = 0.0; 		    uj[31] = 0.0;
  uj[2] = inverseB[2]; uj[8] = inverseB[5];	uj[14] = inverseB[8];	uj[20] = 0.0;   		  uj[26] = 0.0; 		    uj[32] = 0.0;
  uj[3] = 0.0; 		   	 uj[9] = 0;				    uj[15] = 0.0;				  uj[21] = invMassB; uj[27] = 0.0; 		    uj[33] = 0.0;
  uj[4] = 0.0;		     uj[10] = 0;			    uj[16] = 0.0;				  uj[22] = 0.0;   		  uj[28] = invMassB; uj[34] = 0.0;
  uj[5] = 0.0;		     uj[11] = 0;			    uj[17] = 0.0;				  uj[23] = 0.0;   		  uj[29] = 0.0; 		    uj[35] = invMassB;

  //H_N (1x6) * [] (6x6)
  iREAL Hi[6], Hj[6];

  Hi[0] = Hi_n[0]*ui[0] + Hi_n[1]*ui[1] + Hi_n[2]*ui[2] + Hi_n[3]*ui[3] + Hi_n[4]*ui[4] + Hi_n[5]*ui[5];
  Hi[1] = Hi_n[0]*ui[6] + Hi_n[1]*ui[7] + Hi_n[2]*ui[8] + Hi_n[3]*ui[9] + Hi_n[4]*ui[10] + Hi_n[5]*ui[11];
  Hi[2] = Hi_n[0]*ui[12] + Hi_n[1]*ui[13] + Hi_n[2]*ui[14] + Hi_n[3]*ui[15] + Hi_n[4]*ui[16] + Hi_n[5]*ui[17];
  Hi[3] = Hi_n[0]*ui[18] + Hi_n[1]*ui[19] + Hi_n[2]*ui[20] + Hi_n[3]*ui[21] + Hi_n[4]*ui[22] + Hi_n[5]*ui[23];
  Hi[4] = Hi_n[0]*ui[24] + Hi_n[1]*ui[25] + Hi_n[2]*ui[26] + Hi_n[3]*ui[27] + Hi_n[4]*ui[28] + Hi_n[5]*ui[29];
  Hi[5] = Hi_n[0]*ui[30] + Hi_n[1]*ui[31] + Hi_n[2]*ui[32] + Hi_n[3]*ui[33] + Hi_n[4]*ui[34] + Hi_n[5]*ui[35];

  /*std::cout << "Hj_n:" << std::fixed << std::setprecision(10)
					   << Hj_n[0] << " " << std::fixed << std::setprecision(10)
					   << Hj_n[1] << " " << std::fixed << std::setprecision(10)
					   << Hj_n[2] << " " << std::fixed << std::setprecision(10)
					   << Hj_n[3] << " " << std::fixed << std::setprecision(10)
					   << Hj_n[4] << " " << std::fixed << std::setprecision(10)
					   << Hj_n[5] << " " << std::fixed << std::setprecision(10) << std::endl;

  std::cout << "uj:" << std::fixed << std::setprecision(10)
					 << uj[0] << " " << std::fixed << std::setprecision(10)
					 << uj[1] << " " << std::fixed << std::setprecision(10)
					 << uj[2] << " " << std::fixed << std::setprecision(10)
					 << uj[3] << " " << std::fixed << std::setprecision(10)
					 << uj[4] << " " << std::fixed << std::setprecision(10)
					 << uj[5] << " " << std::fixed << std::setprecision(10) << std::endl;*/


  Hj[0] = Hj_n[0]*uj[0] + Hj_n[1]*uj[1] + Hj_n[2]*uj[2] + Hj_n[3]*uj[3] + Hj_n[4]*uj[4] + Hj_n[5]*uj[5];
  Hj[1] = Hj_n[0]*uj[6] + Hj_n[1]*uj[7] + Hj_n[2]*uj[8] + Hj_n[3]*uj[9] + Hj_n[4]*uj[10] + Hj_n[5]*uj[11];
  Hj[2] = Hj_n[0]*uj[12] + Hj_n[1]*uj[13] + Hj_n[2]*uj[14] + Hj_n[3]*uj[15] + Hj_n[4]*uj[16] + Hj_n[5]*uj[17];
  Hj[3] = Hj_n[0]*uj[18] + Hj_n[1]*uj[19] + Hj_n[2]*uj[20] + Hj_n[3]*uj[21] + Hj_n[4]*uj[22] + Hj_n[5]*uj[23];
  Hj[4] = Hj_n[0]*uj[24] + Hj_n[1]*uj[25] + Hj_n[2]*uj[26] + Hj_n[3]*uj[27] + Hj_n[4]*uj[28] + Hj_n[5]*uj[29];
  Hj[5] = Hj_n[0]*uj[30] + Hj_n[1]*uj[31] + Hj_n[2]*uj[32] + Hj_n[3]*uj[33] + Hj_n[4]*uj[34] + Hj_n[5]*uj[35];

  //std::cout << "Hi:" << std::fixed << std::setprecision(10) << Hi[0] << " " << std::fixed << std::setprecision(10) << Hi[1] << " " << std::fixed << std::setprecision(10) << Hi[2] << " " << std::fixed << std::setprecision(10) << Hi[3] << " " << std::fixed << std::setprecision(10) << Hi[4] << " " << std::fixed << std::setprecision(10) << Hi[5] << std::endl;
//std::cout << "Hj:" << std::fixed << std::setprecision(10) << Hj[0] << " " << std::fixed << std::setprecision(10) << Hj[1] << " " << std::fixed << std::setprecision(10) << Hj[2] << " " << std::fixed << std::setprecision(10) << Hj[3] << " " << std::fixed << std::setprecision(10) << Hj[4] << " " << std::fixed << std::setprecision(10) << Hj[5] << std::endl;

  iREAL W_NN = (Hi[0]*Hi_n[0] + Hi[1]*Hi_n[1] + Hi[2]*Hi_n[2] + Hi[3]*Hi_n[3] + Hi[4]*Hi_n[4] + Hi[5]*Hi_n[5]) +
				   (Hj[0]*Hj_n[0] + Hj[1]*Hj_n[1] + Hj[2]*Hj_n[2] + Hj[3]*Hj_n[3] + Hj[4]*Hj_n[4] + Hj[5]*Hj_n[5]);

  //ma = 1.0/2000.0; //the lower ma (the higher the W_NN > 1000), the more energy is dampped

  //ma = 1.0/W_NN;

  iREAL ma = reducedMassOf(massA, massB);

  iREAL velocity = (vij[0]*normal[0]) + (vij[1]*normal[1]) + (vij[2]*normal[2]);

  iREAL force = normalForce(depth, ma, velocity, manifoldCount);

  f[0] = force*normal[0];
  f[1] = force*normal[1];
  f[2] = force*normal[2];

  forc = force;

  #ifdef CONTACTSTATS
  std::cout << ", dashpot=" << std::fixed << std::setprecision(10) << params().dashpot
            << ", spring=" << std::fixed << std::setprecision(10) << params().spring
            << ", 1/W_NN=" << std::fixed << std::setprecision(10) << ma
            << ", force=" << std::fixed << std::setprecision(10) << force << std::endl;
  #endif
}

void delta::contact::forces::springSphere(
    iREAL normal[3],
    iREAL depth,
    iREAL relativeVelocity[3],
    iREAL massA,
    iREAL massB,
    iREAL f[3],
    iREAL &forc,
    int manifoldCount)
{
  iREAL ma = reducedMassOf(massA, massB);

  iREAL velocity = (relativeVelocity[0]*normal[0]) + (relativeVelocity[1]*normal[1]) + (relativeVelocity[2]*normal[2]);

  iREAL force = normalForce(depth, ma, velocity, manifoldCount);

  f[0] = force*normal[0];
  f[1] = force*normal[1];
  f[2] = force*normal[2];

  forc = force;

  #ifdef CONTACTSTATS
  std::cout << ", dashpot=" << std::fixed << std::setprecision(10) << params().dashpot
            << ", spring=" << std::fixed << std::setprecision(10) << params().spring
            << ", 1/W_NN=" << std::fixed << std::setprecision(10) << ma
            << ", force=" << std::fixed << std::setprecision(10) << force << std::endl;
  #endif
}

void delta::contact::forces::friction(
    iREAL normal[3],
    iREAL vi[3],
    iREAL force,
    iREAL friction[3],
    int materialA,
    int materialB,
    bool isSphere)
{
  /* vi is the contact-point velocity of A relative to B; friction opposes its
   * tangential component. params().friction is the Coulomb coefficient mu, and
   * the raw tangential force magnitude is clamped to mu*fn. */
  const iREAL vn = (vi[0]*normal[0]) + (vi[1]*normal[1]) + (vi[2]*normal[2]);
  const iREAL vt[3] = {
    vi[0] - normal[0]*vn,
    vi[1] - normal[1]*vn,
    vi[2] - normal[2]*vn
  };

  const iREAL mu = params().resolvedDynamicFriction();
  const iREAL fn = (force > 0.0) ? force : 0.0;
  const iREAL cap = mu * fn;

  friction[0] = -vt[0] * mu * fn;
  friction[1] = -vt[1] * mu * fn;
  friction[2] = -vt[2] * mu * fn;

  const iREAL mag = std::sqrt(friction[0]*friction[0] + friction[1]*friction[1] + friction[2]*friction[2]);
  if (mag > cap && mag > 0.0)
  {
    const iREAL scale = cap / mag;
    friction[0] *= scale;
    friction[1] *= scale;
    friction[2] *= scale;
  }

  (void)materialA;
  (void)materialB;
  (void)isSphere;
}

void delta::contact::forces::getContactsForces(
  std::vector<delta::contact::contactpoint> &conpnt,
  iREAL positionASpatial[3],
  iREAL positionAReferential[3],
  iREAL angularA[3],
  iREAL refAngularA[3],
  iREAL linearA[3],
  iREAL massA,
  iREAL inverseA[9],
  iREAL rotationA[9],
  int   materialA,

  iREAL positionBSpatial[3],
  iREAL positionBReferential[3],
  iREAL angularB[3],
  iREAL refAngularB[3],
  iREAL linearB[3],
  iREAL massB,
  iREAL inverseB[9],
  iREAL rotationB[9],
  int   materialB,

  iREAL force[3],
  iREAL torque[3],
  bool  isSphere)
{

  for(unsigned int k = 0; k<conpnt.size(); k++)
  {
    iREAL z[3], vi[3], vj[3], vij[3];

    //contact point - position i
    z[0] = conpnt[k].x[0]-positionASpatial[0];
    z[1] = conpnt[k].x[1]-positionASpatial[1];
    z[2] = conpnt[k].x[2]-positionASpatial[2];

    //cross product - relative angular i to contact point plus linear i
    vi[0] = angularA[1]*z[2]-angularA[2]*z[1] + linearA[0];
    vi[1] = angularA[2]*z[0]-angularA[0]*z[2] + linearA[1];
    vi[2] = angularA[0]*z[1]-angularA[1]*z[0] + linearA[2];

    //contact point - position j
    z[0] = conpnt[k].x[0]-positionBSpatial[0];
    z[1] = conpnt[k].x[1]-positionBSpatial[1];
    z[2] = conpnt[k].x[2]-positionBSpatial[2];

    //cross product - relative angular j to contact point plus linear j
    vj[0] = angularB[1]*z[2]-angularB[2]*z[1] + linearB[0];
    vj[1] = angularB[2]*z[0]-angularB[0]*z[2] + linearB[1];
    vj[2] = angularB[0]*z[1]-angularB[1]*z[0] + linearB[2];

    //relative velocities
    vij[0] = vj[0] - vi[0];
    vij[1] = vj[1] - vi[1];
    vij[2] = vj[2] - vi[2];

    iREAL f[] = {0.0, 0.0, 0.0}, friction[] = {0.0, 0.0, 0.0}, forc;

    const int manifoldCount = conpnt[k].manifoldCount > 0 ? conpnt[k].manifoldCount : 1;
    if(isSphere)
    {
      delta::contact::forces::springSphere(conpnt[k].normal, conpnt[k].depth, vij, massA, massB, f, forc, manifoldCount);
    } else {
      delta::contact::forces::spring(conpnt[k].normal, conpnt[k].x, conpnt[k].depth, vij,
                                  positionASpatial, positionBSpatial,
                                  positionAReferential, positionBReferential, massA, massB,
                                  rotationA, rotationB, inverseA, inverseB, f, forc, manifoldCount);
    }

    // Friction acts on the relative contact velocity of this body w.r.t. the
    // partner, not on this body's absolute contact velocity. Persistent mode
    // reads the canonical tangential spring state prepared once per step; the
    // legacy velocity-damping law remains available for direct callers and
    // regression comparisons.
    iREAL vAB[3] = {vi[0] - vj[0], vi[1] - vj[1], vi[2] - vj[2]};
    if(conpnt[k].friction)
    {
      if(!persistentFrictionForce(conpnt[k], forc, friction))
        delta::contact::forces::friction(conpnt[k].normal, vAB, forc, friction, materialA, materialB, isSphere);
    }

    //accumulate force
    force[0] += f[0] + friction[0];
    force[1] += f[1] + friction[1];
    force[2] += f[2] + friction[2];

    iREAL arm[3];
    //contact-position = arm
    arm[0] = conpnt[k].x[0]-positionASpatial[0];
    arm[1] = conpnt[k].x[1]-positionASpatial[1];
    arm[2] = conpnt[k].x[2]-positionASpatial[2];

    //cross product accumulate torque; friction acts at the same arm as normal
    torque[0] += arm[1]*(f[2]+friction[2]) - arm[2]*(f[1]+friction[1]);
    torque[1] += arm[2]*(f[0]+friction[0]) - arm[0]*(f[2]+friction[2]);
    torque[2] += arm[0]*(f[1]+friction[1]) - arm[1]*(f[0]+friction[0]);

    if(isSphere)
    {
      const iREAL muRoll = params().rollingFriction;
      if(muRoll > 0.0 && forc > 0.0)
      {
        const iREAL wRel[3] = {angularA[0] - angularB[0],
                               angularA[1] - angularB[1],
                               angularA[2] - angularB[2]};
        const iREAL w = std::sqrt(wRel[0]*wRel[0] + wRel[1]*wRel[1] +
                                  wRel[2]*wRel[2]);
        if(w > 1e-30)
        {
          const iREAL radius = std::sqrt(arm[0]*arm[0] + arm[1]*arm[1] +
                                         arm[2]*arm[2]);
          const iREAL tauRoll = muRoll * radius * forc;
          torque[0] -= (wRel[0]/w) * tauRoll;
          torque[1] -= (wRel[1]/w) * tauRoll;
          torque[2] -= (wRel[2]/w) * tauRoll;
        }
      }
    }
  }
}

void delta::contact::forces::getContactForce(
  delta::contact::contactpoint conpnt,
  iREAL positionASpatial[3],
  iREAL positionAReferential[3],
  iREAL angularA[3],
  iREAL refAngularA[3],
  iREAL linearA[3],
  iREAL massA,
  iREAL inverseA[9],
  iREAL rotationA[9],
  int   materialA,

  iREAL positionBSpatial[3],
  iREAL positionBReferential[3],
  iREAL angularB[3],
  iREAL refAngularB[3],
  iREAL linearB[3],
  iREAL massB,
  iREAL inverseB[9],
  iREAL rotationB[9],
  int   materialB,

  iREAL force[3],
  iREAL torque[3],
  iREAL frict[3],
  bool  isSphere)
{
  iREAL z[3], vi[3], vj[3], vij[3];

  //contact point - position i
  z[0] = conpnt.x[0]-positionASpatial[0];
  z[1] = conpnt.x[1]-positionASpatial[1];
  z[2] = conpnt.x[2]-positionASpatial[2];

  //cross product - relative angular i to contact point plus linear i
  vi[0] = angularA[1]*z[2]-angularA[2]*z[1] + linearA[0];
  vi[1] = angularA[2]*z[0]-angularA[0]*z[2] + linearA[1];
  vi[2] = angularA[0]*z[1]-angularA[1]*z[0] + linearA[2];

  //contact point - position j
  z[0] = conpnt.x[0]-positionBSpatial[0];
  z[1] = conpnt.x[1]-positionBSpatial[1];
  z[2] = conpnt.x[2]-positionBSpatial[2];

  //cross product - relative angular j to contact point plus linear j
  vj[0] = angularB[1]*z[2]-angularB[2]*z[1] + linearB[0];
  vj[1] = angularB[2]*z[0]-angularB[0]*z[2] + linearB[1];
  vj[2] = angularB[0]*z[1]-angularB[1]*z[0] + linearB[2];

  //relative velocities
  vij[0] = vj[0] - vi[0];
  vij[1] = vj[1] - vi[1];
  vij[2] = vj[2] - vi[2];

  iREAL f[] = {0.0, 0.0, 0.0}, friction[] = {0.0, 0.0, 0.0}, forc;

  const int manifoldCount = conpnt.manifoldCount > 0 ? conpnt.manifoldCount : 1;
  if(isSphere)
  {
    delta::contact::forces::springSphere(conpnt.normal, conpnt.depth, vij, massA, massB, f, forc, manifoldCount);
    #ifdef CONTACTSTATS
    std::cout << "id=" << std::fixed << std::setprecision(10) << 0.0 << ", SDAMPER=" << std::fixed << std::setprecision(10) << params().dashpot << ", SSPRING=" << std::fixed << std::setprecision(10) << params().spring << std::endl
              << "vij[0]=" << std::fixed << std::setprecision(10) << vij[0] << ", vij[1]=" << std::fixed << std::setprecision(10) << vij[1] << ", vij[2]" << std::fixed << std::setprecision(10) << vij[2] << std::endl
              << "vij*normal=" << std::fixed << std::setprecision(10) << (vij[0]*conpnt.normal[0]) + (vij[1]*conpnt.normal[1]) + (vij[2]*conpnt.normal[2]) << ", depth=" << std::fixed << std::setprecision(10) << conpnt.depth << ", spring*depth=" << std::fixed << std::setprecision(10) << params().spring*conpnt.depth << std::endl
              << "totalforce=" << std::fixed << std::setprecision(10) << forc;
    #endif
  } else {
    #ifdef CONTACTSTATS
    std::cout << "id=" << std::fixed << std::setprecision(10) << 0.0 << ", DAMPER=" << std::fixed << std::setprecision(10) << params().dashpot << ", SPRING=" << std::fixed << std::setprecision(10) << params().spring << std::endl
              << "vij[0]=" << std::fixed << std::setprecision(10) << vij[0] << ", vij[1]=" << std::fixed << std::setprecision(10) << vij[1] << ", vij[2]" << std::fixed << std::setprecision(10) << vij[2] << std::endl
              << "vij*normal=" << std::fixed << std::setprecision(10) << (vij[0]*conpnt.normal[0]) + (vij[1]*conpnt.normal[1]) + (vij[2]*conpnt.normal[2]) << ", depth=" << std::fixed << std::setprecision(10) << conpnt.depth << ", spring*depth=" << std::fixed << std::setprecision(10) << params().spring*conpnt.depth << std::endl
              << "totalforce=" << std::fixed << std::setprecision(10) << forc;
    #endif
    delta::contact::forces::spring(conpnt.normal,conpnt.x, conpnt.depth, vij,
                                positionASpatial, positionBSpatial,
                                positionAReferential, positionBReferential, massA, massB,
                                rotationA, rotationB, inverseA, inverseB, f, forc, manifoldCount);
  }
  iREAL vAB[3] = {vi[0] - vj[0], vi[1] - vj[1], vi[2] - vj[2]};
  if(conpnt.friction)
  {
    if(!persistentFrictionForce(conpnt, forc, friction))
      delta::contact::forces::friction(conpnt.normal, vAB, forc, friction, materialA, materialB, isSphere);
  }

  //accumulate force
  force[0] += f[0] + friction[0];
  force[1] += f[1] + friction[1];
  force[2] += f[2] + friction[2];

  frict[0] = friction[0];
  frict[1] = friction[1];
  frict[2] = friction[2];

  iREAL arm[3];
  //contact-position = arm
  arm[0] = conpnt.x[0]-positionASpatial[0];
  arm[1] = conpnt.x[1]-positionASpatial[1];
  arm[2] = conpnt.x[2]-positionASpatial[2];

  //cross product accumulate torque; friction acts at the same arm as normal
  torque[0] += arm[1]*(f[2]+friction[2]) - arm[2]*(f[1]+friction[1]);
  torque[1] += arm[2]*(f[0]+friction[0]) - arm[0]*(f[2]+friction[2]);
  torque[2] += arm[0]*(f[1]+friction[1]) - arm[1]*(f[0]+friction[0]);

  if(isSphere)
  {
    const iREAL muRoll = params().rollingFriction;
    if(muRoll > 0.0 && forc > 0.0)
    {
      const iREAL wRel[3] = {angularA[0] - angularB[0],
                             angularA[1] - angularB[1],
                             angularA[2] - angularB[2]};
      const iREAL w = std::sqrt(wRel[0]*wRel[0] + wRel[1]*wRel[1] +
                                wRel[2]*wRel[2]);
      if(w > 1e-30)
      {
        const iREAL radius = std::sqrt(arm[0]*arm[0] + arm[1]*arm[1] +
                                       arm[2]*arm[2]);
        const iREAL tauRoll = muRoll * radius * forc;
        torque[0] -= (wRel[0]/w) * tauRoll;
        torque[1] -= (wRel[1]/w) * tauRoll;
        torque[2] -= (wRel[2]/w) * tauRoll;
      }
    }
  }
}
