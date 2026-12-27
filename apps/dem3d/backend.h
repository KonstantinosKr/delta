/*
 * The step-loop contract this app needs from a 3D engine: one step, one record
 * snapshot, two diagnostics. It exists so main() does not #ifdef around the two
 * engines -- no physics lives here.
 *
 * shortcut: app-local adapter, promote to src/core/backend.h when a third
 * backend or a second consumer (test/app) needs the same contract.
 */
#ifndef DELTA_APPS_DEM3D_BACKEND_H_
#define DELTA_APPS_DEM3D_BACKEND_H_

#include <array>
#include <cstddef>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/data/Meta.h"
#include "core/data/ParticleRecord.h"
#include "dim3/io/contact_log.h"
#include "dim3/backends/serial/Engine.h"
#include "dim3/world/structure/Object.h"
#ifdef DELTA_USE_AMREX
#include "dim3/backends/amrex/DemAmrexEngine.h"
#endif
#ifdef DELTA_ENABLE_GPU
#include "dim3/backends/gpu/GpuDemEngine.h"
#endif

namespace delta {
namespace app {

class Backend
{
public:
	virtual ~Backend() {}

	virtual void step() = 0;
	// Non-const: both engines' record accessors are non-const-qualified.
	virtual std::vector<delta::core::data::ParticleRecord>& records() = 0;
	virtual std::size_t contacts() = 0;
	virtual iREAL maxForce() = 0;

	/* Optional contact-log snapshot. Backends that cannot expose their active
	 * collision list keep the default and write supported:false/empty contacts. */
	virtual bool contactLogSupported() const { return false; }
	virtual void writeContactLog(const std::string& path, int step, double time)
	{
		std::vector<delta::core::io::ContactLogEntry> empty;
		delta::core::io::writeContactLog(path, step, time, false, empty);
	}
};

/* The serial Engine: owns its state, no global initialisation required. */
class SerialBackend : public Backend
{
public:
	SerialBackend(std::vector<delta::world::structure::Object> particles,
				  const std::array<iREAL, 6>& boundary,
				  const delta::core::data::Meta::Simulation& meta)
		: _engine(std::move(particles), boundary, meta) {}

	void step() { _engine.iterate(); }

	std::vector<delta::core::data::ParticleRecord>& records()
	{
		return _engine.getParticleRecords();
	}
	std::size_t contacts() { return _engine.getContactPairs().size(); }
	iREAL maxForce() { return _engine.getMaxForceMagnitude(); }

	bool contactLogSupported() const { return true; }
	void writeContactLog(const std::string& path, int step, double time)
	{
		const std::vector<delta::core::io::ContactLogEntry> entries =
			delta::core::io::collectContacts(_engine.getActiveCollisions(),
			                                 _engine.getParticleRecords());
		delta::core::io::writeContactLog(path, step, time, true, entries);
	}

private:
	delta::core::Engine _engine;
};

#ifdef DELTA_USE_AMREX
/*
 * The AMReX backend. amrex::Initialize() must already have been called, and the
 * object must be destroyed before amrex::Finalize().
 *
 * Its container carries one position per particle, so the initial state comes
 * from the serial engine: that is what makes _centre and _centreOfMass agree
 * bit for bit, which the container requires.
 */
class AmrexBackend : public Backend
{
public:
	AmrexBackend(std::vector<delta::world::structure::Object> particles,
				 const std::array<iREAL, 6>& boundary,
				 const delta::core::data::Meta::Simulation& meta,
				 delta::core::parallel::DemParallelConfig config)
		: _meta(meta)
	{
		delta::core::Engine seed(particles, boundary, meta);
		_state = seed.getParticleRecords();
		_engine.reset(new delta::core::parallel::DemAmrexEngine(_state, config));
		_engine->syncTo(_state);
		if (!_engine->sizingIsSound())
		{
			std::cerr << "amrex backend: unsound neighbour sizing: "
					  << _engine->sizingDiagnostic() << std::endl;
		}
	}

	void step()
	{
		/* Gate on meta.gravity, matching the serial Engine: gravityVector is
		 * ignored when gravity is off. */
		const std::array<iREAL, 3> zero = {{0.0, 0.0, 0.0}};
		_engine->step(_meta.dt, _meta.gravity ? _meta.gravityVector : zero);
		_engine->syncTo(_state);
	}

	std::vector<delta::core::data::ParticleRecord>& records() { return _state; }
	std::size_t contacts() { return static_cast<std::size_t>(_engine->contactPairCount()); }
	iREAL maxForce() { return _engine->maxForceMagnitude(); }

private:
	delta::core::data::Meta::Simulation                      _meta;
	std::vector<delta::core::data::ParticleRecord>            _state;
	std::unique_ptr<delta::core::parallel::DemAmrexEngine>    _engine;
};
#endif


#ifdef DELTA_ENABLE_GPU
/* Sphere-only OpenMP-target offloaded backend (GPU-resident plain arrays). */
class GpuBackend : public Backend
{
public:
	GpuBackend(std::vector<delta::world::structure::Object> particles,
			   const std::array<iREAL, 6>& boundary,
			   const delta::core::data::Meta::Simulation& meta)
		: _engine(std::move(particles), boundary, meta) {}

	void step() { _engine.step(); }

	std::vector<delta::core::data::ParticleRecord>& records()
	{
		return _engine.getParticleRecords();
	}
	std::size_t contacts() { return _engine.contactPairCount(); }
	iREAL maxForce() { return _engine.maxForceMagnitude(); }

private:
	delta::gpu::GpuDemEngine _engine;
};
#endif

/*
 * Names: "serial" (always), "amrex" (only when configured with
 * -DDELTA_USE_AMREX=ON). Returns nullptr for an unknown or unbuilt name and
 * explains why on stderr.
 */
inline std::unique_ptr<Backend> makeBackend(const std::string& name,
											std::vector<delta::world::structure::Object> particles,
											const std::array<iREAL, 6>& boundary,
											const delta::core::data::Meta::Simulation& meta,
											const std::string& gridMode = "nogrid",
											bool gridDt = false)
{
	if (name == "serial")
	{
		if (gridDt)
		{
			std::cerr << "--dt-source grid is only supported by the amrex backend; ignoring"
					  << std::endl;
		}
		return std::unique_ptr<Backend>(new SerialBackend(std::move(particles), boundary, meta));
	}
	if (name == "gpu")
	{
#ifdef DELTA_ENABLE_GPU
		if (gridDt)
		{
			std::cerr << "--dt-source grid is only supported by the amrex backend; ignoring"
					  << std::endl;
		}
		(void)gridMode;
		try
		{
			return std::unique_ptr<Backend>(
				new GpuBackend(std::move(particles), boundary, meta));
		}
		catch (const std::exception& e)
		{
			std::cerr << "gpu backend: " << e.what() << std::endl;
			return std::unique_ptr<Backend>();
		}
#else
		(void)gridMode;
		(void)gridDt;
		std::cerr << "backend 'gpu' is not compiled in; configure with -DDELTA_ENABLE_GPU=ON "
				  << "-DDELTA_GPU_BACKEND=OPENMP" << std::endl;
		return std::unique_ptr<Backend>();
#endif
	}
	if (name == "amrex")
	{
#ifdef DELTA_USE_AMREX
		delta::core::parallel::DemParallelConfig config;
		config.dynamicDt = gridDt;
		/* The incoming step carries the explicit-stability limit of the contact
		 * spring, so the controller may only tighten it, never relax it. */
		config.dtState.dt    = meta.dt;
		config.dtState.dtMax = meta.dt;
		/* dtMin keeps the SPEC 3 default (1e-4); effectiveMin clamps it to dtMax. */
		if (gridMode == "regular")       {config.mode = delta::core::parallel::GridMode::Regular;}
		else if (gridMode == "adaptive")  {config.mode = delta::core::parallel::GridMode::Adaptive;}
		else if (gridMode == "reluctant") {config.mode = delta::core::parallel::GridMode::Reluctant;}
		else if (gridMode != "nogrid")
		{
			std::cerr << "unknown --mode '" << gridMode << "' (nogrid|regular|adaptive|reluctant)" << std::endl;
			return std::unique_ptr<Backend>();
		}
		if (config.dynamicDt &&
			(config.mode == delta::core::parallel::GridMode::NoGrid ||
			 config.mode == delta::core::parallel::GridMode::Regular))
		{
			std::cerr << "amrex backend: --dt-source grid requires --mode adaptive|reluctant "
					  << "(mode '" << gridMode << "' has no hierarchy controller)" << std::endl;
			return std::unique_ptr<Backend>();
		}
		return std::unique_ptr<Backend>(
			new AmrexBackend(std::move(particles), boundary, meta, config));
#else
		(void)gridMode;
		(void)gridDt;
		std::cerr << "backend 'amrex' is not compiled in; configure with -DDELTA_USE_AMREX=ON"
				  << std::endl;
		return std::unique_ptr<Backend>();
#endif
	}
	std::cerr << "unknown --backend '" << name << "' (serial|amrex|gpu)" << std::endl;
	return std::unique_ptr<Backend>();
}

}  // namespace app
}  // namespace delta

#endif /* DELTA_APPS_DEM3D_BACKEND_H_ */
