/*
 * Scenario JSON v1 loader, .mbfcp converter and physical PVD timestep tests.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/io/json.hpp"
#include "core/io/scenario.h"
#include "core/io/FrameStaging.h"
#include "core/io/read.h"
#include "core/data/Structure.h"
#include "dim3/io/write.h"

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

namespace {

void writeFile(const std::string& path, const std::string& content)
{
  std::ofstream out(path.c_str());
  CHECK(out.is_open());
  out << content;
  out.close();
}

std::string slurp(const std::string& path)
{
  std::ifstream in(path.c_str());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void expectThrows(const std::string& jsonText, const std::string& expected,
                  const std::string& name)
{
  const std::string path = "scenario_io_tmp/" + name + ".json";
  writeFile(path, jsonText);
  bool threw = false;
  std::string message;
  try { (void)delta::core::io::loadScenarioJson(path); }
  catch (const std::exception& e) { threw = true; message = e.what(); }
  if (!threw)
  {
    std::fprintf(stderr, "FAIL %s: expected load failure\n", name.c_str());
    std::abort();
  }
  if (message.find(expected) == std::string::npos)
  {
    std::fprintf(stderr, "FAIL %s: message '%s' lacks '%s'\n",
                 name.c_str(), message.c_str(), expected.c_str());
    std::abort();
  }
}

std::string minimalScenario(const std::string& bodies)
{
  return std::string(
      "{\"version\":1,\"name\":\"min\","
      "\"solver\":{\"steps\":3},"
      "\"materials\":[{\"id\":\"wood\",\"density\":20000.0}],"
      "\"bodies\":[") + bodies + "]}";
}

}  // namespace

int main()
{
  if (std::system("rm -rf scenario_io_tmp && mkdir -p scenario_io_tmp/assets scenario_io_tmp/pvd") != 0)
  {
    std::fprintf(stderr, "cannot prepare scenario_io_tmp\n");
    return 1;
  }

  writeFile("scenario_io_tmp/assets/floor.stl",
            "solid floor\nfacet normal 0 0 1\nouter loop\n"
            "vertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
            "endloop\nendfacet\nendsolid floor\n");

  const std::string valid =
      "{\n"
      "  \"version\": 1,\n"
      "  \"name\": \"unit\",\n"
      "  \"description\": \"loader test\",\n"
      "  \"ui\": {\"layout\": [1, 2, 3]},\n"
      "  \"domain\": {\"lo\": [0, 0, 0], \"hi\": [1, 2, 3]},\n"
      "  \"gravity\": {\"enabled\": true, \"vector\": [0, -9.8, 0]},\n"
      "  \"solver\": {\"backend\": \"serial\", \"mode\": \"nogrid\", "
      "\"collisionModel\": \"sphere\", \"dtSource\": \"fixed\", "
      "\"dt\": 0.00001, \"steps\": 25, \"seed\": 7},\n"
      "  \"contact\": {\"spring\": 12345.0, \"dashpot\": 0.3, \"friction\": 0.4, "
      "\"frictionLaw\": \"legacy\", \"staticFriction\": -1.0, "
      "\"dynamicFriction\": -1.0, \"restitution\": -1.0, \"rollingFriction\": 0.1, "
      "\"youngModulus\": 1000000.0, \"characteristicSize\": 0.1, "
      "\"tangentialStiffness\": 5.0, \"stabilityFraction\": 0.1},\n"
      "  \"materials\": [{\"id\": \"wood\", \"density\": 20000.0}],\n"
      "  \"bodies\": [\n"
      "    {\"type\": \"sphere\", \"id\": 5, \"radius\": 0.02, "
      "\"center\": [0.3, 0.5, 0.5], \"velocity\": [0.1, 0, 0], "
      "\"angularVelocity\": [0, 0, 1], \"material\": \"wood\", \"friction\": true, "
      "\"epsilon\": 0.001, \"mass\": 0.0},\n"
      "    {\"type\": \"mesh\", \"id\": 6, \"file\": \"assets/floor.stl\", "
      "\"scale\": 2.0, \"center\": [0.5, 0.0, 0.5], \"orientation\": [1, 0, 0, 0], "
      "\"kinematics\": \"static\", \"material\": \"wood\", \"friction\": false, "
      "\"epsilon\": 0.002},\n"
      "    {\"type\": \"mesh\", \"id\": 7, "
      "\"vertices\": [[0,0,0], [1,0,0], [0,1,0]], \"triangles\": [[0,1,2]], "
      "\"center\": [0.2, 0.2, 0.2], \"kinematics\": \"free\", "
      "\"material\": \"wood\", \"epsilon\": 0.002},\n"
      "    {\"type\": \"lattice\", \"shape\": \"grid\", \"idStart\": 100, "
      "\"count\": [2, 1, 1], \"origin\": [0.2, 0.2, 0.2], "
      "\"spacing\": [0.05, 0.05, 0.05], \"radius\": 0.02, \"jitter\": 0.001, "
      "\"velocity\": [0, 0, 0], \"angularVelocity\": [0, 0, 0], "
      "\"material\": \"wood\", \"friction\": true, \"epsilon\": 0.002}\n"
      "  ],\n"
      "  \"output\": {\"dir\": \"output/ui_run\", \"saveEvery\": 10, "
      "\"contactLogEvery\": 2, \"summary\": true}\n"
      "}\n";
  writeFile("scenario_io_tmp/valid.json", valid);

  delta::core::io::LoadedScenario loaded =
      delta::core::io::loadScenarioJson("scenario_io_tmp/valid.json");
  CHECK(loaded.name == "unit");
  CHECK(loaded.gravityEnabled);
  CHECK(std::fabs(loaded.gravity[1] + 9.8) < 1e-12);
  CHECK(loaded.domainHi[1] == 2.0 && loaded.domainHi[2] == 3.0);
  CHECK(loaded.backend == "serial" && loaded.mode == "nogrid");
  CHECK(loaded.dt == 1e-5);
  CHECK(loaded.steps == 25 && loaded.seed == 7);
  CHECK(loaded.contact.spring == 12345.0);
  CHECK(loaded.contact.dashpot == 0.3);
  CHECK(loaded.contact.friction == 0.4);
  CHECK(loaded.contact.frictionLaw == delta::core::ContactLaw::LegacyVelocityDamping);
  CHECK(loaded.contact.rollingFriction == 0.1);
  CHECK(loaded.contact.staticFriction == -1.0);
  CHECK(loaded.output.dir == "output/ui_run");
  CHECK(loaded.output.saveEvery == 10 && loaded.output.contactLogEvery == 2);
  CHECK(loaded.output.summary);

  CHECK(loaded.bodies.size() == 5);
  int obstacles = 0;
  for (std::size_t i = 0; i < loaded.bodies.size(); ++i)
  {
    if (loaded.bodies[i].getIsObstacle()) ++obstacles;
  }
  CHECK(obstacles == 1);
  CHECK(loaded.ownedMeshes.size() == 2);
  CHECK(loaded.bodies[0].getGlobalParticleId() == 5);
  CHECK(loaded.bodies[0].getMass() > 0.0);
  CHECK(loaded.bodies[1].getIsObstacle());
  CHECK(!loaded.bodies[2].getIsObstacle());
  CHECK(loaded.bodies[2].getMass() > 0.0);
  CHECK(loaded.bodies[3].getGlobalParticleId() == 100);
  CHECK(loaded.bodies[4].getGlobalParticleId() == 101);
  CHECK(loaded.bodies[3].getCentre()[0] < loaded.bodies[4].getCentre()[0]);

  /* Deterministic jitter for the same seed, different positions for another. */
  delta::core::io::LoadedScenario same =
      delta::core::io::loadScenarioJson("scenario_io_tmp/valid.json");
  CHECK(same.bodies[3].getCentre() == loaded.bodies[3].getCentre());
  delta::core::io::ScenarioLoadOptions seedOpts;
  seedOpts.hasSeed = true;
  seedOpts.seed = 99;
  delta::core::io::LoadedScenario other =
      delta::core::io::loadScenarioJson("scenario_io_tmp/valid.json", seedOpts);
  CHECK(other.seed == 99);
  CHECK(other.bodies[3].getCentre() != loaded.bodies[3].getCentre());

  /* Duplicate IDs are legal for C++ serial/GPU (shared-ID seam pieces). */
  {
    const std::string dup = minimalScenario(
        "{\"type\":\"sphere\",\"id\":0,\"radius\":0.02},"
        "{\"type\":\"sphere\",\"id\":0,\"radius\":0.02}");
    writeFile("scenario_io_tmp/dup.json", dup);
    delta::core::io::LoadedScenario d =
        delta::core::io::loadScenarioJson("scenario_io_tmp/dup.json");
    CHECK(d.bodies.size() == 2);
    CHECK(d.bodies[0].getGlobalParticleId() == d.bodies[1].getGlobalParticleId());
  }

  /* Strict validation errors with actionable messages. */
  expectThrows("{\"version\":1,\"bogus\":true,\"bodies\":[]}",
               "unknown key 'bogus'", "unknown_top");
  expectThrows("{\"version\":2,\"bodies\":[]}", "unsupported scenario version",
               "version");
  expectThrows(minimalScenario(
                   "{\"type\":\"sphere\",\"radius\":-1.0}"),
               "radius", "bad_radius");
  expectThrows(minimalScenario(
                   "{\"type\":\"sphere\",\"radius\":0.1,\"material\":\"nope\"}"),
               "unknown material 'nope'", "bad_material");
  expectThrows("{\"version\":1,\"materials\":[{\"id\":\"wood\",\"density\":1.0,"
               "\"young\":1e9}],\"bodies\":[]}",
               "unknown key 'young'", "material_contact_key");
  {
    /* Empty material is treated as unset (UI "none" option). */
    const std::string emptyMat = minimalScenario(
        "{\"type\":\"sphere\",\"radius\":0.02,\"material\":\"\"}");
    writeFile("scenario_io_tmp/empty_material.json", emptyMat);
    delta::core::io::LoadedScenario em =
        delta::core::io::loadScenarioJson("scenario_io_tmp/empty_material.json");
    CHECK(em.bodies.size() == 1);
  }
  {
    /* Garbage/truncated legacy mbfcp must not silently become an empty scene. */
    writeFile("scenario_io_tmp/garbage.mbfcp", "not an mbfcp file\n");
    bool threw = false;
    try
    {
      std::vector<delta::world::structure::Object> objs;
      (void)delta::core::io::readmbfcp("scenario_io_tmp/garbage.mbfcp", objs, 0.01);
    }
    catch (const std::exception&) { threw = true; }
    CHECK(threw);
    writeFile("scenario_io_tmp/truncated.mbfcp", "BODIES:\t1\n");
    threw = false;
    try
    {
      std::vector<delta::world::structure::Object> objs;
      (void)delta::core::io::readmbfcp("scenario_io_tmp/truncated.mbfcp", objs, 0.01);
    }
    catch (const std::exception&) { threw = true; }
    CHECK(threw);
  }
  expectThrows("{\"version\":1,\"domain\":{\"lo\":[0,0,0],\"hi\":[1,0,1]},"
               "\"bodies\":[]}",
               "non-empty", "empty_domain");
  expectThrows("{\"version\":1,\"solver\":{\"steps\":0},\"bodies\":[]}",
               "steps", "bad_steps");
  expectThrows("{\"version\":1,\"solver\":{\"backend\":\"amrex\"},\"bodies\":["
               "{\"type\":\"lattice\",\"idStart\":0,\"count\":[2,1,1],"
               "\"origin\":[0,0,0],\"spacing\":[0.1,0.1,0.1],\"radius\":0.02},"
               "{\"type\":\"sphere\",\"id\":1,\"radius\":0.02}]}",
               "duplicate global body id", "amrex_dup_lattice");
  expectThrows(minimalScenario(
                   "{\"type\":\"sphere\",\"id\":2147483647,\"radius\":0.02}"),
               "too large", "id_overflow");
  expectThrows("{\"version\":1,\"solver\":{\"backend\":\"amrex\"},\"bodies\":["
               "{\"type\":\"mesh\",\"file\":\"missing.stl\",\"kinematics\":\"static\"}]}",
               "cannot load mesh", "missing_mesh");
  expectThrows("{\"version\":1,\"contact\":{\"frictionLaw\":\"weird\"},"
               "\"bodies\":[]}",
               "frictionLaw", "bad_law");
  expectThrows(minimalScenario(
                   "{\"type\":\"mesh\",\"vertices\":[[0,0,0],[1,0,0],[0,1,0]],"
                   "\"triangles\":[[0,1,9]]}"),
               "vertex index out of range", "bad_triangle_index");
  expectThrows(minimalScenario(
                   "{\"type\":\"mesh\",\"vertices\":[[0,0,0],[1,0,0],[0,1,0]],"
                   "\"triangles\":[[0,1,2]],\"orientation\":[0,0,0,0]}"),
               "non-zero length", "bad_quat");
  expectThrows(minimalScenario(
                   "{\"type\":\"sphere\",\"radius\":0.1,\"surprise\":1}"),
               "unknown key 'surprise'", "unknown_body_key");

  /* .mbfcp -> JSON converter (inline CONVEXES mesh). */
  {
    std::ostringstream mbfcp;
    mbfcp << "SURFACE_MATERIALS:\t1\nSURF1:\tANY\nSURF2:\tANY\n"
          << "MODEL:\tSPRING_DASHPOT\nFRICTION:\t0.5\nCOHESION:\t0\n"
          << "SPRING:\t1e+06\nDASHPOT:\t-1\n\n"
          << "BULK_MATERIALS:\t1\nLABEL:\tBULK_MATERIAL_0\nMODEL:\tKIRCHHOFF\n"
          << "YOUNG:\t1e+09\nPOISSON:\t0.25\nDENSITY:\t1000\n\n"
          << "GRAVITY:\nCONSTANT:\t0\nCONSTANT:\t0\nCONSTANT:\t-10\n\n"
          << "BODIES:\t2\n\n"
          << "ID:\t11\nLABEL:\t(null)\nKINEMATICS:\tRIGID\n"
          << "BULK_MATERIAL:\tBULK_MATERIAL_0\nSHAPES:\t1\nSPHERES:\t1\n"
          << "CENTER:\t0.5  0.5  0.5\nRADIUS:\t0.02\nSURFID:\t1\n"
          << "VELOCITY:  0  0  0  0  0  0\nFORCES:\t0\n\n"
          << "ID:\t10\nLABEL:\t(null)\nKINEMATICS:\tOBSTACLE\n"
          << "BULK_MATERIAL:\tBULK_MATERIAL_0\nSHAPES:\t1\nCONVEXES:\t1\n"
          << "VERTEXES:\t8\n"
          << "0 0 0\n1 0 0\n0 1 0\n0 0 1\n1 1 0\n1 0 1\n0 1 1\n1 1 1\n"
          << "FACES:\t12\n"
          << "3 0 3 6 2\n3 0 12 6 2\n3 3 15 21 2\n3 3 21 12 2\n"
          << "3 6 12 21 2\n3 6 21 18 2\n3 0 9 15 2\n3 0 15 3 2\n"
          << "3 9 18 21 2\n3 9 21 15 2\n3 0 6 18 2\n3 0 18 9 2\n"
          << "VELOCITY:  0  0  0  0  0  0\nFORCES:\t0\n\n";
    writeFile("scenario_io_tmp/tiny.mbfcp", mbfcp.str());
    delta::core::io::convertMbfcpToScenarioJson("scenario_io_tmp/tiny.mbfcp",
                                                "scenario_io_tmp/converted.json");
    const std::string converted = slurp("scenario_io_tmp/converted.json");
    CHECK(converted.find("\"vertices\"") != std::string::npos);
    CHECK(converted.find("\"triangles\"") != std::string::npos);

    delta::core::io::LoadedScenario conv =
        delta::core::io::loadScenarioJson("scenario_io_tmp/converted.json");
    CHECK(conv.bodies.size() == 2);
    CHECK(conv.gravityEnabled && conv.gravity[2] == -10.0);
    CHECK(conv.contact.spring == 1e6);
    /* Legacy bulk YOUNG must not override the surface SPRING through the
     * calibrated youngModulus path when SPRING is already set. */
    CHECK(conv.contact.youngModulus == 0.0);
    CHECK(conv.contact.resolvedNormalStiffness() == 1e6);
    CHECK(conv.contact.dashpot == 0.5);
    CHECK(conv.contact.friction == 0.5);
    CHECK(conv.materials.size() == 1 && conv.materials[0].density == 1000.0);
    CHECK(conv.materials[0].id == "BULK_MATERIAL_0");
    int convObstacles = 0;
    for (std::size_t i = 0; i < conv.bodies.size(); ++i)
      if (conv.bodies[i].getIsObstacle()) ++convObstacles;
    CHECK(convObstacles == 1);

    /* SPRING unset: legacy Young*diameter stiffness maps to calibrated input. */
    std::string mbfcpYoung = mbfcp.str();
    const std::string springLine = "SPRING:\t1e+06\n";
    const std::size_t sp = mbfcpYoung.find(springLine);
    CHECK(sp != std::string::npos);
    mbfcpYoung.replace(sp, springLine.size(), "SPRING:\t0\n");
    writeFile("scenario_io_tmp/tiny_young.mbfcp", mbfcpYoung);
    delta::core::io::convertMbfcpToScenarioJson("scenario_io_tmp/tiny_young.mbfcp",
                                                "scenario_io_tmp/converted_young.json");
    delta::core::io::LoadedScenario convYoung =
        delta::core::io::loadScenarioJson("scenario_io_tmp/converted_young.json");
    CHECK(convYoung.contact.youngModulus == 1e9);
    CHECK(convYoung.contact.characteristicSize > 0.0);
    CHECK(convYoung.contact.resolvedNormalStiffness() ==
          convYoung.contact.youngModulus * convYoung.contact.characteristicSize);
  }

  /* Physical PVD timestep: frame k uses k * dt, not the frame index. */
  {
    delta::core::io::FrameStaging buffer;
    buffer.points.push_back({{0.0, 0.0, 0.0}});
    buffer.points.push_back({{1.0, 0.0, 0.0}});
    buffer.points.push_back({{0.0, 1.0, 0.0}});
    buffer.cells.push_back({5, {0, 1, 2}});
    buffer.pointFields.push_back({"radius", 1, false, {0.1, 0.1, 0.1}});
    const std::string dir = "scenario_io_tmp/pvd/";
    delta::core::io::writeVTUAscii(dir, "geometry", 0, buffer, 0.5);
    delta::core::io::writeVTUAscii(dir, "geometry", 3, buffer, 0.5);
    const std::string pvd = slurp(dir + "geometry.pvd");
    CHECK(pvd.find("geometry_0.vtu") != std::string::npos);
    CHECK(pvd.find("geometry_3.vtu") != std::string::npos);
    CHECK(pvd.find("timestep=\"0\"") != std::string::npos);
    CHECK(pvd.find("timestep=\"1.5\"") != std::string::npos);

    /* Frame writer must create missing parent directories itself. */
    delta::world::structure::Object body(
        "sphere", 0.02, 0, {{0.5, 0.5, 0.5}},
        delta::geometry::material::MaterialType::WOOD,
        false, true, true, 0.002, {{0.0, 0.0, 0.0}}, {{0.0, 0.0, 0.0}});
    body.setMass(1.0);
    std::vector<delta::world::structure::Object> objects;
    objects.push_back(body);
    delta::core::data::Structure structure(objects);
    delta::core::io::writeParticleGeometryToVTK(
        "scenario_io_tmp/writer_nested/a/b/", 2, structure.getAll(), 0.5);
    CHECK(!slurp("scenario_io_tmp/writer_nested/a/b/geometry_2.vtu").empty());
    CHECK(slurp("scenario_io_tmp/writer_nested/a/b/geometry.pvd").find(
              "timestep=\"1\"") != std::string::npos);
  }

  CHECK(delta::core::io::fileStem("a/b/hopper.mbfcp") == "hopper");
  CHECK(delta::core::io::fileExtensionLower("a/b/Hopper.MBFCP") == ".mbfcp");

  std::printf("scenario_io_test OK\n");
  return 0;
}
