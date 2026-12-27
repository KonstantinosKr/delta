/*
 * scenario.h
 *
 * Scenario-file (version 1 JSON) loader for the CLI/UI workbench, plus the
 * legacy .mbfcp -> JSON scenario converter. The JSON schema is documented in
 * docs/UI-CONTRACT.md; validation is deliberately strict so a malformed UI
 * scenario fails with an actionable message instead of silently building a
 * different simulation.
 */

#ifndef DELTA_CORE_IO_SCENARIO_H_
#define DELTA_CORE_IO_SCENARIO_H_

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "core/ContactParams.h"
#include "core/data/Meta.h"
#include "dim3/geometry/structure/Mesh.h"
#include "dim3/world/structure/Object.h"

namespace delta {
namespace core {
namespace io {

/* Optional CLI override applied while loading lattice jitter. */
struct ScenarioLoadOptions
{
  bool hasSeed = false;
  int  seed    = 0;
};

/* One material entry from the scenario `materials` table. */
struct ScenarioMaterial
{
  std::string id;
  iREAL density = 20000.0;
  iREAL young = 0.0;
  iREAL poisson = 0.0;
  iREAL restitution = -1.0;
  iREAL staticFriction = -1.0;
  iREAL dynamicFriction = -1.0;
};

struct ScenarioOutputConfig
{
  std::string dir;
  int  saveEvery = 0;
  int  contactLogEvery = 0;
  bool summary = true;
};

/*
 * Everything a JSON scenario declares. `bodies` are the engine-ready bodies;
 * `ownedMeshes` keeps mesh storage alive for the whole run because Object only
 * stores a raw Mesh* (its destructor is empty).
 */
struct LoadedScenario
{
  std::string path;          /* absolute path to the scenario file */
  std::string name;
  std::string description;
  std::string units = "SI";

  std::array<iREAL, 3> domainLo = {{0.0, 0.0, 0.0}};
  std::array<iREAL, 3> domainHi = {{1.0, 1.0, 1.0}};

  bool gravityEnabled = false;
  std::array<iREAL, 3> gravity = {{0.0, -9.8, 0.0}};

  std::string backend = "serial";
  std::string mode = "nogrid";
  std::string collisionModel = "sphere";
  std::string dtSource = "fixed";
  iREAL dt = 1.0e-5;
  int steps = 10;
  int seed = 42;

  delta::core::ContactParams contact;
  ScenarioOutputConfig output;

  std::vector<ScenarioMaterial> materials;
  std::vector<delta::world::structure::Object> bodies;
  std::vector<std::unique_ptr<delta::geometry::mesh::Mesh> > ownedMeshes;
};

/* Parse and validate a JSON scenario file. Throws std::runtime_error with an
 * actionable message on I/O, syntax, unknown-key, numeric or reference errors. */
LoadedScenario loadScenarioJson(const std::string& path,
                                const ScenarioLoadOptions& options = ScenarioLoadOptions());

/* Read a legacy .mbfcp file and emit the equivalent version-1 JSON scenario
 * (inline `vertices`/`triangles` for CONVEXES bodies). Throws on I/O or parse
 * errors. */
void convertMbfcpToScenarioJson(const std::string& inputPath,
                                const std::string& outputPath);

/* Shared canonical path/name helpers used by the CLI and summary writer. */
std::string absolutePath(const std::string& path);
std::string fileStem(const std::string& path);
std::string fileExtensionLower(const std::string& path);

/* Parse the CLI/scenario collision-model name. Returns false on an unknown
 * name; `deprecated` is set for the historical `hybridbatches` alias. */
bool parseCollisionModelName(const std::string& name,
                             delta::core::data::Meta::CollisionModel& model,
                             bool& deprecated);

}  // namespace io
}  // namespace core
}  // namespace delta

#endif /* DELTA_CORE_IO_SCENARIO_H_ */
