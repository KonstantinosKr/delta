# Results

No benchmark numbers are currently published. The earlier tables in this file
were produced by experiment binaries and a `tools/verify.sh` that no longer
exist; they were marked stale and removed rather than kept next to the current
tree.

Current reproducible baseline:

- Serial build (`CMAKE_BUILD_TYPE=Release`, `DELTA_USE_AMREX=OFF`, OpenMP on):
  **15/15 ctest pass**.
- Benchmarks were intentionally not run in the development container. To
  regenerate performance numbers, repair `tools/bench/verify.sh` (it still
  references removed `contact_dem` binaries), run on a dedicated benchmark
  machine, and record ms/step, candidate pairs, narrowphase fallback rates and
  wall time per collision model/mode.
- `docs/PARALLEL-PLAN.md` keeps the historical OpenMP measurements that were
  actually taken (they predate the Verlet broadphase cache and convex/BVH
  additions).
