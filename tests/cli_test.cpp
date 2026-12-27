/*
 * End-to-end CLI contract test: flags, scenario overrides, recursive output
 * dirs, frames/PVD/summary/contact-log JSON, --convert-mbfcp, finite-failure
 * summary and delta2d strict validation.
 */
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/wait.h>

#include "core/io/json.hpp"

#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                        \
    }                                                                      \
  } while (0)

namespace {

std::string shellQuote(const std::string& s)
{
  std::string out = "'";
  for (std::size_t i = 0; i < s.size(); ++i)
  {
    if (s[i] == '\'') out += "'\\''";
    else out += s[i];
  }
  out += "'";
  return out;
}

int run(const std::string& command)
{
  const int rc = std::system(command.c_str());
  if (rc == -1) return -1;
  if (WIFEXITED(rc)) return WEXITSTATUS(rc);
  return -1;
}

std::string slurp(const std::string& path)
{
  std::ifstream in(path.c_str());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void writeFile(const std::string& path, const std::string& content)
{
  std::ofstream out(path.c_str());
  CHECK(out.is_open());
  out << content;
  out.close();
}

bool exists(const std::string& path)
{
  std::ifstream in(path.c_str());
  return in.good();
}

nlohmann::json readJson(const std::string& path)
{
  std::ifstream in(path.c_str());
  CHECK(in.is_open());
  nlohmann::json doc;
  in >> doc;
  return doc;
}

bool contains(const std::vector<std::string>& v, const std::string& s)
{
  for (std::size_t i = 0; i < v.size(); ++i) if (v[i] == s) return true;
  return false;
}

}  // namespace

int main(int argc, const char** argv)
{
  if (argc < 3)
  {
    std::fprintf(stderr, "usage: %s <delta> <delta2d>\n", argv[0]);
    return 2;
  }
  const std::string delta = argv[1];
  const std::string delta2d = argv[2];

  if (std::system("rm -rf cli_test_tmp && mkdir -p cli_test_tmp") != 0)
  {
    std::fprintf(stderr, "cannot prepare cli_test_tmp\n");
    return 1;
  }

  const std::string scenario =
      "{\n"
      "  \"version\": 1, \"name\": \"cli_ok\",\n"
      "  \"domain\": {\"lo\": [0,0,0], \"hi\": [1,1,1]},\n"
      "  \"gravity\": {\"enabled\": false, \"vector\": [0,0,0]},\n"
      "  \"solver\": {\"backend\": \"serial\", \"mode\": \"nogrid\", "
      "\"collisionModel\": \"sphere\", \"dtSource\": \"fixed\", "
      "\"dt\": 0.00005, \"steps\": 9, \"seed\": 11},\n"
      "  \"contact\": {\"spring\": 200000.0, \"dashpot\": 0.5, \"friction\": 0.5, "
      "\"frictionLaw\": \"persistent\"},\n"
      "  \"materials\": [{\"id\": \"wood\", \"density\": 20000.0}],\n"
      "  \"bodies\": [\n"
      "    {\"type\": \"sphere\", \"id\": 0, \"radius\": 0.02, "
      "\"center\": [0.3, 0.5, 0.5], \"material\": \"wood\", \"epsilon\": 0.002},\n"
      "    {\"type\": \"sphere\", \"id\": 1, \"radius\": 0.02, "
      "\"center\": [0.339, 0.5, 0.5], \"material\": \"wood\", \"epsilon\": 0.002},\n"
      "    {\"type\": \"lattice\", \"idStart\": 10, \"count\": [2, 1, 1], "
      "\"origin\": [0.2, 0.2, 0.2], \"spacing\": [0.05, 0.05, 0.05], "
      "\"radius\": 0.02, \"jitter\": 0.002, \"material\": \"wood\", "
      "\"epsilon\": 0.002}\n"
      "  ],\n"
      "  \"output\": {\"dir\": \"ignored_out\", \"saveEvery\": 99, "
      "\"contactLogEvery\": 99, \"summary\": true}\n"
      "}\n";
  writeFile("cli_test_tmp/scenario.json", scenario);

  const std::string stdoutPath = "cli_test_tmp/stdout.txt";
  const std::string stderrPath = "cli_test_tmp/stderr.txt";

  /* Full run with overrides, recursive out, physical PVD, summary and logs. */
  {
    const std::string cmd =
        shellQuote(delta) + " --input cli_test_tmp/scenario.json "
        "--out cli_test_tmp/out/nested/deep --steps 2 --dt 0.00001 --seed 7 "
        "--save-every 1 --contact-log-every 1 "
        "--summary cli_test_tmp/out/nested/deep/summary.json > " + stdoutPath +
        " 2> " + stderrPath;
    const int rc = run(cmd);
    if (rc != 0)
    {
      std::fprintf(stderr, "first run failed rc=%d\n%s\n%s\n", rc,
                   slurp(stdoutPath).c_str(), slurp(stderrPath).c_str());
      return 1;
    }
    CHECK(exists("cli_test_tmp/out/nested/deep/geometry_0.vtu"));
    CHECK(slurp("cli_test_tmp/out/nested/deep/geometry_0.vtu").find(
              "Name=\"body_id\"") != std::string::npos);
    CHECK(exists("cli_test_tmp/out/nested/deep/geometry_1.vtu"));
    CHECK(exists("cli_test_tmp/out/nested/deep/geometry_2.vtu"));
    CHECK(exists("cli_test_tmp/out/nested/deep/geometry.pvd"));
    CHECK(exists("cli_test_tmp/out/nested/deep/contacts_0.json"));
    CHECK(exists("cli_test_tmp/out/nested/deep/contacts_1.json"));
    CHECK(exists("cli_test_tmp/out/nested/deep/contacts_2.json"));
    CHECK(exists("cli_test_tmp/out/nested/deep/summary.json"));

    const nlohmann::json summary = readJson("cli_test_tmp/out/nested/deep/summary.json");
    CHECK(summary["version"] == 1);
    CHECK(summary["status"] == "ok");
    CHECK(summary["name"] == "cli_ok");
    CHECK(summary["scenarioFile"].get<std::string>().find("scenario.json") != std::string::npos);
    CHECK(summary["backend"] == "serial");
    CHECK(summary["mode"] == "nogrid");
    CHECK(summary["collisionModel"] == "sphere");
    CHECK(summary["dt"].get<double>() == 1e-5);
    CHECK(summary["dtSource"] == "fixed");
    CHECK(summary["steps"] == 2);
    CHECK(summary["seed"] == 7);
    CHECK(summary["particles"] == 4);
    CHECK(summary["obstacles"] == 0);
    CHECK(summary["contacts"].get<long long>() >= 1);
    CHECK(summary["finite"].get<bool>());
    CHECK(summary["wallTimeSeconds"].get<double>() >= 0.0);
    CHECK(summary["frameCount"] == 3);
    std::vector<std::string> frames;
    for (std::size_t i = 0; i < summary["frames"].size(); ++i)
      frames.push_back(summary["frames"][i].get<std::string>());
    CHECK(contains(frames, "geometry_0.vtu"));
    CHECK(contains(frames, "geometry_1.vtu"));
    CHECK(contains(frames, "geometry_2.vtu"));
    CHECK(summary["pvd"] == "geometry.pvd");
    CHECK(summary["contactLogSupported"].get<bool>());
    CHECK(summary["contactLogs"].size() == 3);
    CHECK(summary["binary"] == "delta");
    CHECK(summary["buildVersion"].get<std::string>().size() > 0);
    CHECK(summary["gitCommit"].get<std::string>().size() > 0);
    CHECK(summary["error"] == "");

    const std::string vtu = slurp("cli_test_tmp/out/nested/deep/geometry_1.vtu");
    CHECK(vtu.find("<VTKFile") != std::string::npos);
    const std::string pvd = slurp("cli_test_tmp/out/nested/deep/geometry.pvd");
    CHECK(pvd.find("geometry_0.vtu") != std::string::npos);
    CHECK(pvd.find("geometry_2.vtu") != std::string::npos);
    CHECK(pvd.find("timestep=\"1e-05\"") != std::string::npos);
    CHECK(pvd.find("timestep=\"2e-05\"") != std::string::npos);

    const nlohmann::json log1 = readJson("cli_test_tmp/out/nested/deep/contacts_1.json");
    CHECK(log1["step"] == 1);
    CHECK(std::fabs(log1["time"].get<double>() - 1e-5) < 1e-18);
    CHECK(log1["supported"].get<bool>());
    CHECK(log1["contacts"].is_array());
    CHECK(log1["contacts"].size() >= 1);
    CHECK(log1["contacts"][0].contains("a"));
    CHECK(log1["contacts"][0].contains("normal"));
    const nlohmann::json log0 = readJson("cli_test_tmp/out/nested/deep/contacts_0.json");
    CHECK(log0["step"] == 0);
    CHECK(log0["supported"].get<bool>());
    CHECK(log0["contacts"].is_array());
  }

  /* --scenario-file alias and scenario output defaults. */
  {
    const std::string aliasScenario =
        "{\"version\":1,\"name\":\"alias\","
        "\"solver\":{\"steps\":1,\"dt\":1e-5,\"seed\":3},"
        "\"materials\":[{\"id\":\"wood\",\"density\":20000}],"
        "\"bodies\":[{\"type\":\"sphere\",\"id\":0,\"radius\":0.02,"
        "\"center\":[0.5,0.5,0.5],\"material\":\"wood\"}],"
        "\"output\":{\"dir\":\"\",\"saveEvery\":1,\"contactLogEvery\":1}}\n";
    writeFile("cli_test_tmp/alias.json", aliasScenario);
    const std::string cmd =
        shellQuote(delta) + " --scenario-file cli_test_tmp/alias.json "
        "--out cli_test_tmp/out/alias > " + stdoutPath + " 2> " + stderrPath;
    CHECK(run(cmd) == 0);
    CHECK(exists("cli_test_tmp/out/alias/geometry_0.vtu"));
    CHECK(exists("cli_test_tmp/out/alias/geometry_1.vtu"));
    CHECK(exists("cli_test_tmp/out/alias/contacts_0.json"));
    CHECK(exists("cli_test_tmp/out/alias/contacts_1.json"));
    CHECK(exists("cli_test_tmp/out/alias/summary.json"));
    const nlohmann::json aliased = readJson("cli_test_tmp/out/alias/summary.json");
    CHECK(aliased["status"] == "ok");
    CHECK(aliased["frameCount"] == 2);
    CHECK(aliased["contactLogSupported"].get<bool>());
    CHECK(aliased["contactLogs"].size() == 2);
  }

  /* --convert-mbfcp and rerunning the converted scenario. */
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
          << "0 0 0\n0.2 0 0\n0 0.2 0\n0 0 0.2\n"
          << "0.2 0.2 0\n0.2 0 0.2\n0 0.2 0.2\n0.2 0.2 0.2\n"
          << "FACES:\t12\n"
          << "3 0 3 6 2\n3 0 12 6 2\n3 3 15 21 2\n3 3 21 12 2\n"
          << "3 6 12 21 2\n3 6 21 18 2\n3 0 9 15 2\n3 0 15 3 2\n"
          << "3 9 18 21 2\n3 9 21 15 2\n3 0 6 18 2\n3 0 18 9 2\n"
          << "VELOCITY:  0  0  0  0  0  0\nFORCES:\t0\n\n";
    writeFile("cli_test_tmp/tiny.mbfcp", mbfcp.str());

    std::string cmd = shellQuote(delta) + " --convert-mbfcp cli_test_tmp/tiny.mbfcp "
                      "--scenario-out cli_test_tmp/converted/scenario.json > " +
                      stdoutPath + " 2> " + stderrPath;
    CHECK(run(cmd) == 0);
    CHECK(exists("cli_test_tmp/converted/scenario.json"));
    const nlohmann::json converted = readJson("cli_test_tmp/converted/scenario.json");
    CHECK(converted["version"] == 1);
    CHECK(converted["bodies"].size() == 2);
    bool sawInlineMesh = false;
    for (std::size_t i = 0; i < converted["bodies"].size(); ++i)
    {
      if (converted["bodies"][i]["type"] == "mesh")
      {
        CHECK(converted["bodies"][i].contains("vertices"));
        CHECK(converted["bodies"][i].contains("triangles"));
        sawInlineMesh = true;
      }
    }
    CHECK(sawInlineMesh);

    cmd = shellQuote(delta) + " --input cli_test_tmp/converted/scenario.json "
          "--steps 1 --out cli_test_tmp/out/convert > " + stdoutPath +
          " 2> " + stderrPath;
    const int rc = run(cmd);
    if (rc != 0)
    {
      std::fprintf(stderr, "converted run failed rc=%d\n%s\n%s\n", rc,
                   slurp(stdoutPath).c_str(), slurp(stderrPath).c_str());
      return 1;
    }
    CHECK(exists("cli_test_tmp/out/convert/summary.json"));
    const nlohmann::json convSummary = readJson("cli_test_tmp/out/convert/summary.json");
    CHECK(convSummary["status"] == "ok");
    CHECK(convSummary["particles"] == 2);
    CHECK(convSummary["obstacles"] == 1);
  }

  /* Usage/value errors exit 2 with a message. */
  {
    const char* badFlags[] = {
        "--bogus",
        "--steps abc",
        "--steps -2",
        "--dt nan",
        "--seed -1",
        "--convert-mbfcp cli_test_tmp/tiny.mbfcp"
    };
    for (std::size_t i = 0; i < sizeof(badFlags) / sizeof(badFlags[0]); ++i)
    {
      const std::string cmd = shellQuote(delta) + " " + badFlags[i] +
                              " > " + stdoutPath + " 2> " + stderrPath;
      const int rc = run(cmd);
      if (rc != 2 || slurp(stderrPath).empty())
      {
        std::fprintf(stderr, "FAIL bad flag '%s' rc=%d stderr='%s'\n",
                     badFlags[i], rc, slurp(stderrPath).c_str());
        return 1;
      }
    }
  }

  /* Scenario validation errors exit 1 with error: message. */
  {
    writeFile("cli_test_tmp/bad_scenario.json",
              "{\"version\":1,\"bodies\":[{\"type\":\"sphere\",\"radius\":-1}]}");
    const std::string cmd =
        shellQuote(delta) + " --input cli_test_tmp/bad_scenario.json --steps 1 "
        "--out cli_test_tmp/out/bad > " + stdoutPath + " 2> " + stderrPath;
    const int rc = run(cmd);
    const std::string err = slurp(stderrPath);
    if (rc != 1 || err.find("error:") == std::string::npos ||
        err.find("radius") == std::string::npos)
    {
      std::fprintf(stderr, "FAIL bad scenario rc=%d stderr='%s'\n", rc, err.c_str());
      return 1;
    }
  }

  /* Finite-state failure still writes a failed summary and exits non-zero. */
  {
    writeFile("cli_test_tmp/fail_scenario.json",
              "{\"version\":1,\"name\":\"fail_case\","
              "\"gravity\":{\"enabled\":true,\"vector\":[0,-9.8,0]},"
              "\"solver\":{\"dt\":1e308,\"steps\":1,\"seed\":3},"
              "\"bodies\":[{\"type\":\"sphere\",\"id\":0,\"radius\":0.02,"
              "\"center\":[0.5,0.5,0.5]}]}");
    const std::string out = "cli_test_tmp/out/failure";
    const std::string cmd =
        shellQuote(delta) + " --input cli_test_tmp/fail_scenario.json --out " + out +
        " --summary " + out + "/summary.json > " + stdoutPath + " 2> " + stderrPath;
    const int rc = run(cmd);
    if (rc == 0)
    {
      std::fprintf(stderr, "FAIL expected finite failure to exit non-zero\n");
      return 1;
    }
    CHECK(exists(out + "/summary.json"));
    const nlohmann::json failed = readJson(out + "/summary.json");
    CHECK(failed["status"] == "failed");
    CHECK(failed["finite"].get<bool>() == false);
    CHECK(failed["error"].get<std::string>().find("non-finite") != std::string::npos);
  }

  /* AMReX duplicate body IDs fail cleanly before backend initialisation. */
  {
    writeFile("cli_test_tmp/dup_amrex.json",
              "{\"version\":1,\"solver\":{\"backend\":\"amrex\",\"steps\":1},"
              "\"bodies\":[{\"type\":\"sphere\",\"id\":0,\"radius\":0.02},"
              "{\"type\":\"sphere\",\"id\":0,\"radius\":0.02}]}");
    const std::string cmd = shellQuote(delta) +
                            " --input cli_test_tmp/dup_amrex.json --steps 1 > " +
                            stdoutPath + " 2> " + stderrPath;
    const int rc = run(cmd);
    const std::string err = slurp(stderrPath);
    if (rc != 1 || err.find("duplicate global body id") == std::string::npos)
    {
      std::fprintf(stderr, "FAIL duplicate amrex id rc=%d stderr='%s'\n",
                   rc, err.c_str());
      return 1;
    }
    /* CLI --backend override must enforce the same unique-ID rule. */
    writeFile("cli_test_tmp/dup_serial.json",
              "{\"version\":1,\"solver\":{\"backend\":\"serial\",\"steps\":1},"
              "\"bodies\":[{\"type\":\"sphere\",\"id\":0,\"radius\":0.02},"
              "{\"type\":\"lattice\",\"idStart\":0,\"count\":[2,1,1],"
              "\"origin\":[0,0,0],\"spacing\":[0.1,0.1,0.1],\"radius\":0.02}]}");
    const std::string cmd2 = shellQuote(delta) +
                             " --input cli_test_tmp/dup_serial.json --backend amrex "
                             "--steps 1 > " + stdoutPath + " 2> " + stderrPath;
    const int rc2 = run(cmd2);
    const std::string err2 = slurp(stderrPath);
    if (rc2 != 1 || err2.find("duplicate global body id") == std::string::npos)
    {
      std::fprintf(stderr, "FAIL duplicate override id rc=%d stderr='%s'\n",
                   rc2, err2.c_str());
      return 1;
    }
  }

  /* Existing scenario behaviour still runs without new flags. */
  {
    const std::string cmd = shellQuote(delta) +
                            " --scenario diagonal --steps 1 > " + stdoutPath +
                            " 2> " + stderrPath;
    CHECK(run(cmd) == 0);
  }

  /* delta2d: strict numeric parsing, recursive mkdir and top-level try/catch. */
  {
    const std::string cmd =
        shellQuote(delta2d) + " --steps 2 --bodies 2 --save-every 1 "
        "--dt 0.0001 --out cli_test_tmp/dem2d_out/nested --seed 5 > " +
        stdoutPath + " 2> " + stderrPath;
    const int rc = run(cmd);
    if (rc != 0)
    {
      std::fprintf(stderr, "delta2d run failed rc=%d\n%s\n%s\n", rc,
                   slurp(stdoutPath).c_str(), slurp(stderrPath).c_str());
      return 1;
    }
    CHECK(exists("cli_test_tmp/dem2d_out/nested/dem2d_0.vtu"));
    CHECK(exists("cli_test_tmp/dem2d_out/nested/dem2d_2.vtu"));
    CHECK(exists("cli_test_tmp/dem2d_out/nested/dem2d.pvd"));

    const char* bad2d[] = {"--steps abc", "--steps -1", "--dt nan",
                           "--bogus"};
    for (std::size_t i = 0; i < sizeof(bad2d) / sizeof(bad2d[0]); ++i)
    {
      const std::string badCmd = shellQuote(delta2d) + " " + bad2d[i] +
                                 " > " + stdoutPath + " 2> " + stderrPath;
      const int badRc = run(badCmd);
      if (badRc != 2 || slurp(stderrPath).empty())
      {
        std::fprintf(stderr, "FAIL delta2d bad flag '%s' rc=%d stderr='%s'\n",
                     bad2d[i], badRc, slurp(stderrPath).c_str());
        return 1;
      }
    }
  }

  std::printf("cli_test OK\n");
  return 0;
}
