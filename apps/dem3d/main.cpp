#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <array>

#include "core/delta.h"
#include "dim3/backends/serial/Engine.h"
#include "core/io/read.h"
#include "core/io/scenario.h"
#include "core/io/json.hpp"
#include "dim3/io/write.h"
#include "core/data/Meta.h"
#include "dim3/geometry/material.h"
#include "core/ContactParams.h"
#include "dim3/contact/forces/forces.h"
#include "dim3/world/scenario/scenarios.h"
#include "backend.h"
#ifdef DELTA_USE_AMREX
#include <AMReX.H>
#endif

using namespace std;

static void printUsage(const char* program)
{
	std::cout << "usage: " << program << " [options]\n"
		  << "  --backend serial|amrex|gpu\n"
		  << "                           engine to run (default serial; gpu sphere-only, needs DELTA_ENABLE_GPU)\n"
		  << "  --mode nogrid|regular|adaptive|reluctant\n"
		  << "                           broadphase grid (applies to serial and amrex)\n"
		  << "  --collision-model sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid|hybrid2d\n"
		  << "                           contact model (default sphere; amrex: sphere only)\n"
		  << "  --dt-source fixed|grid  fixed meta.dt or chapter-7 controller (default fixed)\n"
		  << "  --scenario auto|diagonal|two-particles-crash-diagonal\n"
		  << "                           auto: hopper.mbfcp if present else 10^3 sphere pile;\n"
		  << "                           gpu auto is sphere-only and uses the 10^3 sphere pile;\n"
		  << "                           diagonal: thesis 7.3 two-body diagonal collision;\n"
		  << "                           two-particles-crash-diagonal: accepted alias of diagonal\n"
		  << "  --input FILE, --scenario-file FILE\n"
		  << "                           scenario .json (v1) or legacy .mbfcp file (overrides --scenario)\n"
		  << "  --steps N               positive step count (overrides scenario / default 10)\n"
		  << "  --dt S                  positive step size (overrides scenario)\n"
		  << "  --seed N                non-negative seed for lattice jitter / sphere pile\n"
		  << "  --out DIR               output directory (created recursively)\n"
		  << "  --save-every N          write frame 0, every Nth step and the final step\n"
		  << "  --summary FILE          summary JSON path (default <out>/summary.json)\n"
		  << "  --contact-log-every N   write contacts_<step>.json at matching steps\n"
		  << "  --convert-mbfcp IN      convert legacy .mbfcp to JSON scenario (needs --scenario-out)\n"
		  << "  --scenario-out FILE     output path for --convert-mbfcp\n"
		  << "  --apply-scenario-contact\n"
		  << "                           use the contact law declared by hopper.mbfcp\n"
		  << "  -h, --help              print this help and exit\n";
}

/*
 * Target scenario is the real hopper file (input/hopper.mbfcp): 15625 spheres
 * in a 25^3 lattice plus 26 obstacle walls. makeSpherePile() stays as the
 * fallback when the file is not where the binary expects it.
 */
static std::vector<delta::world::structure::Object> makeSpherePile(
	int side, iREAL radius, iREAL epsilon, unsigned seed)
{
	std::vector<delta::world::structure::Object> particles;
	std::mt19937 rng(seed);
	std::uniform_real_distribution<iREAL> jitter(-0.2*radius, 0.2*radius);

	// spacing < 2r + 2*epsilon -> touching; the residual overlap is the depth
	// the spring/dashpot contact model reacts to.
	iREAL spacing = 1.9 * (radius + epsilon);
	iREAL density = 20000.0; // matches geometry::material WOOD
	iREAL mass = density * (4.0/3.0) * 3.14159265358979323846 * radius*radius*radius;

	int id = 0;
	for(int x=0; x<side; x++)
	for(int y=0; y<side; y++)
	for(int z=0; z<side; z++)
	{
		std::array<iREAL,3> centre = {
			0.2 + x*spacing + jitter(rng),
			0.2 + y*spacing + jitter(rng),
			0.2 + z*spacing + jitter(rng)};
		std::array<iREAL,3> linear  = {0.0, 0.0, 0.0};
		std::array<iREAL,3> angular = {0.0, 0.0, 0.0};

		delta::world::structure::Object o(
			"sphere", radius, id++, centre,
			delta::geometry::material::MaterialType::WOOD,
			false, true, true, epsilon, linear, angular);
		o.setMass(mass);
		particles.push_back(o);
	}
	return particles;
}

namespace {

struct CliOptions
{
	bool help = false;
	bool applyScenarioContact = false;

	bool backendSet = false;
	std::string backend = "serial";
	bool modeSet = false;
	std::string mode = "nogrid";
	bool collisionModelSet = false;
	std::string collisionModel = "sphere";
	bool dtSourceSet = false;
	std::string dtSource = "fixed";
	bool scenarioSet = false;
	std::string scenario = "auto";

	bool inputSet = false;
	std::string input;
	bool stepsSet = false;
	int steps = 10;
	bool dtSet = false;
	double dt = 1.0e-5;
	bool seedSet = false;
	int seed = 42;
	bool outSet = false;
	std::string out;
	bool saveEverySet = false;
	int saveEvery = 0;
	bool summarySet = false;
	std::string summary;
	bool contactLogEverySet = false;
	int contactLogEvery = 0;

	bool convertSet = false;
	std::string convertMbfcp;
	bool scenarioOutSet = false;
	std::string scenarioOut;
};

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

void ensureParentDir(const std::string& filePath)
{
	const std::string::size_type slash = filePath.find_last_of('/');
	if (slash == std::string::npos) return;
	mkdirRecursive(slash == 0 ? std::string("/") : filePath.substr(0, slash));
}

void applyLegacyScenarioContact(const delta::core::io::Scenario& scenario,
                                std::vector<delta::world::structure::Object>& particles)
{
	delta::core::ContactParams params;   // defaults = old macros
	if(scenario.surface.spring > 0.0)  {params.spring = scenario.surface.spring;}
	if(scenario.surface.dashpot >= 0.0 && scenario.surface.dashpot <= 1.0)
	{
		params.dashpot = scenario.surface.dashpot;
	}
	if(scenario.surface.friction > 0.0) {params.friction = scenario.surface.friction;}
	if(scenario.surface.staticFriction >= 0.0)
	{
		params.staticFriction = scenario.surface.staticFriction;
	}
	if(scenario.surface.dynamicFriction >= 0.0)
	{
		params.dynamicFriction = scenario.surface.dynamicFriction;
	}
	if(scenario.surface.rollingFriction > 0.0)
	{
		params.rollingFriction = scenario.surface.rollingFriction;
	}
	if(scenario.surface.restitution >= 0.0)
	{
		params.restitution = scenario.surface.restitution;
	}
	if(!(scenario.surface.spring > 0.0) && scenario.bulk.young > 0.0)
	{
		iREAL characterSize = 0.0;
		for(std::size_t i=0; i<particles.size(); ++i)
		{
			const iREAL d = particles[i].getDiameter();
			if(d > 0.0 && (characterSize <= 0.0 || d < characterSize))
			{
				characterSize = d;
			}
		}
		if(characterSize > 0.0)
		{
			params.youngModulus = scenario.bulk.young;
			params.characteristicSize = characterSize;
		}
	}
	delta::contact::forces::setParams(params);
	std::cout << "contact: using scenario values -> spring=" << params.spring
			  << " dashpot=" << params.dashpot
			  << " friction=" << params.friction
			  << " resolvedKn=" << params.resolvedNormalStiffness()
			  << " resolvedRatio=" << params.resolvedDampingRatio()
			  << " muS=" << params.resolvedStaticFriction()
			  << " muD=" << params.resolvedDynamicFriction()
			  << " rolling=" << params.rollingFriction << std::endl;
}

int metaGridModeFor(const std::string& mode)
{
	if (mode == "regular") return static_cast<int>(delta::core::data::Meta::GridRegular);
	if (mode == "adaptive") return static_cast<int>(delta::core::data::Meta::GridAdaptive);
	if (mode == "reluctant") return static_cast<int>(delta::core::data::Meta::GridReluctant);
	return static_cast<int>(delta::core::data::Meta::GridNoGrid);
}

struct AmrexFinalizeGuard
{
	bool active = false;
	~AmrexFinalizeGuard()
	{
#ifdef DELTA_USE_AMREX
		if (active) { amrex::Finalize(); }
#endif
	}
};

void writeSummaryJson(const std::string& path,
                      const std::string& status,
                      const std::string& name,
                      const std::string& scenarioFile,
                      const std::string& backend,
                      const std::string& mode,
                      const std::string& collisionModel,
                      double dt,
                      const std::string& dtSource,
                      int steps,
                      int seed,
                      std::size_t particles,
                      int obstacles,
                      std::size_t contacts,
                      double maxForce,
                      double maxVelocity,
                      bool finite,
                      double wallTimeSeconds,
                      const std::vector<std::string>& frames,
                      const std::string& pvd,
                      bool contactLogSupported,
                      const std::vector<std::string>& contactLogs,
                      const std::string& error)
{
	nlohmann::ordered_json root;
	root["version"] = 1;
	root["status"] = status;
	root["name"] = name;
	root["scenarioFile"] = scenarioFile;
	root["backend"] = backend;
	root["mode"] = mode;
	root["collisionModel"] = collisionModel;
	root["dt"] = dt;
	root["dtSource"] = dtSource;
	root["steps"] = steps;
	root["seed"] = seed;
	root["particles"] = static_cast<long long>(particles);
	root["obstacles"] = obstacles;
	root["contacts"] = static_cast<long long>(contacts);
	root["maxForce"] = maxForce;
	root["maxVelocity"] = maxVelocity;
	root["finite"] = finite;
	root["wallTimeSeconds"] = wallTimeSeconds;
	root["frameCount"] = static_cast<long long>(frames.size());
	root["frames"] = nlohmann::ordered_json::array();
	for (std::size_t i = 0; i < frames.size(); ++i) root["frames"].push_back(frames[i]);
	root["pvd"] = pvd;
	root["contactLogSupported"] = contactLogSupported;
	root["contactLogs"] = nlohmann::ordered_json::array();
	for (std::size_t i = 0; i < contactLogs.size(); ++i)
		root["contactLogs"].push_back(contactLogs[i]);
	root["binary"] = "delta";
#ifdef DELTA_BUILD_VERSION
	root["buildVersion"] = DELTA_BUILD_VERSION;
#else
	root["buildVersion"] = "dev";
#endif
#ifdef DELTA_GIT_COMMIT
	root["gitCommit"] = DELTA_GIT_COMMIT;
#else
	root["gitCommit"] = "unknown";
#endif
	root["error"] = error;

	ensureParentDir(path);
	std::ofstream out(path.c_str());
	if (!out.is_open())
		throw std::runtime_error("cannot write summary '" + path + "'");
	out << root.dump(2) << "\n";
	if (!out.good())
		throw std::runtime_error("failed writing summary '" + path + "'");
}

}  // namespace

static int runDelta(int argc, const char** argv)
{
	CliOptions opts;
	for (int a = 1; a < argc; a++)
	{
		const std::string flag = argv[a];
		if (flag == "-h" || flag == "--help")
		{
			opts.help = true;
			continue;
		}
		if (flag == "--apply-scenario-contact")
		{
			opts.applyScenarioContact = true;
			continue;
		}
		auto needValue = [&](const char*& value) -> bool {
			if (a + 1 >= argc)
			{
				std::cerr << flag << " requires a value" << std::endl;
				return false;
			}
			value = argv[++a];
			return true;
		};
		if (flag == "--backend" || flag == "--mode" || flag == "--dt-source" ||
		    flag == "--scenario" || flag == "--collision-model" ||
		    flag == "--input" || flag == "--scenario-file" ||
		    flag == "--steps" || flag == "--dt" || flag == "--seed" ||
		    flag == "--out" || flag == "--save-every" || flag == "--summary" ||
		    flag == "--contact-log-every" || flag == "--convert-mbfcp" ||
		    flag == "--scenario-out")
		{
			const char* raw = nullptr;
			if (!needValue(raw)) return 2;
			const std::string value(raw);
			if (flag == "--backend")
			{
				if (value != "serial" && value != "amrex" && value != "gpu")
				{
					std::cerr << "unknown --backend '" << value << "' (serial|amrex|gpu)" << std::endl;
					return 2;
				}
				opts.backend = value; opts.backendSet = true;
			}
			else if (flag == "--mode")
			{
				if (value != "nogrid" && value != "regular" &&
				    value != "adaptive" && value != "reluctant")
				{
					std::cerr << "unknown --mode '" << value
							  << "' (nogrid|regular|adaptive|reluctant)" << std::endl;
					return 2;
				}
				opts.mode = value; opts.modeSet = true;
			}
			else if (flag == "--dt-source")
			{
				if (value != "fixed" && value != "grid")
				{
					std::cerr << "invalid --dt-source '" << value
							  << "' (expected fixed or grid)" << std::endl;
					return 2;
				}
				opts.dtSource = value; opts.dtSourceSet = true;
			}
			else if (flag == "--collision-model")
			{
				delta::core::data::Meta::CollisionModel model;
				bool deprecated = false;
				if (!delta::core::io::parseCollisionModelName(value, model, deprecated))
				{
					std::cerr << "unknown --collision-model '" << value
							  << "' (sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid|hybrid2d)" << std::endl;
					return 2;
				}
				if (deprecated)
				{
					std::cerr << "warning: --collision-model hybridbatches is a duplicate of hybrid" << std::endl;
				}
				opts.collisionModel = value; opts.collisionModelSet = true;
			}
			else if (flag == "--scenario")
			{
				if (value != "auto" && value != "diagonal" &&
				    value != "two-particles-crash-diagonal")
				{
					std::cerr << "unknown --scenario '" << value
							  << "' (auto|diagonal|two-particles-crash-diagonal)" << std::endl;
					return 2;
				}
				opts.scenario = value; opts.scenarioSet = true;
			}
			else if (flag == "--input" || flag == "--scenario-file")
			{
				if (value.empty()) { std::cerr << flag << " requires a non-empty path" << std::endl; return 2; }
				opts.input = value; opts.inputSet = true;
			}
			else if (flag == "--steps")
			{
				if (!parseIntStrict(raw, opts.steps) || opts.steps <= 0)
				{
					std::cerr << "--steps must be a positive integer (got '" << value << "')" << std::endl;
					return 2;
				}
				opts.stepsSet = true;
			}
			else if (flag == "--dt")
			{
				if (!parseDoubleStrict(raw, opts.dt) || !(opts.dt > 0.0))
				{
					std::cerr << "--dt must be a positive finite number (got '" << value << "')" << std::endl;
					return 2;
				}
				opts.dtSet = true;
			}
			else if (flag == "--seed")
			{
				if (!parseIntStrict(raw, opts.seed) || opts.seed < 0)
				{
					std::cerr << "--seed must be a non-negative integer (got '" << value << "')" << std::endl;
					return 2;
				}
				opts.seedSet = true;
			}
			else if (flag == "--out")
			{
				if (value.empty()) { std::cerr << "--out requires a non-empty path" << std::endl; return 2; }
				opts.out = value; opts.outSet = true;
			}
			else if (flag == "--save-every")
			{
				if (!parseIntStrict(raw, opts.saveEvery) || opts.saveEvery < 0)
				{
					std::cerr << "--save-every must be a non-negative integer (got '" << value << "')" << std::endl;
					return 2;
				}
				opts.saveEverySet = true;
			}
			else if (flag == "--summary")
			{
				if (value.empty()) { std::cerr << "--summary requires a non-empty path" << std::endl; return 2; }
				opts.summary = value; opts.summarySet = true;
			}
			else if (flag == "--contact-log-every")
			{
				if (!parseIntStrict(raw, opts.contactLogEvery) || opts.contactLogEvery < 0)
				{
					std::cerr << "--contact-log-every must be a non-negative integer (got '" << value << "')" << std::endl;
					return 2;
				}
				opts.contactLogEverySet = true;
			}
			else if (flag == "--convert-mbfcp")
			{
				if (value.empty()) { std::cerr << flag << " requires a non-empty path" << std::endl; return 2; }
				opts.convertMbfcp = value; opts.convertSet = true;
			}
			else // --scenario-out
			{
				if (value.empty()) { std::cerr << flag << " requires a non-empty path" << std::endl; return 2; }
				opts.scenarioOut = value; opts.scenarioOutSet = true;
			}
			continue;
		}
		std::cerr << "unknown flag '" << flag << "'" << std::endl;
		printUsage(argv[0]);
		return 2;
	}

	if (opts.help)
	{
		printUsage(argv[0]);
		return 0;
	}
	if (opts.convertSet)
	{
		if (!opts.scenarioOutSet || opts.scenarioOut.empty())
		{
			std::cerr << "--convert-mbfcp requires --scenario-out FILE" << std::endl;
			return 2;
		}
		delta::core::io::convertMbfcpToScenarioJson(opts.convertMbfcp, opts.scenarioOut);
		std::cout << "convert-mbfcp: wrote scenario " << opts.scenarioOut << std::endl;
		return 0;
	}
	if (opts.scenarioOutSet)
	{
		std::cerr << "--scenario-out requires --convert-mbfcp" << std::endl;
		return 2;
	}

	const auto startTime = std::chrono::steady_clock::now();

	std::vector<delta::world::structure::Object> particles;
	std::array<iREAL, 3> gravity = {{0.0, 0.0, 0.0}};
	bool gravityEnabled = false;
	std::array<iREAL, 6> boundary = {{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}};
	std::string scenarioName = "sphere_pile";
	std::string scenarioFile;
	bool jsonScenario = false;
	bool metaGridFromScenario = false;
	std::string scenarioOutDir;
	int scenarioSaveEvery = 0;
	int scenarioContactLogEvery = 0;
	bool scenarioSummary = true;
	delta::core::ContactParams contactParams;
	bool applyJsonContact = false;
	std::unique_ptr<delta::core::io::LoadedScenario> jsonLoaded;

	std::string backendName = opts.backendSet ? opts.backend : "serial";
	std::string gridMode = opts.modeSet ? opts.mode : "nogrid";
	std::string collisionModelName = opts.collisionModelSet ? opts.collisionModel : "sphere";
	bool gridDt = opts.dtSourceSet && opts.dtSource == "grid";
	iREAL dt = opts.dtSet ? static_cast<iREAL>(opts.dt) : 1.0e-5;
	int steps = opts.stepsSet ? opts.steps : 10;
	int seed = opts.seedSet ? opts.seed : 42;
	bool gridModeExplicit = opts.modeSet;

	if (opts.inputSet)
	{
		const std::string ext = delta::core::io::fileExtensionLower(opts.input);
		const std::string absInput = delta::core::io::absolutePath(opts.input);
		if (ext == ".json")
		{
			delta::core::io::ScenarioLoadOptions loadOptions;
			if (opts.seedSet)
			{
				loadOptions.hasSeed = true;
				loadOptions.seed = opts.seed;
			}
			jsonLoaded.reset(new delta::core::io::LoadedScenario(
				delta::core::io::loadScenarioJson(opts.input, loadOptions)));
			delta::core::io::LoadedScenario& loaded = *jsonLoaded;
			jsonScenario = true;
			metaGridFromScenario = true;
			scenarioFile = loaded.path;
			scenarioName = loaded.name;
			backendName = opts.backendSet ? opts.backend : loaded.backend;
			gridMode = opts.modeSet ? opts.mode : loaded.mode;
			collisionModelName = opts.collisionModelSet ? opts.collisionModel : loaded.collisionModel;
			gridDt = opts.dtSourceSet ? (opts.dtSource == "grid")
			                          : (loaded.dtSource == "grid");
			dt = opts.dtSet ? static_cast<iREAL>(opts.dt) : loaded.dt;
			steps = opts.stepsSet ? opts.steps : loaded.steps;
			seed = opts.seedSet ? opts.seed : loaded.seed;
			gravity = loaded.gravity;
			gravityEnabled = loaded.gravityEnabled;
			boundary = {{loaded.domainLo[0], loaded.domainLo[1], loaded.domainLo[2],
			             loaded.domainHi[0], loaded.domainHi[1], loaded.domainHi[2]}};
			scenarioOutDir = loaded.output.dir;
			scenarioSaveEvery = loaded.output.saveEvery;
			scenarioContactLogEvery = loaded.output.contactLogEvery;
			scenarioSummary = loaded.output.summary;
			contactParams = loaded.contact;
			applyJsonContact = true;
			particles = std::move(loaded.bodies);
			// jsonLoaded stays alive: ownedMeshes keeps every Object mesh pointer valid.
		}
		else if (ext == ".mbfcp")
		{
			iREAL epsilon = 0.002;
			delta::core::io::Scenario legacy = delta::core::io::readmbfcp(absInput, particles, epsilon);
			gravity = legacy.gravity;
			gravityEnabled = (gravity[0] != 0.0 || gravity[1] != 0.0 || gravity[2] != 0.0);
			scenarioName = delta::core::io::fileStem(opts.input);
			scenarioFile = absInput;
			if (opts.applyScenarioContact) applyLegacyScenarioContact(legacy, particles);
		}
		else
		{
			std::cerr << "error: unsupported scenario input '" << opts.input
			          << "' (expected .json or .mbfcp)" << std::endl;
			return 2;
		}
	}
	else
	{
		const std::string hopperFile = delta::core::io::inputPath("hopper.mbfcp");
		const bool diagonalScenario =
			(opts.scenarioSet && (opts.scenario == "diagonal" ||
			                      opts.scenario == "two-particles-crash-diagonal"));
		const bool gpuSpherePile = (backendName == "gpu" && !diagonalScenario);
		iREAL epsilon = 0.01;
		if (diagonalScenario)
		{
			delta::world::scenarios::twoParticlesCrashDiagonal(
				particles, true, 20, epsilon);
			gravity = {{0.0, 0.0, 0.0}};
			gravityEnabled = false;
			scenarioName = "diagonal";
		}
		else
		{
			bool useHopper = false;
			if (!gpuSpherePile)
			{
				std::ifstream hopper(hopperFile.c_str());
				if (hopper.good()) useHopper = true;
				hopper.close();
			}
			if (gpuSpherePile)
			{
				std::cout << "gpu backend: sphere-only; using 10^3 sphere pile instead of hopper.mbfcp" << std::endl;
			}
			if (useHopper)
			{
				epsilon = 0.002;
				delta::core::io::Scenario legacy = delta::core::io::readmbfcp(hopperFile, particles, epsilon);
				gravity = legacy.gravity;
				gravityEnabled = (gravity[0] != 0.0 || gravity[1] != 0.0 || gravity[2] != 0.0);
				scenarioName = "hopper";
				scenarioFile = delta::core::io::absolutePath(hopperFile);
				std::cout << "surface: friction=" << legacy.surface.friction
						  << " spring=" << legacy.surface.spring
						  << " dashpot=" << legacy.surface.dashpot
						  << " | bulk: density=" << legacy.bulk.density
						  << " young=" << legacy.bulk.young
						  << " poisson=" << legacy.bulk.poisson << std::endl;
				if (opts.applyScenarioContact) applyLegacyScenarioContact(legacy, particles);
			}
			else
			{
				particles = makeSpherePile(10, 0.02, epsilon, static_cast<unsigned>(seed));
				scenarioName = "sphere_pile";
			}
		}
	}

	delta::core::data::Meta::CollisionModel modelScheme =
		delta::core::data::Meta::CollisionModel::Sphere;
	bool deprecatedModel = false;
	if (!delta::core::io::parseCollisionModelName(collisionModelName, modelScheme, deprecatedModel))
	{
		std::cerr << "error: unknown collision model '" << collisionModelName << "'" << std::endl;
		return 2;
	}
	if ((backendName == "amrex" || backendName == "gpu") &&
	    modelScheme != delta::core::data::Meta::CollisionModel::Sphere)
	{
		std::cerr << "--backend " << backendName << " supports only --collision-model sphere" << std::endl;
		return 2;
	}

	if (applyJsonContact)
	{
		contactParams.gravity = gravityEnabled ? gravity : std::array<iREAL, 3>{{0.0, 0.0, 0.0}};
		delta::contact::forces::setParams(contactParams);
	}

	//A zero mass makes deriveForces() divide by zero, so fail loudly here.
	int obstacles = 0;
	iREAL minMass = 1E99;
	for (std::size_t i = 0; i < particles.size(); i++)
	{
		if (particles[i].getIsObstacle()) { obstacles++; continue; }
		const iREAL mass = particles[i].getMass();
		if (!(mass > 0.0) || !std::isfinite(static_cast<double>(mass)))
		{
			std::cerr << "error: particle " << i << " has mass " << mass << std::endl;
			return 1;
		}
		if (mass < minMass) { minMass = mass; }
	}
	if (minMass == 1E99) minMass = 0.0;

	if (backendName == "amrex")
	{
		std::set<int> seenIds;
		for (std::size_t i = 0; i < particles.size(); ++i)
		{
			const int id = particles[i].getGlobalParticleId();
			if (!seenIds.insert(id).second)
			{
				std::cerr << "error: duplicate global body id " << id
						  << ": AMReX backend requires unique global ids" << std::endl;
				return 1;
			}
		}
	}

	std::cout << "loaded particles=" << particles.size()
			  << " spheres=" << (particles.size() - static_cast<std::size_t>(obstacles))
			  << " obstacles=" << obstacles
			  << " minMass=" << minMass << std::endl;

	/////////////////////////////////////////////////////////////////////////
	delta::core::data::Meta::Simulation simMeta;
	simMeta.plotScheme = delta::core::data::Meta::Plot::Never;
	simMeta.modelScheme = modelScheme;
	simMeta.overlapPreCheck = false;
	simMeta.dt = dt;
	simMeta.gravity = gravityEnabled;
	simMeta.gravityVector = gravity;
	simMeta.maxPrescribedRefinement = -1.0;
	simMeta.resolveContacts = true;
	if (backendName == "serial" && (gridModeExplicit || metaGridFromScenario))
	{
		simMeta.gridMode = static_cast<delta::core::data::Meta::GridMode>(metaGridModeFor(gridMode));
	}

	// Effective output settings: CLI flags override scenario output. Without an
	// output directory there is nowhere for frames/logs, so both default off.
	const std::string outDir = opts.outSet ? opts.out : (jsonScenario ? scenarioOutDir : std::string());
	int saveEvery = opts.saveEverySet ? opts.saveEvery : (jsonScenario ? scenarioSaveEvery : 0);
	int contactLogEvery = opts.contactLogEverySet
	                          ? opts.contactLogEvery
	                          : (jsonScenario ? scenarioContactLogEvery : 0);
	if (outDir.empty())
	{
		saveEvery = 0;
		contactLogEvery = 0;
	}
	else
	{
		mkdirRecursive(outDir);
	}

	std::string summaryPath;
	if (opts.summarySet) summaryPath = opts.summary;
	else if (!outDir.empty() && scenarioSummary) summaryPath = outDir + "/summary.json";
	if (!summaryPath.empty()) ensureParentDir(summaryPath);

	AmrexFinalizeGuard amrexGuard;
#ifdef DELTA_USE_AMREX
	if (backendName == "amrex")
	{
		char* amrexArgvStorage[2] = {const_cast<char*>(argv[0]), 0};
		int   amrexArgc         = 1;
		char** amrexArgv        = amrexArgvStorage;
		amrex::Initialize(amrexArgc, amrexArgv);
		amrexGuard.active = true;
	}
#endif

	auto backend = delta::app::makeBackend(backendName, particles, boundary, simMeta, gridMode, gridDt);
	if (!backend) { return 1; }
	const bool contactLogSupported = backend->contactLogSupported();

	std::cout << "particles=" << particles.size() << std::endl;
	std::cout << "backend=" << backendName << (backendName == "amrex" ? " mode=" + gridMode : "")
			  << std::endl;
	std::cout << "gravity=" << gravity[0] << " " << gravity[1] << " " << gravity[2] << std::endl;

	std::vector<std::string> frames;
	std::vector<std::string> contactLogs;
	auto writeFrame = [&](int step) {
		if (outDir.empty() || saveEvery <= 0) return;
		delta::core::io::writeParticleGeometryToVTK(outDir + "/", step, backend->records(), dt);
		frames.push_back("geometry_" + std::to_string(step) + ".vtu");
	};
	auto writeContacts = [&](int step) {
		if (outDir.empty() || contactLogEvery <= 0) return;
		const std::string file = "contacts_" + std::to_string(step) + ".json";
		backend->writeContactLog(outDir + "/" + file, step, static_cast<double>(step) * static_cast<double>(dt));
		contactLogs.push_back(file);
	};

	iREAL maxVelocity = 0.0;
	{
		std::vector<delta::core::data::ParticleRecord>& records = backend->records();
		for (std::size_t p = 0; p < records.size(); ++p)
		{
			delta::core::data::ParticleRecord& record = records[p];
			const iREAL speed = std::sqrt(record._linearVelocity[0]*record._linearVelocity[0] +
			                              record._linearVelocity[1]*record._linearVelocity[1] +
			                              record._linearVelocity[2]*record._linearVelocity[2]);
			if (std::isfinite(static_cast<double>(speed)) && speed > maxVelocity) maxVelocity = speed;
		}
	}

	if (saveEvery > 0) writeFrame(0);
	if (contactLogEvery > 0) writeContacts(0);

	iREAL maxForce = 0.0;
	std::size_t lastContacts = backend->contacts();
	bool finite = true;
	std::string errorMessage;

	for (int ii = 0; ii < steps; ii++)
	{
		backend->step();
		const int completedStep = ii + 1;

		bool stepFinite = true;
		int badParticle = -1;
		const char* badField = "";
		iREAL maxSpeed = 0.0;
		std::vector<delta::core::data::ParticleRecord>& records = backend->records();
		for (unsigned p = 0; p < records.size(); p++)
		{
			delta::core::data::ParticleRecord& record = records[p];
			const char* field = "";
			for (int d = 0; d < 3; d++)
			{
				if (!std::isfinite(record._centre[d])) { field = "centre"; }
				else if (!std::isfinite(record._centreOfMass[d])) { field = "centreOfMass"; }
				else if (!std::isfinite(record._linearVelocity[d])) { field = "linearVelocity"; }
				else if (!std::isfinite(record._angularVelocity[d])) { field = "angularVelocity"; }
			}
			for (int k = 0; k < 9 && field[0] == '\0'; k++)
			{
				if (!std::isfinite(record._orientation[k])) { field = "orientation"; }
			}
			if (field[0] != '\0' && badParticle < 0)
			{
				stepFinite = false; badParticle = static_cast<int>(p); badField = field;
			}
			iREAL speed = std::sqrt(record._linearVelocity[0]*record._linearVelocity[0]+
			                        record._linearVelocity[1]*record._linearVelocity[1]+
			                        record._linearVelocity[2]*record._linearVelocity[2]);
			if (std::isfinite(static_cast<double>(speed)) && speed > maxSpeed) { maxSpeed = speed; }
		}

		const iREAL stepForce = backend->maxForce();
		if (std::isfinite(static_cast<double>(stepForce)) && stepForce > maxForce) maxForce = stepForce;
		if (maxSpeed > maxVelocity) maxVelocity = maxSpeed;

		std::cout << "step " << ii
			 << " contacts=" << backend->contacts()
			 << " max|v|=" << maxSpeed
			 << " max|force|(per-step)=" << stepForce
			 << " finite=" << (stepFinite ? "yes" : "no");
		if (badParticle >= 0)
		{
			delta::core::data::ParticleRecord& record = records[static_cast<std::size_t>(badParticle)];
			std::cout << " firstNonFinite=" << badParticle << ":" << badField
					  << " obstacle=" << record.getIsObstacle()
					  << " centre=" << record._centre[0] << "," << record._centre[1] << "," << record._centre[2]
					  << " linear=" << record._linearVelocity[0] << "," << record._linearVelocity[1] << "," << record._linearVelocity[2]
					  << " angular=" << record._angularVelocity[0] << "," << record._angularVelocity[1] << "," << record._angularVelocity[2];
		}
		std::cout << std::endl;

		if (!stepFinite)
		{
			finite = false;
			errorMessage = "step " + std::to_string(completedStep) +
			               ": non-finite " + badField + " on particle " + std::to_string(badParticle);
			break;
		}

		lastContacts = backend->contacts();
		if (saveEvery > 0 && (completedStep % saveEvery == 0 || completedStep == steps))
			writeFrame(completedStep);
		if (contactLogEvery > 0 && (completedStep % contactLogEvery == 0 || completedStep == steps))
			writeContacts(completedStep);
	}

	const double wallTimeSeconds = std::chrono::duration_cast<std::chrono::duration<double> >(
		std::chrono::steady_clock::now() - startTime).count();
	if (!summaryPath.empty())
	{
		writeSummaryJson(summaryPath,
		                 finite ? "ok" : "failed",
		                 scenarioName,
		                 scenarioFile,
		                 backendName,
		                 gridMode,
		                 collisionModelName,
		                 static_cast<double>(dt),
		                 gridDt ? "grid" : "fixed",
		                 steps,
		                 seed,
		                 particles.size(),
		                 obstacles,
		                 lastContacts,
		                 static_cast<double>(maxForce),
		                 static_cast<double>(maxVelocity),
		                 finite,
		                 wallTimeSeconds,
		                 frames,
		                 frames.empty() ? std::string() : std::string("geometry.pvd"),
		                 contactLogSupported,
		                 contactLogs,
		                 errorMessage);
	}

	if (!finite)
	{
		std::cerr << "error: " << errorMessage << std::endl;
		backend.reset();
		return 1;
	}

	cout << "hello master" << endl;
	backend.reset();
	return 0;
}

int main(int argc, const char *argv[])
{
	try
	{
		return runDelta(argc, argv);
	}
	catch (const std::exception& e)
	{
		std::cerr << "error: " << e.what() << std::endl;
		return 1;
	}
	catch (...)
	{
		std::cerr << "error: unknown exception" << std::endl;
		return 1;
	}
}
