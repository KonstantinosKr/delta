/*
 * apps/dem2d — entry point for the 2D solver.
 *
 * Counterpart of apps/dem3d. Fills a box with circles and triangles, drops them
 * under gravity and writes VTU frames through the shared FrameStaging writer, so
 * the output convention matches the 3D path.
 *
 * The engine has no scenario-file format of its own, so the scene is a flag
 * set. Everything has a default that runs.
 */

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <vector>

#include "core/ContactParams.h"
#include "dim2/Dem2D.h"
#include "dim2/Dem2DWrite.h"

using namespace delta::dem2d;

namespace {

bool hasLeadingSpace(const char* raw)
{
  return raw[0] == ' ' || raw[0] == '\t' || raw[0] == '\n' || raw[0] == '\r';
}

bool parseLongStrict(const char* raw, long long& out)
{
  if (raw == nullptr || *raw == '\0' || hasLeadingSpace(raw)) return false;
  errno = 0;
  char* end = nullptr;
  const long long value = std::strtoll(raw, &end, 10);
  if (end == raw || *end != '\0' || errno == ERANGE) return false;
  out = value;
  return true;
}

bool parseIntStrict(const char* raw, int& out)
{
  long long value = 0;
  if (!parseLongStrict(raw, value)) return false;
  if (value < static_cast<long long>(std::numeric_limits<int>::min()) ||
      value > static_cast<long long>(std::numeric_limits<int>::max()))
    return false;
  out = static_cast<int>(value);
  return true;
}

bool parseUnsignedStrict(const char* raw, unsigned& out)
{
  if (raw == nullptr || *raw == '\0' || hasLeadingSpace(raw) || raw[0] == '-')
    return false;
  errno = 0;
  char* end = nullptr;
  const unsigned long long value = std::strtoull(raw, &end, 10);
  if (end == raw || *end != '\0' || errno == ERANGE) return false;
  if (value > std::numeric_limits<unsigned>::max()) return false;
  out = static_cast<unsigned>(value);
  return true;
}

bool parseDoubleStrict(const char* raw, double& out)
{
  if (raw == nullptr || *raw == '\0' || hasLeadingSpace(raw)) return false;
  errno = 0;
  char* end = nullptr;
  const double value = std::strtod(raw, &end);
  if (end == raw || *end != '\0' || errno == ERANGE || !std::isfinite(value))
    return false;
  out = value;
  return true;
}

bool isDirectoryPath(const std::string& path)
{
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void mkdirRecursive(const std::string& path)
{
  if (path.empty() || path == "." || path == "/") return;
  std::string dir = path;
  while (dir.size() > 1 && dir[dir.size() - 1] == '/') dir.erase(dir.size() - 1);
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
      if (!isDirectoryPath(current))
      {
        if (::mkdir(current.c_str(), 0777) != 0 && !isDirectoryPath(current))
          throw std::runtime_error("cannot create directory '" + current + "'");
      }
    }
    if (next == std::string::npos) break;
    i = next + 1;
  }
}

struct Options
{
  int    steps      = 3000;
  int    bodies     = 60;
  int    saveEvery  = 25;      /* 0 disables frames */
  double dt         = 1e-3;
  double domain     = 10.0;    /* square box [0,domain]^2, open at the top */
  std::string out   = "dem2d_out";
  unsigned seed     = 12345;
  delta::core::ContactParams contact;
};

void usage()
{
  std::printf(
    "usage: dem2d [options]\n"
    "  --steps N        integration steps          (default 3000)\n"
    "  --bodies N       number of moving bodies    (default 60)\n"
    "  --dt S           step size                  (default 1e-3)\n"
    "  --domain S       box side, open at the top  (default 10)\n"
    "  --out DIR        VTU output directory       (default dem2d_out)\n"
    "  --save-every N   frames written every N steps, 0 = none  (default 25)\n"
    "  --seed N         placement seed             (default 12345)\n"
    "  --spring S       normal stiffness           (default %.3g)\n"
    "  --dashpot S      damping ratio              (default %.3g)\n"
    "  --friction S     Coulomb coefficient        (default %.3g)\n",
    Options{}.contact.spring, Options{}.contact.dashpot, Options{}.contact.friction);
}

/* Two triangles per rectangle, both static: floor, left wall, right wall. */
void addWall(std::vector<Particle2D>& ps, double x0, double y0,
             double x1, double y1, int baseId)
{
  const std::array<Vec2, 3> t0 = { Vec2(x0, y0), Vec2(x1, y0), Vec2(x1, y1) };
  const std::array<Vec2, 3> t1 = { Vec2(x0, y0), Vec2(x1, y1), Vec2(x0, y1) };
  Particle2D a = makeTriangle(baseId,     t0, 1000.0, 0.0);
  Particle2D b = makeTriangle(baseId + 1, t1, 1000.0, 0.0);
  makeStatic(a);
  makeStatic(b);
  ps.push_back(a);
  ps.push_back(b);
}

bool finiteState(const std::vector<Particle2D>& ps, int& badId, const char*& field)
{
  for (size_t i = 0; i < ps.size(); ++i) {
    const Particle2D& p = ps[i];
    if (!std::isfinite(p.position.x) || !std::isfinite(p.position.y)) { badId = p.id; field = "position"; return false; }
    if (!std::isfinite(p.velocity.x) || !std::isfinite(p.velocity.y)) { badId = p.id; field = "velocity"; return false; }
    if (!std::isfinite(p.angle))                                      { badId = p.id; field = "angle";    return false; }
    if (!std::isfinite(p.angularVelocity))                            { badId = p.id; field = "angularVelocity"; return false; }
  }
  badId = -1;
  field = "";
  return true;
}

}  // namespace

int runDem2d(int argc, const char** argv)
{
  Options opt;

  for (int a = 1; a < argc; ++a) {
    const std::string flag = argv[a];
    const char* value = (a + 1 < argc) ? argv[a + 1] : nullptr;

    if (flag == "-h" || flag == "--help") { usage(); return 0; }

    /* Every flag below takes a value. */
    if (!value) { std::fprintf(stderr, "%s needs a value\n", flag.c_str()); return 2; }

    if (flag == "--steps") {
      if (!parseIntStrict(value, opt.steps) || opt.steps < 0) {
        std::fprintf(stderr, "--steps must be a non-negative integer (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--bodies") {
      if (!parseIntStrict(value, opt.bodies) || opt.bodies < 0) {
        std::fprintf(stderr, "--bodies must be a non-negative integer (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--save-every") {
      if (!parseIntStrict(value, opt.saveEvery) || opt.saveEvery < 0) {
        std::fprintf(stderr, "--save-every must be a non-negative integer (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--dt") {
      if (!parseDoubleStrict(value, opt.dt) || !(opt.dt > 0.0)) {
        std::fprintf(stderr, "--dt must be a positive finite number (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--domain") {
      if (!parseDoubleStrict(value, opt.domain) || !(opt.domain > 0.0)) {
        std::fprintf(stderr, "--domain must be a positive finite number (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--out") {
      if (value[0] == '\0') { std::fprintf(stderr, "--out requires a non-empty path\n"); return 2; }
      opt.out = value;
    } else if (flag == "--seed") {
      if (!parseUnsignedStrict(value, opt.seed)) {
        std::fprintf(stderr, "--seed must be a non-negative integer (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--spring") {
      if (!parseDoubleStrict(value, opt.contact.spring) || !(opt.contact.spring > 0.0)) {
        std::fprintf(stderr, "--spring must be a positive finite number (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--dashpot") {
      if (!parseDoubleStrict(value, opt.contact.dashpot) || opt.contact.dashpot < 0.0) {
        std::fprintf(stderr, "--dashpot must be a non-negative finite number (got '%s')\n", value);
        return 2;
      }
    } else if (flag == "--friction") {
      if (!parseDoubleStrict(value, opt.contact.friction) || opt.contact.friction < 0.0) {
        std::fprintf(stderr, "--friction must be a non-negative finite number (got '%s')\n", value);
        return 2;
      }
    } else {
      std::fprintf(stderr, "unknown flag %s\n", flag.c_str());
      usage();
      return 2;
    }
    ++a;   /* consumed the value */
  }

  if (opt.steps < 0 || opt.bodies < 0 || !(opt.dt > 0.0) || !(opt.domain > 0.0)) {
    std::fprintf(stderr, "steps, bodies must be >= 0 and dt, domain > 0\n");
    return 2;
  }

  const double D = opt.domain;
  std::vector<Particle2D> ps;
  addWall(ps, -1.0, -1.0,  D + 1.0, 0.0,   0);   /* floor      */
  addWall(ps, -1.0, -1.0,  0.0,     D + 1.0, 10); /* left wall  */
  addWall(ps,  D,   -1.0,  D + 1.0, D + 1.0, 20); /* right wall */

  /* Bodies start inside the box. The top is open, so a body placed above D
   * would free-fall from outside and pass through the floor without ever
   * touching a wall from the inside. */
  std::mt19937 rng(opt.seed);
  std::uniform_real_distribution<double> xy(1.0, D - 1.0);
  std::uniform_real_distribution<double> siz(0.15, 0.35);

  for (int i = 0; i < opt.bodies; ++i) {
    const double size = siz(rng);
    const Vec2   c(xy(rng), xy(rng));

    if (i % 2 == 0) {
      ps.push_back(makeCircle(100 + i, c, size, 1000.0, (iREAL)opt.contact.friction));
    } else {
      const std::array<Vec2, 3> v = { c + Vec2(-size, -size),
                                      c + Vec2(size, -size),
                                      c + Vec2(0.0, size) };
      ps.push_back(makeTriangle(100 + i, v, 1000.0, (iREAL)opt.contact.friction));
    }
  }

  Engine2D engine(ps);
  engine.params().stiffness    = opt.contact.spring;
  engine.params().dampingRatio = opt.contact.dashpot;

  std::printf("dem2d: bodies=%d (moving %d) domain=%.3g steps=%d dt=%.3g seed=%u\n",
              (int)ps.size(), opt.bodies, D, opt.steps, opt.dt, opt.seed);

  /* Create the output directory recursively so --out works for a path that
   * does not exist yet (including nested paths). */
  mkdirRecursive(opt.out);

  int frame = 0;
  if (opt.saveEvery > 0) {
    writeDem2DToVTK(opt.out + "/", frame++, engine.particles());
  }

  for (int s = 0; s < opt.steps; ++s) {
    engine.step((iREAL)opt.dt);

    int badId = -1;
    const char* field = "";
    if (!finiteState(engine.particles(), badId, field)) {
      std::fprintf(stderr, "error: step %d: non-finite %s on body %d\n", s, field, badId);
      return 1;
    }

    if (opt.saveEvery > 0 && (s + 1) % opt.saveEvery == 0) {
      writeDem2DToVTK(opt.out + "/", frame++, engine.particles());
    }
  }

  /* One summary line, matching what dem3d reports per step. */
  iREAL maxSpeed = 0.0;
  int   settled  = 0;
  for (size_t i = 0; i < engine.particles().size(); ++i) {
    const Particle2D& p = engine.particles()[i];
    if (p.isObstacle) continue;
    const iREAL v = length(p.velocity);
    if (v > maxSpeed) maxSpeed = v;
    if (v < 0.5) ++settled;
  }

  std::printf("contacts=%d settled=%d/%d max|v|=%g frames=%d out=%s\n",
              (int)engine.contacts().size(), settled, opt.bodies,
              maxSpeed, frame, opt.out.c_str());
  return 0;
}

int main(int argc, const char** argv)
{
  try {
    return runDem2d(argc, argv);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  } catch (...) {
    std::fprintf(stderr, "error: unknown exception\n");
    return 1;
  }
}
