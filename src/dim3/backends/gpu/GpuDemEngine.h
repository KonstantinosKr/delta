/*
 * GPU DEM backend (OpenMP target offload backend). Supports spheres, convex
 * meshes via device GJK/EPA, and triangle-soup brute force.
 *
 * Enabled only when the build is configured with
 *   -DDELTA_ENABLE_GPU=ON -DDELTA_GPU_BACKEND=OPENMP
 * and compiled for the offload target; otherwise GpuDemEngine is not part of
 * the build and the existing serial/AMReX paths are unchanged.
 */
#ifndef DELTA_DIM3_BACKENDS_GPU_GPU_DEM_ENGINE_H_
#define DELTA_DIM3_BACKENDS_GPU_GPU_DEM_ENGINE_H_

#ifdef DELTA_ENABLE_GPU

#include <array>
#include <cstddef>
#include <vector>

#include "core/data/Meta.h"
#include "core/data/ParticleRecord.h"
#include "dim3/backends/gpu/GpuDemKernels.h"
#include "dim3/world/structure/Object.h"

namespace delta {
namespace gpu {

class GpuDemEngine
{
public:
	GpuDemEngine(
		std::vector<delta::world::structure::Object> particles,
		const std::array<iREAL, 6>& boundary,
		const delta::core::data::Meta::Simulation& meta);
	~GpuDemEngine();

	GpuDemEngine(const GpuDemEngine&) = delete;
	GpuDemEngine& operator=(const GpuDemEngine&) = delete;

	/* One explicit step: contact detection + persistent history, force/torque
	 * pass, and integration/position-orientation update. */
	void step();

	/* Copies device-resident particle state back into ParticleRecords and
	 * returns the records, matching the serial Engine accessor. */
	std::vector<delta::core::data::ParticleRecord>& getParticleRecords();

	/* Unique global-id particle pairs resolved by the last detection pass,
	 * matching serial Engine::getContactPairs() (shared global IDs collapse). */
	std::size_t contactPairCount() const { return static_cast<std::size_t>(_contactPairCount); }
	/* Raw contact points resolved this step (including manifold points; may
	 * exceed contactPairCount() when bodies share global IDs). */
	std::size_t contactCount() const { return static_cast<std::size_t>(_contactCount); }
	iREAL maxForceMagnitude() const { return _maxForce; }
	iREAL stepSize() const { return _dtCurrent; }

	static const char* backendName() { return DELTA_GPU_BACKEND_NAME; }

private:
	void enterDeviceData();
	void exitDeviceData();
	/* Grow contact/prev buffers in place if a pass needs more contacts. */
	void ensureContactCapacity(int needed);

	int _n;
	int _pairCount;
	int _model;
	int _geomCount;
	int _contactCapacity;
	int _contactCount;
	int _contactPairCount;
	int _prevCount;
	iREAL _configuredDt;
	iREAL _dtCurrent;
	iREAL _maxForce;
	bool _resolveContacts;
	bool _deviceDataActive;
	std::array<iREAL, 6> _boundary;
	std::array<iREAL, 3> _gravity;

	std::vector<GpuParticle> _p;
	std::vector<GpuPoint> _geom;
	std::vector<GpuContact> _c;
	std::vector<GpuPrevContact> _prev;
	std::vector<int> _pairI;
	std::vector<int> _pairJ;
	std::vector<int> _pairContactCount;
	std::vector<int> _offset;
	std::vector<int> _contactGidLow;
	std::vector<int> _contactGidHigh;
	std::vector<delta::core::data::ParticleRecord> _records;
};

}  // namespace gpu
}  // namespace delta

#endif  // DELTA_ENABLE_GPU
#endif  // DELTA_DIM3_BACKENDS_GPU_GPU_DEM_ENGINE_H_
