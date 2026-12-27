#include <stdio.h>
#include <cmath>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#include <array>
#include <iostream>
#include "core/delta.h"
#include "dim3/backends/serial/Engine.h"
#include "core/io/read.h"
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
		  << "                           engine to run (default serial; gpu needs DELTA_ENABLE_GPU)\n"
		  << "  --mode nogrid|regular|adaptive|reluctant\n"
		  << "                           broadphase grid (applies to serial and amrex)\n"
		  << "  --collision-model sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid|hybrid2d\n"
		  << "                           contact model (default sphere; amrex: sphere only; gpu: sphere|convex|bruteforce)\n"
		  << "  --dt-source fixed|grid  fixed meta.dt or chapter-7 controller (default fixed)\n"
		  << "  --scenario auto|diagonal|two-particles-crash-diagonal\n"
		  << "                           auto: hopper.mbfcp if present else 10^3 sphere pile;\n"
		  << "                           gpu auto: sphere model uses the 10^3 sphere pile;\n"
		  << "                           convex/bruteforce use two-granulate diagonal meshes;\n"
		  << "                           diagonal: thesis 7.3 two-body diagonal collision;\n"
		  << "                           two-particles-crash-diagonal: accepted alias of diagonal\n"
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
	int side, iREAL radius, iREAL epsilon)
{
	std::vector<delta::world::structure::Object> particles;
	std::mt19937 rng(42);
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

int main(int argc, const char *argv[]) {

	std::vector<delta::world::structure::Object> particles;

	bool isSphere = true;
	int meshDensity = 20;
	iREAL epsilon = 0.01;
	std::array<iREAL, 3> gravity = {0.0, 0.0, 0.0};

	//Which 3D engine drives the loop: "serial" (always built) or "amrex"
	//(needs -DDELTA_USE_AMREX=ON).
	std::string backendName = "serial";
	//Broadphase grid of the amrex backend: "nogrid" (uniform) or "regular"
	//(refined to the smallest body).
	std::string gridMode = "nogrid";
	//"fixed" keeps simMeta.dt; "grid" lets the chapter-7 controller pick the step.
	bool gridDt = false;
	//"auto" keeps the historical hopper-file-or-pile behaviour.
	std::string scenarioName = "auto";
	//Contact model selected by --collision-model.
	std::string collisionModelName = "sphere";
	bool applyScenarioContact = false;
	bool modeSet = false;
	for(int a=1; a<argc; a++)
	{
		const std::string flag = argv[a];
		if(flag == "-h" || flag == "--help")
		{
			printUsage(argv[0]);
			return 0;
		}
		if(flag == "--apply-scenario-contact")
		{
			applyScenarioContact = true;
			continue;
		}
		if(flag == "--backend" || flag == "--mode" ||
		   flag == "--dt-source" || flag == "--scenario" ||
		   flag == "--collision-model")
		{
			if(a + 1 >= argc)
			{
				std::cerr << flag << " requires a value" << std::endl;
				return 2;
			}
			const std::string value = argv[++a];
			if(flag == "--backend")
			{
				backendName = value;
			}
			else if(flag == "--mode")
			{
				gridMode = value;
				modeSet = true;
			}
			else if(flag == "--dt-source")
			{
				if(value == "grid") {gridDt = true;}
				else if(value == "fixed") {gridDt = false;}
				else
				{
					std::cerr << "invalid --dt-source '" << value
							  << "' (expected fixed or grid)" << std::endl;
					return 2;
				}
			}
			else if(flag == "--collision-model")
			{
				collisionModelName = value;
			}
			else {scenarioName = value;}
			continue;
		}
		std::cerr << "unknown flag '" << flag << "'" << std::endl;
		printUsage(argv[0]);
		return 2;
	}

	if(backendName != "serial" && backendName != "amrex" && backendName != "gpu")
	{
		std::cerr << "unknown --backend '" << backendName << "' (serial|amrex|gpu)" << std::endl;
		return 2;
	}
	if(gridMode != "nogrid" && gridMode != "regular" &&
	   gridMode != "adaptive" && gridMode != "reluctant")
	{
		std::cerr << "unknown --mode '" << gridMode
				  << "' (nogrid|regular|adaptive|reluctant)" << std::endl;
		return 2;
	}
	if(scenarioName != "auto" && scenarioName != "diagonal" &&
	   scenarioName != "two-particles-crash-diagonal")
	{
		std::cerr << "unknown --scenario '" << scenarioName
				  << "' (auto|diagonal|two-particles-crash-diagonal)" << std::endl;
		return 2;
	}

	delta::core::data::Meta::CollisionModel modelScheme =
		delta::core::data::Meta::CollisionModel::Sphere;
	if(collisionModelName == "sphere")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::Sphere;
	}
	else if(collisionModelName == "convex")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::Convex;
	}
	else if(collisionModelName == "bruteforce")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::BruteForce;
	}
	else if(collisionModelName == "penalty")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::Penalty;
	}
	else if(collisionModelName == "penalty-boundary-aware" ||
	        collisionModelName == "penaltyboundaryaware")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::PenaltyBoundaryAware;
	}
	else if(collisionModelName == "hybrid")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs;
	}
	else if(collisionModelName == "hybrid2d" || collisionModelName == "hybrid-2d")
	{
		modelScheme = delta::core::data::Meta::CollisionModel::Hybrid2d;
	}
	else if(collisionModelName == "hybridbatches")
	{
		/* deprecated: HybridOnBatches is a duplicate of hybridWithPerTriangleFallBack
		 * (docs/ARCHITECTURE.md, Hybrid duplicates). */
		std::cerr << "warning: --collision-model hybridbatches is a duplicate of hybrid" << std::endl;
		modelScheme = delta::core::data::Meta::CollisionModel::HybridOnTrianglePairs;
	}
	else
	{
		std::cerr << "unknown --collision-model '" << collisionModelName
				  << "' (sphere|convex|bruteforce|penalty|penalty-boundary-aware|hybrid|hybrid2d)" << std::endl;
		return 2;
	}
	if(backendName == "amrex" &&
	   modelScheme != delta::core::data::Meta::CollisionModel::Sphere)
	{
		std::cerr << "--backend amrex supports only --collision-model sphere" << std::endl;
		return 2;
	}
	if(backendName == "gpu" &&
	   modelScheme != delta::core::data::Meta::CollisionModel::Sphere &&
	   modelScheme != delta::core::data::Meta::CollisionModel::Convex &&
	   modelScheme != delta::core::data::Meta::CollisionModel::BruteForce)
	{
		std::cerr << "--backend gpu supports --collision-model sphere|convex|bruteforce" << std::endl;
		return 2;
	}

	bool amrexInitialised = false;
#ifdef DELTA_USE_AMREX
	//AMReX is initialised globally and torn down after the engine is gone. It
	//only sees the program name, so our own flags never reach its ParmParse.
	char* amrexArgvStorage[2] = {const_cast<char*>(argv[0]), 0};
	int   amrexArgc         = 1;
	char** amrexArgv        = amrexArgvStorage;
	if(backendName == "amrex")
	{
		amrex::Initialize(amrexArgc, amrexArgv);
		amrexInitialised = true;
	}
#else
	(void)amrexInitialised;
#endif

	const std::string hopperFile = delta::core::io::inputPath("hopper.mbfcp");
	const bool diagonalScenario =
		(scenarioName == "diagonal" || scenarioName == "two-particles-crash-diagonal");
	//GPU auto cannot load the hopper.mbfcp (mixed sphere + meshed obstacles).
	//Sphere model keeps the 10^3 sphere pile; mesh models switch to the
	//two-granulate diagonal mesh scene.
	const bool gpuMeshAuto = (backendName == "gpu" && !diagonalScenario &&
	                          modelScheme != delta::core::data::Meta::CollisionModel::Sphere);
	const bool gpuSpherePile = (backendName == "gpu" && !diagonalScenario &&
	                            modelScheme == delta::core::data::Meta::CollisionModel::Sphere);
	const bool useDiagonal = diagonalScenario || gpuMeshAuto;
	if(gpuMeshAuto)
	{
		std::cout << "gpu backend: mesh model; using two-granulate diagonal scenario instead of hopper.mbfcp" << std::endl;
	}
	else if(gpuSpherePile)
	{
		std::cout << "gpu backend: using 10^3 sphere pile instead of hopper.mbfcp" << std::endl;
	}
	std::ifstream hopper;
	if(!useDiagonal && !gpuSpherePile)
	{
		hopper.open(hopperFile.c_str());
	}
	if(!useDiagonal && !gpuSpherePile && hopper.good())
	{
		hopper.close();
		//The mbfcp file carries no contact epsilon. The contact model's rest gap
		//is epsilonA+epsilonB, so epsilon must stay well below the 0.02 radius:
		//the hopper is a 0.04-spaced (tangent) lattice, and a large epsilon makes
		//that lattice start 2*epsilon compressed, releasing the springs in one
		//step. 0.002 keeps the reach (0.044) above the 0.04 neighbour spacing
		//while staying a tenth of a radius (6 face-neighbours per sphere).
		epsilon = 0.002;
		delta::core::io::Scenario scenario = delta::core::io::readmbfcp(hopperFile, particles, epsilon);
		gravity = scenario.gravity;
		std::cout << "surface: friction=" << scenario.surface.friction
				  << " spring=" << scenario.surface.spring
				  << " dashpot=" << scenario.surface.dashpot
				  << " | bulk: density=" << scenario.bulk.density
				  << " young=" << scenario.bulk.young
				  << " poisson=" << scenario.bulk.poisson << std::endl;

		//--apply-scenario-contact makes the file authoritative instead of only
		//reported. Off by default: a file whose SPRING differs from the old
		//compiled-in 2E5 changes every trajectory, so that is opt-in.
		if(applyScenarioContact)
		{
			delta::core::ContactParams params;   // defaults = old macros
			if(scenario.surface.spring > 0.0)  {params.spring = scenario.surface.spring;}
			//-1 is the file's "not given", and the ratio is dimensionless while
			//the file's DASHPOT is a coefficient. Only take it when it is a
			//plausible ratio, otherwise a raw coefficient would over-damp by
			//orders of magnitude.
			if(scenario.surface.dashpot >= 0.0 && scenario.surface.dashpot <= 1.0)
			{
				params.dashpot = scenario.surface.dashpot;
			}
			if(scenario.surface.friction > 0.0) {params.friction = scenario.surface.friction;}
			/* Phase 3 optional calibrated inputs. A scenario without them is
			 * byte-for-byte the old behavior; Young's modulus derives k_n only
			 * when SPRING is absent (<= 0) and a body size is available. */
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
	}
	else if(useDiagonal)
	{
		const bool sphereBodies =
			(backendName == "gpu")
				? (modelScheme == delta::core::data::Meta::CollisionModel::Sphere)
				: true;
		delta::world::scenarios::twoParticlesCrashDiagonal(
			particles, sphereBodies, meshDensity, epsilon);
		gravity = {0.0, 0.0, 0.0};
	}
	else
	{
		particles = makeSpherePile(10, 0.02, epsilon);
	}

	//A zero mass makes deriveForces() divide by zero, so fail loudly here.
	int obstacles = 0;
	iREAL minMass = 1E99;
	for(size_t i=0; i<particles.size(); i++)
	{
		if(particles[i].getIsObstacle()) {obstacles++;}
		iREAL mass = particles[i].getMass();
		if(!(mass > 0.0) || !std::isfinite(mass))
		{
			std::cerr << "particle " << i << " has mass " << mass << std::endl;
			return 1;
		}
		if(mass < minMass) {minMass = mass;}
	}

	std::cout << "loaded particles=" << particles.size()
			  << " spheres=" << (particles.size()-obstacles)
			  << " obstacles=" << obstacles
			  << " minMass=" << minMass << std::endl;

	/////////////////////////////////////////////////////////////////////////
	delta::core::data::Meta::Simulation simMeta;

	simMeta.plotScheme = delta::core::data::Meta::Plot::Never;
	simMeta.modelScheme = modelScheme;
	simMeta.overlapPreCheck = false;
	//Explicit Euler with SSPRING = 2e5 and ~100 contacts per sphere: the
	//per-particle stiffness sets dt <~ 1e-5, above that the pile blows up (still
	//finite, just wrong).
	simMeta.dt = 0.00001;
	simMeta.gravity = (gravity[0] != 0.0 || gravity[1] != 0.0 || gravity[2] != 0.0);
	simMeta.gravityVector = gravity;
	simMeta.maxPrescribedRefinement = -1.0;
	simMeta.resolveContacts = true;
	if(backendName == "serial" && modeSet)
	{
		if(gridMode == "nogrid") {simMeta.gridMode = delta::core::data::Meta::GridNoGrid;}
		else if(gridMode == "regular") {simMeta.gridMode = delta::core::data::Meta::GridRegular;}
		else if(gridMode == "adaptive") {simMeta.gridMode = delta::core::data::Meta::GridAdaptive;}
		else if(gridMode == "reluctant") {simMeta.gridMode = delta::core::data::Meta::GridReluctant;}
	}

	std::array<iREAL, 6> boundary = {{ 0.0, 0.0, 0.0, 1.0, 1.0, 1.0 }};

	auto backend = delta::app::makeBackend(backendName, particles, boundary, simMeta, gridMode, gridDt);
	if(!backend) {return 1;}

	std::cout << "particles=" << particles.size() << std::endl;
	std::cout << "backend=" << backendName << (backendName == "amrex" ? " mode=" + gridMode : "")
			  << std::endl;
	std::cout << "gravity=" << gravity[0] << " " << gravity[1] << " " << gravity[2] << std::endl;

	const int steps = 10;
	for (int ii = 0; ii < steps; ii++) {
		backend->step();

		//Positions/velocities must stay finite; getMaxForceMagnitude() is the
		//max|force| is the per-step peak reported by deriveForces().
		bool finite = true;
		int badParticle = -1;
		const char* badField = "";
		iREAL maxSpeed = 0.0;
		std::vector<delta::core::data::ParticleRecord>& records = backend->records();
		for(unsigned p=0; p<records.size(); p++)
		{
			delta::core::data::ParticleRecord& record = records[p];
			const char* field = "";
			for(int d=0; d<3; d++)
			{
				if(!std::isfinite(record._centre[d])) {field = "centre";}
				else if(!std::isfinite(record._linearVelocity[d])) {field = "linearVelocity";}
				else if(!std::isfinite(record._angularVelocity[d])) {field = "angularVelocity";}
			}
			if(field[0] != '\0' && badParticle < 0) {finite = false; badParticle = p; badField = field;}
			iREAL speed = std::sqrt(record._linearVelocity[0]*record._linearVelocity[0]+record._linearVelocity[1]*record._linearVelocity[1]+record._linearVelocity[2]*record._linearVelocity[2]);
			if(std::isfinite(speed) && speed > maxSpeed) {maxSpeed = speed;}
		}

		std::cout << "step " << ii
			 << " contacts=" << backend->contacts()
			 << " max|v|=" << maxSpeed
			 << " max|force|(per-step)=" << backend->maxForce()
			 << " finite=" << (finite ? "yes" : "no");
		if(badParticle >= 0)
		{
			delta::core::data::ParticleRecord& record = records[badParticle];
			std::cout << " firstNonFinite=" << badParticle << ":" << badField
					  << " obstacle=" << record.getIsObstacle()
					  << " centre=" << record._centre[0] << "," << record._centre[1] << "," << record._centre[2]
					  << " linear=" << record._linearVelocity[0] << "," << record._linearVelocity[1] << "," << record._linearVelocity[2]
					  << " angular=" << record._angularVelocity[0] << "," << record._angularVelocity[1] << "," << record._angularVelocity[2];
		}
		std::cout << std::endl;

		if(!finite) {return 1;}
	}

	//The AMReX container and its grid must go before amrex::Finalize().
	backend.reset();
#ifdef DELTA_USE_AMREX
	if(amrexInitialised) {amrex::Finalize();}
#endif

	cout << "hello master" << endl;
}
