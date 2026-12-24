/* Run the granulate scenarios for one broadphase grid with the hybrid
 * triangle solver, and dump per-frame CSVs for tools/scenarios/render_scenarios.py.
 *
 * Usage:
 *   granulate_scenarios --scenario <floor100|hopper100|hopper1|floor1|diagonal2|hopper_sph10000|hopper_gran1000|s_pipe>
 *                       --grid <nogrid|regular|adaptive|reluctant>
 *                       --out <dir> [--steps N] [--frame-every N]
 */
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>
#include <sys/stat.h>

#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/backends/amrex/GridHierarchy.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/geometry/hull/granulate.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

using delta::world::structure::Object;
typedef delta::geometry::mesh::Mesh Mesh;

namespace {

const iREAL kEps = 0.002;
const int kMeshDensity = 8;
iREAL gGranulateInverseScale = 1.0;  /* optional rotation damping override */
const unsigned kShapeSeed = 449u;  /* compact 8-point hull (10 triangles) */

struct Shapes {
  std::vector<Mesh*> meshes;
  ~Shapes() { for (Mesh* m : meshes) delete m; }
};

void addTri(std::vector<iREAL>& x, std::vector<iREAL>& y, std::vector<iREAL>& z,
            const iREAL a[3], const iREAL b[3], const iREAL c[3]) {
  x.push_back(a[0]); y.push_back(a[1]); z.push_back(a[2]);
  x.push_back(b[0]); y.push_back(b[1]); z.push_back(b[2]);
  x.push_back(c[0]); y.push_back(c[1]); z.push_back(c[2]);
}
void addQuad(std::vector<iREAL>& x, std::vector<iREAL>& y, std::vector<iREAL>& z,
             const iREAL a[3], const iREAL b[3], const iREAL c[3], const iREAL d[3]) {
  addTri(x, y, z, a, b, c);
  addTri(x, y, z, a, c, d);
}

Mesh* triMesh(const std::vector<iREAL>& x, const std::vector<iREAL>& y,
              const std::vector<iREAL>& z, Shapes& keep) {
  std::vector<iREAL> cx = x, cy = y, cz = z;
  Mesh* m = new Mesh(cx, cy, cz);
  keep.meshes.push_back(m);
  return m;
}

Object makeGranulate(Shapes& keep, int id, iREAL radius,
                     std::array<iREAL, 3> centre, unsigned seed,
                     delta::geometry::material::MaterialType material =
                         delta::geometry::material::MaterialType::WOOD) {
  (void)seed;
  /* One compact shape for all grains (same size); deterministic per-id
   * rotation gives varied orientations without degenerate hulls whose tiny
   * inertia would blow up under torque. */
  iREAL origin[3] = {0.0, 0.0, 0.0};
  Mesh* m = delta::geometry::primitive::granulate::generateParticle(
      origin, 2.0 * radius, kMeshDensity, kShapeSeed);
  m->rotateX(0.37 * id + 0.41);
  m->rotateY(0.91 * id + 0.13);
  m->rotateZ(1.73 * id + 0.57);
  keep.meshes.push_back(m);
  Object o("granulate", id, m, centre, material,
           false, true, true, kEps,
           {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  if (gGranulateInverseScale != 1.0) {
    std::array<iREAL, 9> inv = o.getInverse();
    for (int k = 0; k < 9; ++k) inv[k] *= gGranulateInverseScale;
    o.setInverse(inv.data());
  }
  return o;
}

Object makeSphere(int id, iREAL radius, std::array<iREAL, 3> centre) {
  Object o("sphere", radius, id, centre,
           delta::geometry::material::MaterialType::WOOD,
           false, true, true, kEps,
           {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
  const iREAL density = 20000.0;
  o.setMass(density * (4.0 / 3.0) * 3.14159265358979323846 *
            radius * radius * radius);
  return o;
}

/* Flat rectangular floor at y=0, normal +y (same winding as hopper_fall_test). */
Object makeFloor(Shapes& keep, iREAL half, iREAL y) {
  std::vector<iREAL> x, yv, z;
  const iREAL a[3] = {-half, y, -half}, b[3] = {half, y, -half};
  const iREAL c[3] = {half, y, half}, d[3] = {-half, y, half};
  addQuad(x, yv, z, d, c, b, a);   /* normal +y, into the container */
  Mesh* m = triMesh(x, yv, z, keep);
  return Object("floor", 0, m, {{0.0, 0.0, 0.0}},
                delta::geometry::material::MaterialType::WOOD,
                true, true, true, kEps, {{0, 0, 0}}, {{0, 0, 0}});
}

/* S-shaped rectangular pipe: four vertical walls swept along
 * x(y) = amplitude * sin(2*pi*t) from topY down to bottomY, open at both ends;
 * the funnel feeds its top and grains exit the bottom onto the floor. */
Object makeSPipe(Shapes& keep, iREAL topY, iREAL bottomY,
                 iREAL halfX, iREAL halfZ, iREAL amplitude,
                 int segments, int id = 2) {
  std::vector<iREAL> x, yv, z;
  const iREAL pi = 3.14159265358979323846;
  std::vector<iREAL> cx(segments + 1), yy(segments + 1);
  for (int i = 0; i <= segments; ++i) {
    const iREAL t = (iREAL)i / (iREAL)segments;
    cx[i] = amplitude * std::sin(2.0 * pi * t);
    yy[i] = topY + (bottomY - topY) * t;
  }
  for (int i = 0; i < segments; ++i) {
    const iREAL xi = cx[i], xj = cx[i + 1];
    const iREAL yi = yy[i], yj = yy[i + 1];
    {
      const iREAL a[3] = {xi - halfX, yi, -halfZ};
      const iREAL b[3] = {xi - halfX, yi, +halfZ};
      const iREAL c[3] = {xj - halfX, yj, +halfZ};
      const iREAL d[3] = {xj - halfX, yj, -halfZ};
      addQuad(x, yv, z, a, b, c, d);
    }
    {
      const iREAL a[3] = {xi + halfX, yi, +halfZ};
      const iREAL b[3] = {xi + halfX, yi, -halfZ};
      const iREAL c[3] = {xj + halfX, yj, -halfZ};
      const iREAL d[3] = {xj + halfX, yj, +halfZ};
      addQuad(x, yv, z, a, b, c, d);
    }
    {
      const iREAL a[3] = {xi + halfX, yi, -halfZ};
      const iREAL b[3] = {xi - halfX, yi, -halfZ};
      const iREAL c[3] = {xj - halfX, yj, -halfZ};
      const iREAL d[3] = {xj + halfX, yj, -halfZ};
      addQuad(x, yv, z, a, b, c, d);
    }
    {
      const iREAL a[3] = {xi - halfX, yi, +halfZ};
      const iREAL b[3] = {xi + halfX, yi, +halfZ};
      const iREAL c[3] = {xj + halfX, yj, +halfZ};
      const iREAL d[3] = {xj - halfX, yj, +halfZ};
      addQuad(x, yv, z, a, b, c, d);
    }
  }
  Mesh* m = triMesh(x, yv, z, keep);
  return Object("s_pipe", id, m, {{0.0, 0.5 * (topY + bottomY), 0.0}},
                delta::geometry::material::MaterialType::WOOD,
                true, true, true, kEps, {{0, 0, 0}}, {{0, 0, 0}});
}

/* Open funnel: four slanted walls, no floor (so grains pass through the throat
 * and then land on the separate flat floor). Winding faces into the funnel. */
Object makeHopper(Shapes& keep, iREAL topY, iREAL bottomY,
                  iREAL halfAtTop, iREAL halfAtBottom, iREAL depth,
                  iREAL bottomDepth, int id = 1) {
  std::vector<iREAL> x, yv, z;
  const iREAL tl = -halfAtTop, tr = halfAtTop;
  const iREAL bl = -halfAtBottom, br = halfAtBottom;
  const iREAL zt0 = -depth, zt1 = depth;
  const iREAL zb0 = -bottomDepth, zb1 = bottomDepth;
  {
    const iREAL a[3] = {tl, topY, zt0}, b[3] = {tl, topY, zt1};
    const iREAL c[3] = {bl, bottomY, zb1}, d[3] = {bl, bottomY, zb0};
    addQuad(x, yv, z, a, b, c, d);
  }
  {
    const iREAL a[3] = {tr, topY, zt0}, b[3] = {tr, topY, zt1};
    const iREAL c[3] = {br, bottomY, zb1}, d[3] = {br, bottomY, zb0};
    addQuad(x, yv, z, d, c, b, a);
  }
  {
    const iREAL a[3] = {tl, topY, zt0}, b[3] = {tr, topY, zt0};
    const iREAL c[3] = {br, bottomY, zb0}, d[3] = {bl, bottomY, zb0};
    addQuad(x, yv, z, d, c, b, a);
  }
  {
    const iREAL a[3] = {tl, topY, zt1}, b[3] = {tr, topY, zt1};
    const iREAL c[3] = {br, bottomY, zb1}, d[3] = {bl, bottomY, zb1};
    addQuad(x, yv, z, a, b, c, d);
  }
  Mesh* m = triMesh(x, yv, z, keep);
  return Object("hopper", id, m, {{0.0, 0.5 * (topY + bottomY), 0.0}},
                delta::geometry::material::MaterialType::WOOD,
                true, true, true, kEps, {{0, 0, 0}}, {{0, 0, 0}});
}

void mkdirp(const std::string& path) {
  std::string cmd = "mkdir -p '" + path + "'";
  if (std::system(cmd.c_str()) != 0) {
    std::fprintf(stderr, "cannot create %s\n", path.c_str());
    std::exit(1);
  }
}

void writeWalls(const std::string& path,
                std::vector<delta::core::data::ParticleRecord>& recs) {
  std::FILE* f = std::fopen(path.c_str(), "w");
  if (!f) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); std::exit(1); }
  std::fprintf(f, "x,y,z\n");
  for (std::size_t p = 0; p < recs.size(); ++p) {
    if (!recs[p].getIsObstacle() || !recs[p].getIsMesh()) continue;
    const int nv = recs[p].getNumberOfTriangles() * 3;
    for (int i = 0; i < nv; ++i)
      std::fprintf(f, "%.8g,%.8g,%.8g\n",
                   recs[p]._xCoordinates[i], recs[p]._yCoordinates[i],
                   recs[p]._zCoordinates[i]);
  }
  std::fclose(f);
}

void writeShapes(const std::string& path,
                 std::vector<delta::core::data::ParticleRecord>& recs) {
  std::FILE* f = std::fopen(path.c_str(), "w");
  if (!f) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); std::exit(1); }
  std::fprintf(f, "id,vi,x,y,z\n");
  for (std::size_t p = 0; p < recs.size(); ++p) {
    if (recs[p].getIsObstacle() || !recs[p].getIsMesh()) continue;
    const int id = recs[p].getGlobalParticleID();
    const int nv = recs[p].getNumberOfTriangles() * 3;
    const std::array<iREAL, 3>& com = recs[p]._refCentreOfMass;
    for (int i = 0; i < nv; ++i)
      std::fprintf(f, "%d,%d,%.8g,%.8g,%.8g\n", id, i,
                   recs[p]._refxCoordinates[i] - com[0],
                   recs[p]._refyCoordinates[i] - com[1],
                   recs[p]._refzCoordinates[i] - com[2]);
  }
  std::fclose(f);
}

void writeSpheres(const std::string& path,
                  std::vector<delta::core::data::ParticleRecord>& recs) {
  std::FILE* f = std::fopen(path.c_str(), "w");
  if (!f) return;
  std::fprintf(f, "id,radius\n");
  for (std::size_t p = 0; p < recs.size(); ++p) {
    if (recs[p].getIsObstacle() || recs[p].getIsMesh()) continue;
    std::fprintf(f, "%d,%.8g\n", recs[p].getGlobalParticleID(), recs[p].getRad());
  }
  std::fclose(f);
}

void writeMeta(const std::string& path, const std::string& scenario,
               const std::string& grid, iREAL dt, iREAL spring,
               const std::array<iREAL, 6>& boundary, const std::string& title) {
  std::FILE* f = std::fopen(path.c_str(), "w");
  if (!f) return;
  std::fprintf(f, "scenario=%s\ngrid=%s\ntitle=%s\ndt=%.8g\nspring=%.8g\n",
               scenario.c_str(), grid.c_str(), title.c_str(), dt, spring);
  std::fprintf(f, "boundary=%.8g,%.8g,%.8g,%.8g,%.8g,%.8g\n",
               boundary[0], boundary[1], boundary[2],
               boundary[3], boundary[4], boundary[5]);
  std::fclose(f);
}

void writeFrame(std::FILE* f, int frame, iREAL time,
                std::vector<delta::core::data::ParticleRecord>& recs) {
  for (std::size_t p = 0; p < recs.size(); ++p) {
    if (recs[p].getIsObstacle()) continue;
    const int id = recs[p].getGlobalParticleID();
    const iREAL* c = recs[p]._centreOfMass.data();
    const iREAL* v = recs[p]._linearVelocity.data();
    const iREAL speed = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    const iREAL* o = recs[p]._orientation.data();
    std::fprintf(f, "%d,%.8g,%d,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.8g\n",
                 frame, time, id, c[0], c[1], c[2],
                 o[0], o[1], o[2], o[3], o[4], o[5], o[6], o[7], o[8], speed);
  }
}

bool allFinite(std::vector<delta::core::data::ParticleRecord>& recs, int& bad) {
  for (std::size_t p = 0; p < recs.size(); ++p) {
    if (recs[p].getIsObstacle()) continue;
    for (int d = 0; d < 6; ++d) {
      const iREAL val = d < 3 ? recs[p]._centreOfMass[d] : recs[p]._linearVelocity[d - 3];
      if (!std::isfinite(val)) { bad = (int)p; return false; }
    }
  }
  return true;
}

void writeGridFrame(std::FILE* gf, int frame, delta::core::Engine& engine) {
  if (!gf) return;
  engine.refreshGridHierarchy();
  const delta::core::parallel::GridHierarchy* h = engine.gridHierarchy();
  if (!h) return;
  const std::vector<delta::core::parallel::GridHierarchy::OccupiedCell> cells =
      h->occupiedCells();
  for (std::size_t i = 0; i < cells.size(); ++i) {
    std::fprintf(gf, "%d,%d,%.8g,%.8g,%.8g,%.8g\n", frame, cells[i].level,
                 cells[i].center[0], cells[i].center[1], cells[i].center[2],
                 cells[i].edge);
  }
}

inline double nowSec()
{
  return std::chrono::duration<double>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

void usage(const char* prog) {
  std::fprintf(stderr,
      "usage: %s --scenario <floor100|hopper100|hopper1|floor1|diagonal2|hopper_sph10000|hopper_gran1000|s_pipe|s_pipe_sph10000|s_pipe_10000>\n"
      "       --grid <adaptive|reluctant|nogrid|regular> --out <dir>\n"
      "       [--collision-model sphere|convex|hybrid] [--steps N] [--frame-every N]\n"
      "       [--dt S] [--spring K] [--friction MU] [--no-dump]\n", prog);
}

}  // namespace

int main(int argc, char** argv) {
  std::string scenario, grid = "adaptive", out = "output/scenarios";
  std::string collisionModel = "hybrid";
  int steps = -1, frameEvery = -1;
  bool noDump = false;
  iREAL dt = 2e-5;
  iREAL spring = 1e4;
  iREAL friction = 0.5;
  bool dtSet = false, springSet = false;
  for (int a = 1; a < argc; ++a) {
    const std::string flag = argv[a];
    if (flag == "--no-dump") { noDump = true; continue; }
    if (a + 1 >= argc) { usage(argv[0]); return 2; }
    const std::string val = argv[++a];
    if (flag == "--scenario") scenario = val;
    else if (flag == "--grid") grid = val;
    else if (flag == "--out") out = val;
    else if (flag == "--collision-model") collisionModel = val;
    else if (flag == "--steps") steps = std::atoi(val.c_str());
    else if (flag == "--frame-every") frameEvery = std::atoi(val.c_str());
    else if (flag == "--dt") { dt = std::atof(val.c_str()); dtSet = true; }
    else if (flag == "--spring") { spring = std::atof(val.c_str()); springSet = true; }
    else if (flag == "--friction") friction = std::atof(val.c_str());
    else { usage(argv[0]); return 2; }
  }
  if (scenario != "floor100" && scenario != "hopper100" &&
      scenario != "floor1" && scenario != "hopper1" && scenario != "diagonal2" &&
      scenario != "hopper_sph10000" && scenario != "hopper_gran1000" &&
      scenario != "s_pipe" && scenario != "s_pipe_10000" &&
      scenario != "s_pipe_sph10000") {
    usage(argv[0]); return 2;
  }
  if (grid != "nogrid" && grid != "regular" &&
      grid != "adaptive" && grid != "reluctant") { usage(argv[0]); return 2; }
  delta::core::data::Meta::CollisionModel modelScheme =
      delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs;
  if (collisionModel == "sphere") {
    modelScheme = delta::core::data::Meta::CollisionModel::Sphere;
  } else if (collisionModel == "convex") {
    modelScheme = delta::core::data::Meta::CollisionModel::Convex;
  } else if (collisionModel == "hybrid") {
    modelScheme = delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs;
  } else {
    std::fprintf(stderr, "unknown --collision-model '%s' (sphere|convex|hybrid)\n",
                 collisionModel.c_str());
    usage(argv[0]);
    return 2;
  }

  /* Per-scenario physics defaults that remain stable over the full run. */
  if (scenario == "hopper_sph10000") {
    if (!dtSet) dt = 2e-4;
    if (steps < 0) steps = 3600;
  } else if (scenario == "hopper_gran1000") {
    if (!dtSet) dt = 1e-4;
    if (!springSet) spring = 2e3;
    if (steps < 0) steps = 6000;
  } else if (scenario == "s_pipe") {
    if (!dtSet) dt = 5e-5;
    if (!springSet) spring = 2e3;
    if (steps < 0) steps = 24000;
  } else if (scenario == "s_pipe_sph10000") {
    if (!dtSet) dt = 1e-4;
    if (steps < 0) steps = 6000;
  } else if (scenario == "s_pipe_10000") {
    if (!dtSet) dt = 1e-4;
    if (!springSet) spring = 2e3;
    if (steps < 0) steps = 6000;
  }

  const double tSetup0 = nowSec();
  delta::core::ContactParams cp;
  cp.spring = spring;
  cp.dashpot = 0.5;
  cp.friction = (scenario == "diagonal2") ? 0.0 : friction;
  delta::contact::forces::setParams(cp);

  Shapes shapes;
  std::vector<Object> bodies;
  std::array<iREAL, 6> boundary = {{-0.6, -0.5, -0.6, 0.6, 1.5, 0.6}};
  std::array<iREAL, 3> gravity = {{0.0, -9.81, 0.0}};
  std::string title;

  const iREAL radius = 0.02;
  auto addLattice = [&](int nx, int ny, int nz, iREAL spacing, iREAL baseY,
                        unsigned seedBase, iREAL rad, int idBase = 1) {
    int id = idBase;
    const iREAL baseX = -0.5 * (nx - 1) * spacing;
    const iREAL baseZ = -0.5 * (nz - 1) * spacing;
    for (int ix = 0; ix < nx; ++ix)
      for (int iz = 0; iz < nz; ++iz)
        for (int iy = 0; iy < ny; ++iy) {
          const std::array<iREAL, 3> c = {{
              baseX + ix * spacing, baseY + iy * spacing, baseZ + iz * spacing}};
          bodies.push_back(makeGranulate(shapes, id, rad, c, seedBase + (unsigned)id));
          ++id;
        }
  };

  if (scenario == "floor100") {
    bodies.push_back(makeFloor(shapes, 0.5, 0.0));
    addLattice(5, 4, 5, 0.048, 0.03, 1000u, radius);
    boundary = {{-0.6, -0.5, -0.6, 0.6, 1.5, 0.6}};
    if (steps < 0) steps = 20000;
    title = "100 same-size granulates falling on a flat floor";
  } else if (scenario == "hopper100") {
    const iREAL topY = 0.50, bottomY = 0.28;   /* hopper lifted above floor */
    bodies.push_back(makeFloor(shapes, 0.32, 0.0));
    bodies.push_back(makeHopper(shapes, topY, bottomY, 0.14, 0.115, 0.13, 0.13));
    addLattice(5, 4, 5, 0.044, topY + 0.04, 2000u, 0.018, 100);
    boundary = {{-0.30, 0.0, -0.30, 0.30, 1.5, 0.30}};
    if (steps < 0) steps = 22000;
    title = "100 same-size granulates passing through a lifted hopper onto a flat floor";
  } else if (scenario == "floor1") {
    bodies.push_back(makeFloor(shapes, 0.12, 0.0));
    bodies.push_back(makeGranulate(shapes, 1, radius, {{0.0, 0.18, 0.0}}, 3001u));
    boundary = {{-0.15, -0.2, -0.15, 0.15, 1.0, 0.15}};
    if (steps < 0) steps = 20000;
    title = "single granulate falling on a flat floor";
  } else if (scenario == "hopper1") {
    const iREAL topY = 0.42, bottomY = 0.28;   /* hopper lifted above floor */
    bodies.push_back(makeFloor(shapes, 0.07, 0.0));
    bodies.push_back(makeHopper(shapes, topY, bottomY, 0.05, 0.035, 0.05, 0.05));
    bodies.push_back(makeGranulate(shapes, 1, radius, {{0.0, topY + 0.04, 0.0}}, 4001u));
    boundary = {{-0.1, 0.0, -0.1, 0.1, 1.0, 0.1}};
    if (steps < 0) steps = 20000;
    title = "single granulate passing through a hopper onto a flat floor";
  } else if (scenario == "hopper_sph10000") {
    const iREAL topY = 0.50, bottomY = 0.28;
    bodies.push_back(makeFloor(shapes, 0.32, 0.0));
    bodies.push_back(makeHopper(shapes, topY, bottomY, 0.19, 0.13, 0.175, 0.135));
    bodies.push_back(makeHopper(shapes, topY, bottomY, 0.21, 0.15, 0.195, 0.155, 2));
    /* 10000 analytic spheres in a 20 x 25 x 20 lattice (r=0.006); spacing
     * 0.017 clears the 2r + 2*eps contact margin (0.016). */
    const iREAL srad = 0.006, sspacing = 0.017;
    const int nx = 20, ny = 25, nz = 20;
    const iREAL bx = -0.5 * (nx - 1) * sspacing;
    const iREAL bz = -0.5 * (nz - 1) * sspacing;
    const iREAL by = topY + 0.04;
    int sid = 5000;
    for (int ix = 0; ix < nx; ++ix)
      for (int iz = 0; iz < nz; ++iz)
        for (int iy = 0; iy < ny; ++iy) {
          const std::array<iREAL, 3> c = {{
              bx + ix * sspacing, by + iy * sspacing, bz + iz * sspacing}};
          bodies.push_back(makeSphere(sid++, srad, c));
        }
    boundary = {{-0.30, 0.0, -0.30, 0.30, 1.5, 0.30}};
    title = "hopper: 10000 spheres";
  } else if (scenario == "hopper_gran1000") {
    const iREAL topY = 0.50, bottomY = 0.28;
    bodies.push_back(makeFloor(shapes, 0.32, 0.0));
    bodies.push_back(makeHopper(shapes, topY, bottomY, 0.22, 0.16, 0.21, 0.17));
    /* outer safety shell (offset 0.02) catches any thin-wall penetration */
    bodies.push_back(makeHopper(shapes, topY, bottomY, 0.24, 0.18, 0.23, 0.19, 2));
    addLattice(10, 10, 10, 0.041, topY + 0.04, 2000u, 0.018, 10000);
    boundary = {{-0.30, 0.0, -0.30, 0.30, 1.5, 0.30}};
    title = "hopper: 1000 granulates";
  } else if (scenario == "s_pipe") {
    const iREAL topY = 1.15, pipeTop = 0.95, pipeBottom = 0.24;
    bodies.push_back(makeFloor(shapes, 0.34, 0.0));
    bodies.push_back(makeHopper(shapes, topY, pipeTop, 0.22, 0.14, 0.17, 0.12));
    bodies.push_back(makeSPipe(shapes, pipeTop, pipeBottom, 0.14, 0.12, 0.10, 64, 2));
    addLattice(10, 10, 10, 0.032, topY + 0.04, 6000u, 0.012, 30000);
    boundary = {{-0.32, 0.0, -0.32, 0.32, 1.5, 0.32}};
    title = "1000 granulates through an S-shaped funnel/pipe onto a flat floor";
  } else if (scenario == "s_pipe_sph10000") {
    const iREAL topY = 0.80, pipeTop = 0.62, pipeBottom = 0.22;
    bodies.push_back(makeFloor(shapes, 0.80, 0.0));
    bodies.push_back(makeHopper(shapes, topY, pipeTop, 0.58, 0.42, 0.45, 0.33));
    bodies.push_back(makeSPipe(shapes, pipeTop, pipeBottom, 0.42, 0.33, 0.14, 64, 2));
    const int nx = 25, ny = 20, nz = 20;
    const iREAL srad = 0.012, spacing = 0.030, baseY = topY + 0.04;
    const iREAL bx = -0.5 * (nx - 1) * spacing;
    const iREAL bz = -0.5 * (nz - 1) * spacing;
    int id = 50000;
    for (int ix = 0; ix < nx; ++ix)
      for (int iz = 0; iz < nz; ++iz)
        for (int iy = 0; iy < ny; ++iy)
          bodies.push_back(makeSphere(id++, srad,
              {{bx + ix * spacing, baseY + iy * spacing, bz + iz * spacing}}));
    boundary = {{-0.75, 0.0, -0.75, 0.75, 1.85, 0.75}};
    title = "10000 spheres through an S-shaped funnel/pipe onto a flat floor";
  } else if (scenario == "s_pipe_10000") {
    const iREAL topY = 0.80, pipeTop = 0.62, pipeBottom = 0.22;
    bodies.push_back(makeFloor(shapes, 0.80, 0.0));
    bodies.push_back(makeHopper(shapes, topY, pipeTop, 0.58, 0.42, 0.45, 0.33));
    bodies.push_back(makeSPipe(shapes, pipeTop, pipeBottom, 0.42, 0.33, 0.14, 64, 2));
    addLattice(25, 20, 20, 0.045, topY + 0.04, 6000u, 0.020, 40000);
    boundary = {{-0.75, 0.0, -0.75, 0.75, 1.85, 0.75}};
    title = "10000 granulates through an S-shaped funnel/pipe onto a flat floor";
  } else { /* diagonal2 */
    /* Near-equal masses so the glancing collision sends both grains apart
     * (mesh-triangle contacts are dashpot-only, so zero friction keeps the
     * tangential separation instead of sticking). */
    const iREAL rSmall = 0.015, rBig = 0.04;
    const std::array<iREAL, 3> cSmall = {{0.15, 0.15, 0.15}};
    const std::array<iREAL, 3> cBig   = {{0.85, 0.85, 0.88}};
    Object small = makeGranulate(shapes, 1, rSmall, cSmall, 5001u);
    small.setLinearVelocity({{1.5, 1.5, 1.5}});
    Object big = makeGranulate(shapes, 2, rBig, cBig, 5002u,
                               delta::geometry::material::MaterialType::GRAPHITE);
    big.setLinearVelocity({{-1.5, -1.5, -1.5}});
    bodies.push_back(small);
    bodies.push_back(big);
    boundary = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
    gravity = {{0.0, 0.0, 0.0}};
    if (steps < 0) steps = 24000;
    title = "two granulates (small and big) colliding and moving apart diagonally";
  }
  if (frameEvery <= 0) {
    const bool hopperVideo = (scenario == "hopper100" || scenario == "hopper1" ||
                              scenario == "hopper_sph10000" || scenario == "hopper_gran1000" ||
                              scenario == "s_pipe" || scenario == "s_pipe_10000" ||
                              scenario == "s_pipe_sph10000");
    frameEvery = std::max(1, steps / (hopperVideo ? 496 : 120));
  }

  const double tSetup1 = nowSec();
  delta::core::data::Meta::Simulation meta;
  meta.plotScheme = delta::core::data::Meta::Plot::Never;
  meta.modelScheme = modelScheme;
  meta.overlapPreCheck = false;
  meta.dt = dt;
  meta.gravity = (gravity[0] != 0.0 || gravity[1] != 0.0 || gravity[2] != 0.0);
  meta.gravityVector = gravity;
  meta.maxPrescribedRefinement = -1.0;
  meta.resolveContacts = true;
  if (grid == "regular") meta.gridMode = delta::core::data::Meta::GridRegular;
  else if (grid == "adaptive") meta.gridMode = delta::core::data::Meta::GridAdaptive;
  else if (grid == "reluctant") meta.gridMode = delta::core::data::Meta::GridReluctant;
  else meta.gridMode = delta::core::data::Meta::GridNoGrid;

  const double tEngine0 = nowSec();
  delta::core::Engine engine(bodies, boundary, meta);
  const double tEngine1 = nowSec();
  std::vector<delta::core::data::ParticleRecord>& recs = engine.getParticleRecords();

  std::FILE* pf = nullptr;
  std::FILE* gf = nullptr;
  int frame = 0;
  if (!noDump) {
    mkdirp(out);
    writeWalls(out + "/walls.csv", recs);
    writeShapes(out + "/shapes.csv", recs);
    writeSpheres(out + "/spheres.csv", recs);
    writeMeta(out + "/meta.txt", scenario, grid, dt, spring, boundary, title);
    pf = std::fopen((out + "/particles.csv").c_str(), "w");
    if (!pf) { std::fprintf(stderr, "cannot write particles.csv\n"); return 1; }
    std::fprintf(pf, "frame,time,id,x,y,z,o0,o1,o2,o3,o4,o5,o6,o7,o8,speed\n");
    if (grid == "adaptive" || grid == "reluctant") {
      gf = std::fopen((out + "/grid.csv").c_str(), "w");
      if (!gf) { std::fprintf(stderr, "cannot write grid.csv\n"); return 1; }
      std::fprintf(gf, "frame,level,x,y,z,edge\n");
    }
    if (gf) engine.contactDetection();  /* build the frame-0 hierarchy only */
    writeFrame(pf, frame, 0.0, recs);
    writeGridFrame(gf, frame, engine);
  }
  const auto runStart = std::chrono::steady_clock::now();
  for (int step = 1; step <= steps; ++step) {
    engine.iterate();
    if (!noDump && (step % frameEvery == 0 || step == steps)) {
      int bad = -1;
      if (!allFinite(recs, bad)) {
        std::fprintf(stderr, "non-finite particle %d at frame step %d: c=(%.3g,%.3g,%.3g) v=(%.3g,%.3g,%.3g) w=(%.3g,%.3g,%.3g)\n", bad, step,
          recs[bad]._centreOfMass[0], recs[bad]._centreOfMass[1], recs[bad]._centreOfMass[2],
          recs[bad]._linearVelocity[0], recs[bad]._linearVelocity[1], recs[bad]._linearVelocity[2],
          recs[bad]._angularVelocity[0], recs[bad]._angularVelocity[1], recs[bad]._angularVelocity[2]);
        if (pf) std::fclose(pf);
        if (gf) std::fclose(gf);
        return 3;
      }
      ++frame;
      writeFrame(pf, frame, step * dt, recs);
      writeGridFrame(gf, frame, engine);
    }
    if (step % 1000 == 0 || step == steps) {
      int bad = -1;
      if (!allFinite(recs, bad)) {
        std::fprintf(stderr, "non-finite particle %d at step %d: c=(%.3g,%.3g,%.3g) v=(%.3g,%.3g,%.3g) w=(%.3g,%.3g,%.3g)\n", bad, step,
          recs[bad]._centreOfMass[0], recs[bad]._centreOfMass[1], recs[bad]._centreOfMass[2],
          recs[bad]._linearVelocity[0], recs[bad]._linearVelocity[1], recs[bad]._linearVelocity[2],
          recs[bad]._angularVelocity[0], recs[bad]._angularVelocity[1], recs[bad]._angularVelocity[2]);
        if (pf) std::fclose(pf);
        if (gf) std::fclose(gf);
        return 3;
      }
      const double sec = std::chrono::duration<double>(
          std::chrono::steady_clock::now() - runStart).count();
      std::printf("scenario=%s grid=%s step=%d/%d contacts=%zu elapsed=%.3fs ms_per_step=%.3f\n",
                  scenario.c_str(), grid.c_str(), step, steps,
                  engine.getContactPairs().size(), sec, 1000.0 * sec / step);
      std::fflush(stdout);
    }
  }
  const double totalSec = std::chrono::duration<double>(
      std::chrono::steady_clock::now() - runStart).count();
  if (pf) std::fclose(pf);
  if (gf) std::fclose(gf);
  std::printf("runtime: scenario=%s grid=%s particles=%zu steps=%d total=%.3fs ms_per_step=%.3f\n",
              scenario.c_str(), grid.c_str(), recs.size(), steps, totalSec,
              1000.0 * totalSec / (steps > 0 ? steps : 1));
  const delta::core::Engine::SectionTimes& st = engine.sectionTimes();
  std::printf("sections: scenario=%s grid=%s setup_s=%.6f engine_s=%.6f broadphase_s=%.6f narrowphase_s=%.6f forces_s=%.6f position_s=%.6f state_s=%.6f sim_total_s=%.6f\n",
              scenario.c_str(), grid.c_str(), tSetup1 - tSetup0, tEngine1 - tEngine0,
              st.broadphase, st.narrowphase, st.forces, st.position, st.state,
              totalSec);
  if (!noDump) std::printf("wrote %d frames to %s\n", frame + 1, out.c_str());
  return 0;
}
