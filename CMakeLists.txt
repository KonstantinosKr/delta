cmake_minimum_required(VERSION 3.20)
project(delta LANGUAGES C CXX)

# --- Layout -----------------------------------------------------------------
#   src/                backend-agnostic core + backends/{serial,amrex}
#   apps/               entry points (one main.cpp per app)
#   tests/              one executable per suite
#   tests/thesis/       thesis reference implementation (opt-in, not linked)
#   docs/               design notes and the measured morphology results
#   tools/              bootstrap and benchmark scripts
#   third_party/        vendored AMReX install (git-ignored, tools/build_amrex.sh)

# Vendored AMReX, if it was built (tools/build_amrex.sh).
list(APPEND CMAKE_PREFIX_PATH
     "${PROJECT_SOURCE_DIR}/third_party/amrex-install")
find_package(AMReX CONFIG QUIET)

# AMReX is the parallel backend, not an optional extra: default on whenever an
# install is found, so a machine without one builds serial-only instead of
# failing. -DDELTA_USE_AMREX=OFF still forces the serial build.
option(DELTA_USE_AMREX "Build the AMReX-backed backend" ${AMReX_FOUND})
option(DELTA_BUILD_AMREX_CONTACT "Build the thesis reference implementation in tests/thesis" OFF)
option(DELTA_ENABLE_AVX2 "Compile the penalty block solver with AVX2 (4-wide, requires AVX2 CPU)" OFF)
option(DELTA_ENABLE_GPU "Build the offloaded sphere-only GPU DEM backend" OFF)
set(DELTA_GPU_BACKEND "OPENMP" CACHE STRING "GPU backend implementation (OPENMP target offload)")
set_property(CACHE DELTA_GPU_BACKEND PROPERTY STRINGS OPENMP)
string(TOUPPER "${DELTA_GPU_BACKEND}" DELTA_GPU_BACKEND_UPPER)
if(DELTA_ENABLE_GPU AND NOT DELTA_GPU_BACKEND_UPPER STREQUAL "OPENMP")
  message(FATAL_ERROR
    "DELTA_GPU_BACKEND='${DELTA_GPU_BACKEND}' is not supported; valid backend: OPENMP")
endif()

if(DELTA_USE_AMREX)
  # AMReX headers need C++17 and its particle machinery needs C++20.
  set(CMAKE_CXX_STANDARD 20)
elseif(DELTA_ENABLE_GPU)
  # The GPU backend stays portable C++17.
  set(CMAKE_CXX_STANDARD 17)
else()
  set(CMAKE_CXX_STANDARD 14)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# VTK is optional. frame_staging has two emitters for the .vtu format: the VTK
# one (used when the library is found) and a hand-written ascii one that is
# always available. Only the VTK writer needs the library, so a machine without
# it can still build every target and produce frames.
#
# Only what the code uses. The old list also pulled IOImport/IOExport, which
# transitively require RenderingCore/FiltersCore - whole subsystems nothing here
# instantiates. Keep this narrow or a from-source VTK build needs OpenGL too.
find_package(VTK QUIET COMPONENTS
  CommonCore CommonDataModel IOLegacy IOXML)
# assimp is optional. STL - the only mesh format the repo ships - is read by
# hand in core/io/read.cpp; assimp is only reached for other formats (OBJ, PLY,
# DAE from Blender). Without it, readPartGeometry() says so for a non-STL.
find_package(assimp QUIET)

# The 2D solver is plain C++ and must stay buildable without VTK, so it is its
# own target and delta3d_core takes a recursive glob minus dim2. The 3D IO does
# not depend on dim2 and dim2 only reaches core/io/FrameStaging.h, which is
# header-only VTK-free, so excluding it is safe in both directions.
file(GLOB_RECURSE DELTA2D_SOURCES CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/src/dim2/*.cpp")
file(GLOB_RECURSE DELTA3D_SOURCES CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/src/*.cpp")
if(NOT DELTA_USE_AMREX)
  # AMReX-only engine file stays out of the serial build; GridHierarchy.h/.cpp
  # (serial grid-mode broadphase) and DtController.h/.cpp (pure arithmetic,
  # also exercised by the serial dt_controller ctest) have no AMReX dependency.
  list(FILTER DELTA3D_SOURCES EXCLUDE REGEX "/dim3/backends/amrex/DemAmrexEngine\\.cpp$")
endif()
if(NOT DELTA_ENABLE_GPU)
  # The GPU backend (and its OpenMP target regions) is compiled only when the
  # switch is ON; the OFF build keeps the existing CPU source set unchanged.
  list(FILTER DELTA3D_SOURCES EXCLUDE REGEX "/dim3/backends/gpu/.*\\.cpp$")
endif()
list(REMOVE_ITEM DELTA3D_SOURCES ${DELTA2D_SOURCES})
# The writer is VTK-dependent and is compiled into delta2d_io below; the
# glob above would otherwise drag it into the "VTK-free" 2D solver.
list(FILTER DELTA2D_SOURCES EXCLUDE REGEX "/dim2/Dem2DWrite\\.cpp$")

# VTK-free 2D solver: Vec2 + Dem2D.cpp, no writer, no VTK, no assimp.
add_library(delta2d_core STATIC ${DELTA2D_SOURCES})
target_compile_definitions(delta2d_core PUBLIC iREAL=double)
target_include_directories(delta2d_core PUBLIC ${PROJECT_SOURCE_DIR}/src)

add_library(delta3d_core STATIC ${DELTA3D_SOURCES})
target_compile_definitions(delta3d_core PUBLIC iREAL=double byteAlignment=32)
#Scenario assets (hopper.mbfcp, *.STL) sit at the repo root; pin the path so the
#binaries run from any cwd instead of only from build/.
target_compile_definitions(delta3d_core PUBLIC DELTA_INPUT_DIR="${PROJECT_SOURCE_DIR}/input/dim3")
target_include_directories(delta3d_core PUBLIC ${PROJECT_SOURCE_DIR}/src)
#Optional provenance strings embedded in summary.json (fallback dev/unknown).
set(DELTA_BUILD_VERSION "" CACHE STRING "Build version string written to summary.json")
set(DELTA_GIT_COMMIT "" CACHE STRING "Git commit hash written to summary.json")
if(DELTA_BUILD_VERSION)
  target_compile_definitions(delta3d_core PUBLIC DELTA_BUILD_VERSION="${DELTA_BUILD_VERSION}")
endif()
if(DELTA_GIT_COMMIT)
  target_compile_definitions(delta3d_core PUBLIC DELTA_GIT_COMMIT="${DELTA_GIT_COMMIT}")
endif()
if(DELTA_ENABLE_AVX2)
  set_source_files_properties("${PROJECT_SOURCE_DIR}/src/dim3/contact/detection/penalty.cpp"
    PROPERTIES COMPILE_OPTIONS "-mavx2" COMPILE_DEFINITIONS "DELTA_ENABLE_AVX2=1")
endif()

if(VTK_FOUND)
  target_compile_definitions(delta3d_core PUBLIC DELTA_HAVE_VTK)
  target_link_libraries(delta3d_core PUBLIC ${VTK_LIBRARIES})
else()
  message(STATUS "VTK not found: building with the ascii .vtu emitter only")
endif()

# --- OpenMP: multicore contact kernels -------------------------------------
# Optional, like VTK and assimp. Without it every parallel region compiles out
# and the solver is the scalar loop it was before (src/core/Parallel.h).
option(DELTA_ENABLE_OPENMP "Build the contact kernels with OpenMP" ON)
if(DELTA_ENABLE_OPENMP)
  find_package(OpenMP QUIET COMPONENTS CXX)
  if(OpenMP_CXX_FOUND)
    target_link_libraries(delta3d_core PUBLIC OpenMP::OpenMP_CXX)
    target_compile_definitions(delta3d_core PUBLIC DELTA_HAVE_OPENMP=1)
    message(STATUS "OpenMP: enabled (target OpenMP::OpenMP_CXX)")
  else()
    # AppleClang ships no libomp and CMake's FindOpenMP does not look in the
    # MacPorts/Homebrew prefixes, so wire the runtime up by hand.
    find_path(DELTA_LIBOMP_INCLUDE omp.h HINTS /opt/local/include/libomp /opt/homebrew/opt/libomp/include)
    find_library(DELTA_LIBOMP_LIBRARY NAMES omp HINTS /opt/local/lib/libomp /opt/homebrew/opt/libomp/lib)
    if(DELTA_LIBOMP_INCLUDE AND DELTA_LIBOMP_LIBRARY)
      get_filename_component(DELTA_LIBOMP_DIR "${DELTA_LIBOMP_LIBRARY}" DIRECTORY)
      target_include_directories(delta3d_core PUBLIC ${DELTA_LIBOMP_INCLUDE})
      target_compile_options(delta3d_core PUBLIC -Xpreprocessor -fopenmp)
      target_link_libraries(delta3d_core PUBLIC "${DELTA_LIBOMP_LIBRARY}")
      target_link_options(delta3d_core PUBLIC "LINKER:-rpath,${DELTA_LIBOMP_DIR}")
      target_compile_definitions(delta3d_core PUBLIC DELTA_HAVE_OPENMP=1)
      message(STATUS "OpenMP: enabled (${DELTA_LIBOMP_LIBRARY})")
    else()
      message(STATUS "OpenMP not found: contact kernels stay single-threaded")
    endif()
  endif()
endif()
if(DELTA_ENABLE_GPU)
  if(NOT DELTA_ENABLE_OPENMP)
    message(FATAL_ERROR "DELTA_ENABLE_GPU=ON requires DELTA_ENABLE_OPENMP=ON")
  endif()
  if(NOT OpenMP_CXX_FOUND AND NOT DELTA_LIBOMP_LIBRARY)
    message(FATAL_ERROR "DELTA_ENABLE_GPU=ON requires an OpenMP compiler/runtime")
  endif()
  target_compile_definitions(delta3d_core PUBLIC
    DELTA_ENABLE_GPU=1
    DELTA_GPU_BACKEND_OPENMP=1
    DELTA_GPU_BACKEND_NAME=\"OPENMP\")
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Compile target regions for the NVPTX offload target as well as the host
    # fallback path. -fopenmp is also required on the link line for GNU's
    # offload crt tables; OpenMP::OpenMP_CXX alone supplies the runtime library
    # but not that driver flag. No GPU is present in this container, so runtime
    # validation runs with OMP_TARGET_OFFLOAD=disabled.
    target_compile_options(delta3d_core PUBLIC -foffload=nvptx-none)
    target_link_options(delta3d_core PUBLIC -fopenmp -foffload=nvptx-none)
  endif()
  message(STATUS "GPU: enabled (DELTA_GPU_BACKEND=${DELTA_GPU_BACKEND})")
endif()

if(assimp_FOUND)
  target_compile_definitions(delta3d_core PUBLIC DELTA_HAVE_ASSIMP)
  target_link_libraries(delta3d_core PUBLIC assimp::assimp)
  # assimp's exported flags carry a bare -lminizip, which does not resolve unless
  # its own directory is on the link path (MacPorts installs libminizip.dylib
  # there but the bare flag alone fails). Only needed when assimp is linked.
  link_directories(${assimp_DIR}/../..)
else()
  message(STATUS "assimp not found: STL only (native reader)")
endif()

# Links both: the 2D writer lives in dem2d and pulls FrameStaging out of delta_lib.
add_library(delta2d_io STATIC "${PROJECT_SOURCE_DIR}/src/dim2/Dem2DWrite.cpp")
target_link_libraries(delta2d_io PUBLIC delta2d_core delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta2d_io MODULES ${VTK_LIBRARIES})
endif()

add_executable(delta "${PROJECT_SOURCE_DIR}/apps/dem3d/main.cpp")
target_link_libraries(delta PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta MODULES ${VTK_LIBRARIES})
endif()

# 2D entry point. Needs the writer, so it links delta2d_io rather than the
# VTK-free core alone.
add_executable(delta2d "${PROJECT_SOURCE_DIR}/apps/dem2d/main.cpp")
target_link_libraries(delta2d PRIVATE delta2d_io)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta2d MODULES ${VTK_LIBRARIES})
endif()

if(DELTA_USE_AMREX)
  find_package(AMReX REQUIRED CONFIG)
  target_link_libraries(delta3d_core PUBLIC AMReX::amrex)
  target_compile_definitions(delta3d_core PUBLIC DELTA_USE_AMREX)
endif()

# --- Tests ------------------------------------------------------------------
enable_testing()
add_executable(delta_viz_test "${PROJECT_SOURCE_DIR}/tests/viz_write_test.cpp")
target_link_libraries(delta_viz_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_viz_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME viz_write COMMAND delta_viz_test)

add_executable(delta_dem_test "${PROJECT_SOURCE_DIR}/tests/dem_phase0_test.cpp")
target_link_libraries(delta_dem_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_dem_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME dem_phase0 COMMAND delta_dem_test)

# 2D circle/triangle core. Dem2D.cpp is plain C++; Dem2DWrite.cpp pulls in
# VTK through delta3d_core to emit the same .vtu/.pvd convention as the 3D path.
add_executable(delta_dem2d_test "${PROJECT_SOURCE_DIR}/tests/dem2d_test.cpp")
# Physics only: no writer, no VTK. This is the target that proves the 2D core
# stands alone.
target_link_libraries(delta_dem2d_test PRIVATE delta2d_core)
add_test(NAME dem2d COMMAND delta_dem2d_test)

add_executable(delta_dem2d_viz_test "${PROJECT_SOURCE_DIR}/tests/dem2d_viz_test.cpp")
target_link_libraries(delta_dem2d_viz_test PRIVATE delta2d_io)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_dem2d_viz_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME dem2d_viz COMMAND delta_dem2d_viz_test)

# Direct tri-tri narrowphase suite: hybrid/penalty vs brute force, unequal
# triangle counts, degenerate and touching configurations.
add_executable(delta_narrowphase_test "${PROJECT_SOURCE_DIR}/tests/narrowphase_test.cpp")
target_link_libraries(delta_narrowphase_test PRIVATE delta3d_core)
add_test(NAME narrowphase COMMAND delta_narrowphase_test)

add_executable(delta_broadphase_test "${PROJECT_SOURCE_DIR}/tests/broadphase_test.cpp")
target_link_libraries(delta_broadphase_test PRIVATE delta3d_core)
add_test(NAME broadphase COMMAND delta_broadphase_test)

add_executable(delta_bvh_test "${PROJECT_SOURCE_DIR}/tests/bvh_test.cpp")
target_link_libraries(delta_bvh_test PRIVATE delta3d_core)
add_test(NAME bvh COMMAND delta_bvh_test)

add_executable(delta_convex_narrowphase_test "${PROJECT_SOURCE_DIR}/tests/convex_narrowphase_test.cpp")
target_link_libraries(delta_convex_narrowphase_test PRIVATE delta3d_core)
add_test(NAME convex_narrowphase COMMAND delta_convex_narrowphase_test)

add_executable(delta_convex_engine_test "${PROJECT_SOURCE_DIR}/tests/convex_engine_test.cpp")
target_link_libraries(delta_convex_engine_test PRIVATE delta3d_core)
add_test(NAME convex_engine COMMAND delta_convex_engine_test)

add_executable(delta_penalty_boundary_aware_test "${PROJECT_SOURCE_DIR}/tests/penalty_boundary_aware_test.cpp")
target_link_libraries(delta_penalty_boundary_aware_test PRIVATE delta3d_core)
add_test(NAME penalty_boundary_aware COMMAND delta_penalty_boundary_aware_test)

# Latent-bug regression guards.
add_executable(delta_regression_test "${PROJECT_SOURCE_DIR}/tests/regression_test.cpp")
target_link_libraries(delta_regression_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_regression_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME regression COMMAND delta_regression_test)

# Phase 0 contact-law baseline: pins the core spring/dashpot/friction law and
# full triangulated inertia wiring across body creation paths.
add_executable(delta_contact_law_baseline_test "${PROJECT_SOURCE_DIR}/tests/contact_law_baseline_test.cpp")
target_link_libraries(delta_contact_law_baseline_test PRIVATE delta3d_core)
add_test(NAME contact_law_baseline COMMAND delta_contact_law_baseline_test)

# Phase 1 multi-point contact manifolds: cube-on-floor 4-point manifold, cube
# stack settling, convex cube pair and face-normal continuity.
add_executable(delta_manifold_test "${PROJECT_SOURCE_DIR}/tests/manifold_test.cpp")
target_link_libraries(delta_manifold_test PRIVATE delta3d_core)
add_test(NAME manifold_cube_floor COMMAND delta_manifold_test cube_floor)
add_test(NAME manifold_cube_stack COMMAND delta_manifold_test cube_stack)
add_test(NAME manifold_convex_cube_pair COMMAND delta_manifold_test convex_cube_pair)
add_test(NAME manifold_normal_continuity COMMAND delta_manifold_test normal_continuity)
add_test(NAME manifold_filtered_obstacle COMMAND delta_manifold_test filtered_obstacle)
add_test(NAME manifold_convex_inward_winding COMMAND delta_manifold_test convex_inward_winding)
add_test(NAME manifold_sphere_mesh_anchors COMMAND delta_manifold_test sphere_mesh_anchors)

# Phase 2 persistent contacts and static friction: slope stick/slip, cache
# pruning on rebuild/recontact, 1-vs-N determinism with history, legacy law.
add_executable(delta_persistent_contact_test "${PROJECT_SOURCE_DIR}/tests/persistent_contact_test.cpp")
target_link_libraries(delta_persistent_contact_test PRIVATE delta3d_core)
add_test(NAME persistent_slope_stick_slip COMMAND delta_persistent_contact_test slope_stick_slip)
add_test(NAME persistent_no_history_leak COMMAND delta_persistent_contact_test no_history_leak)
add_test(NAME persistent_parallel_determinism COMMAND delta_persistent_contact_test parallel_determinism)
add_test(NAME persistent_shared_global_ids COMMAND delta_persistent_contact_test shared_global_ids)
add_test(NAME persistent_legacy_law COMMAND delta_persistent_contact_test legacy_law)

# Phase 3 contact-law calibration: physical E/L and restitution mapping,
# static/dynamic friction inclined plane, rolling-friction surrogate, and the
# explicit dt <= fraction*sqrt(m_eff/k_n) stability bound.
add_executable(delta_calibration_test "${PROJECT_SOURCE_DIR}/tests/calibration_test.cpp")
target_link_libraries(delta_calibration_test PRIVATE delta3d_core)
add_test(NAME calibration_restitution_drop COMMAND delta_calibration_test restitution_drop)
add_test(NAME calibration_inclined_plane COMMAND delta_calibration_test inclined_plane)
add_test(NAME calibration_angle_of_repose COMMAND delta_calibration_test angle_of_repose)
add_test(NAME calibration_dt_stability COMMAND delta_calibration_test dt_stability)

# Phase 5 integrated scene smoke test: calibrated ContactParams, persistent
# friction history, convex support manifolds, stacked cubes on a floor and a
# dropped sphere in one serial run; 1-vs-N thread determinism included.
add_executable(delta_integrated_scene_test "${PROJECT_SOURCE_DIR}/tests/integrated_scene_test.cpp")
target_link_libraries(delta_integrated_scene_test PRIVATE delta3d_core)
add_test(NAME integrated_scene COMMAND delta_integrated_scene_test)

# Chapter-7 step controller: pure arithmetic, no AMReX initialisation needed.
add_executable(delta_dt_controller_test "${PROJECT_SOURCE_DIR}/tests/dt_controller_test.cpp")
target_link_libraries(delta_dt_controller_test PRIVATE delta3d_core)
add_test(NAME dt_controller COMMAND delta_dt_controller_test)

# The native STL reader, checked against the meshes actually in input/dim3.
add_executable(delta_stl_read_test "${PROJECT_SOURCE_DIR}/tests/stl_read_test.cpp")
target_link_libraries(delta_stl_read_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_stl_read_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME stl_read COMMAND delta_stl_read_test)

# The hopper scenario end to end: the file's gravity and contact law reach the
# engine, a short run stays finite, and BodySpec builds the same body as Object.
add_executable(delta_hopper_test "${PROJECT_SOURCE_DIR}/tests/hopper_test.cpp")
target_link_libraries(delta_hopper_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_hopper_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME hopper COMMAND delta_hopper_test)

# 10 spheres dropped into a meshed hopper, onto a floor: sphere-vs-mesh contact,
# sphere-vs-sphere, gravity and the integrator in one run.
add_executable(delta_hopper_fall_test "${PROJECT_SOURCE_DIR}/tests/hopper_fall_test.cpp")
target_link_libraries(delta_hopper_fall_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_hopper_fall_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME hopper_fall COMMAND delta_hopper_fall_test)

# Serial vs OpenMP: every contact model must give the same contacts and the same
# state at 1 thread and at all threads (tests/parallel_test.cpp).
add_executable(delta_parallel_test "${PROJECT_SOURCE_DIR}/tests/parallel_test.cpp")
target_link_libraries(delta_parallel_test PRIVATE delta3d_core)
add_test(NAME parallel COMMAND delta_parallel_test)

# Compile-time GPU switch and sphere-only GPU backend validation. The OFF build
# checks the switch is compiled out; the ON build compares against the serial
# Engine, checks repeated-run determinism, multi-step stability and host
# fallback execution.
add_executable(delta_gpu_offload_test "${PROJECT_SOURCE_DIR}/tests/gpu_offload_test.cpp")
target_link_libraries(delta_gpu_offload_test PRIVATE delta3d_core)
add_test(NAME gpu_offload COMMAND delta_gpu_offload_test)
set_tests_properties(gpu_offload PROPERTIES ENVIRONMENT "OMP_TARGET_OFFLOAD=disabled")
if(DELTA_ENABLE_GPU)
  add_test(NAME gpu_cli_diagonal COMMAND delta --backend gpu --scenario diagonal)
  set_tests_properties(gpu_cli_diagonal PROPERTIES ENVIRONMENT "OMP_TARGET_OFFLOAD=disabled")
else()
  add_test(NAME gpu_cli_disabled COMMAND delta --backend gpu --scenario diagonal)
  set_tests_properties(gpu_cli_disabled PROPERTIES WILL_FAIL TRUE)
endif()

# Speed of the contact path at 1..N threads for every model. Not a test: run it
# by hand (tools/bench/parallel_bench.cpp).
add_executable(parallel_bench "${PROJECT_SOURCE_DIR}/tools/bench/parallel_bench.cpp")
target_link_libraries(parallel_bench PRIVATE delta3d_core)

# Solver-only comparison (bfSolver vs penaltySolver) and Newton-iteration
# histogram on identical pair sets. Not a test: run by hand.
add_executable(solver_bench "${PROJECT_SOURCE_DIR}/tools/bench/solver_bench.cpp")
target_link_libraries(solver_bench PRIVATE delta3d_core)

# All-solvers benchmark: pair solvers, wrapper calls, convex GJK/EPA, CSV output.
add_executable(all_solvers_bench "${PROJECT_SOURCE_DIR}/tools/bench/all_solvers_bench.cpp")
target_link_libraries(all_solvers_bench PRIVATE delta3d_core)

# Dumps the funnel scenario for the report figures and the video
# (tools/report/README.md). Not a test: run it by hand when regenerating
# docs/hopper-bug-report.pdf or docs/hopper-fall.mp4.
add_executable(hf_video "${PROJECT_SOURCE_DIR}/tools/report/hf_video.cpp")
target_link_libraries(hf_video PRIVATE delta3d_core)

# The same for the full hopper.mbfcp scenario (15 651 bodies) and its timing.
add_executable(hf_big "${PROJECT_SOURCE_DIR}/tools/report/hf_big.cpp")
target_link_libraries(hf_big PRIVATE delta3d_core)

# Five granulate scenarios (floor/hopper/1 particle/2-particle diagonal) for
# any grid mode with the hybrid solver; dumps CSV frames for the video renderer.
add_executable(granulate_scenarios "${PROJECT_SOURCE_DIR}/tools/scenarios/granulate_scenarios.cpp")
target_link_libraries(granulate_scenarios PRIVATE delta3d_core)

# Guard for the shared .vtu writer: FrameStaging::validate() must reject the
# geometry that would otherwise be written silently wrong.
add_executable(delta_frame_staging_test "${PROJECT_SOURCE_DIR}/tests/frame_staging_test.cpp")
target_link_libraries(delta_frame_staging_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_frame_staging_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME frame_staging COMMAND delta_frame_staging_test)

# Broadphase grid modes: the grid may change which pairs are tested, never which
# pairs are in contact. Single process, so it needs no MPI.
if(DELTA_USE_AMREX)
  add_executable(delta_grid_modes_test "${PROJECT_SOURCE_DIR}/tests/grid_modes_test.cpp")
  target_link_libraries(delta_grid_modes_test PRIVATE delta3d_core)
  if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_grid_modes_test MODULES ${VTK_LIBRARIES})
endif()
  add_test(NAME grid_modes COMMAND delta_grid_modes_test)
  set_tests_properties(grid_modes PROPERTIES ENVIRONMENT "AMREX_VERBOSE=0")
endif()

# The AMReX test reads amrex::ParallelDescriptor's communicator, so it needs an
# MPI-enabled AMReX: with AMReX_MPI=OFF, amrex::mpidatatypes::MPI_Comm is an int
# and does not convert to OpenMPI's pointer type.
if(DELTA_USE_AMREX AND AMReX_MPI)
  # For MPIEXEC_EXECUTABLE, used by the parallel tests below.
  find_package(MPI COMPONENTS CXX REQUIRED)
  add_executable(delta_dem_amrex_test "${PROJECT_SOURCE_DIR}/tests/dem_phase1_amrex_test.cpp")
  target_link_libraries(delta_dem_amrex_test PRIVATE delta3d_core)
  if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_dem_amrex_test MODULES ${VTK_LIBRARIES})
endif()
  # Run at one, two and four ranks: the parallel path's whole point is that the
  # result does not depend on the rank count. --allow-run-as-root because CI
  # here runs as root.
  add_test(NAME dem_phase1_amrex_np1
    COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 1 --allow-run-as-root
            $<TARGET_FILE:delta_dem_amrex_test>)
  add_test(NAME dem_phase1_amrex_np2
    COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2 --allow-run-as-root
            $<TARGET_FILE:delta_dem_amrex_test>)
  add_test(NAME dem_phase1_amrex_np4
    COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 4 --allow-run-as-root
            $<TARGET_FILE:delta_dem_amrex_test>)
  # Duplicate-global-id guard: initFrom must abort on a default-ID scene, so
  # the test binary exits non-zero only when the guard is missing (WILL_FAIL).
  add_executable(delta_dem_amrex_dupgid_test
    "${PROJECT_SOURCE_DIR}/tests/dem_phase1_amrex_dupgid_test.cpp")
  target_link_libraries(delta_dem_amrex_dupgid_test PRIVATE delta3d_core)
  add_test(NAME dem_phase1_amrex_dupgid
    COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 1 --allow-run-as-root
            $<TARGET_FILE:delta_dem_amrex_dupgid_test>)
  set_tests_properties(dem_phase1_amrex_dupgid PROPERTIES WILL_FAIL TRUE)
elseif(DELTA_USE_AMREX)
  message(STATUS "delta_dem_amrex_test skipped: AMReX was built without MPI")
endif()

# Scenario JSON loader, contact-log writer and CLI contract tests.
add_executable(delta_scenario_io_test "${PROJECT_SOURCE_DIR}/tests/scenario_io_test.cpp")
target_link_libraries(delta_scenario_io_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_scenario_io_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME scenario_io COMMAND delta_scenario_io_test)

add_executable(delta_contact_log_test "${PROJECT_SOURCE_DIR}/tests/contact_log_test.cpp")
target_link_libraries(delta_contact_log_test PRIVATE delta3d_core)
if(VTK_FOUND)
  vtk_module_autoinit(TARGETS delta_contact_log_test MODULES ${VTK_LIBRARIES})
endif()
add_test(NAME contact_log COMMAND delta_contact_log_test)

add_executable(delta_cli_test "${PROJECT_SOURCE_DIR}/tests/cli_test.cpp")
target_link_libraries(delta_cli_test PRIVATE delta3d_core)
add_test(NAME cli COMMAND delta_cli_test $<TARGET_FILE:delta> $<TARGET_FILE:delta2d>)

# Optional Python/Vue workbench tests: only when the UI lane files are present.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  if(EXISTS "${PROJECT_SOURCE_DIR}/ui/tests")
    add_test(NAME ui_api
      COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ui/tests
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(ui_api PROPERTIES
      ENVIRONMENT "PYTHONPATH=${PROJECT_SOURCE_DIR}/ui;DELTA_BINARY=$<TARGET_FILE:delta>")
  endif()
  if(EXISTS "${PROJECT_SOURCE_DIR}/tools/ui/run_validation_cases.py"
     AND EXISTS "${PROJECT_SOURCE_DIR}/examples/validation")
    add_test(NAME ui_validation
      COMMAND ${Python3_EXECUTABLE} tools/ui/run_validation_cases.py
              --binary $<TARGET_FILE:delta> --cases examples/validation
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    set_tests_properties(ui_validation PROPERTIES
      ENVIRONMENT "DELTA_BINARY=$<TARGET_FILE:delta>")
  endif()
endif()

# --- Thesis reference implementation ------------------------------------------
# A second implementation of the grid hierarchy and the contact law, as they
# were measured in docs/RESULTS.md. The morphologies that delta ships now live
# in src/dim3/backends/amrex/; this tree is kept so the numbers in the thesis
# results can be reproduced, and it is the only place the wall/contact law is
# unit-tested. Nothing in the delta binaries links it.
#
# It declares its types in a global `contact` namespace (delta's are in
# delta::core::parallel), so it has to stay a separate library.
# Opt in with -DDELTA_BUILD_AMREX_CONTACT=ON.
if(DELTA_BUILD_AMREX_CONTACT)
  if(AMReX_FOUND)
    add_library(thesis_contact STATIC
      "${PROJECT_SOURCE_DIR}/tests/thesis/grid/GridHierarchy.cpp"
      "${PROJECT_SOURCE_DIR}/tests/thesis/physics/ContactDynamics.cpp"
      "${PROJECT_SOURCE_DIR}/tests/thesis/physics/Diagnostics.cpp"
      "${PROJECT_SOURCE_DIR}/tests/thesis/physics/DtController.cpp")
    target_include_directories(thesis_contact PUBLIC
      "${PROJECT_SOURCE_DIR}/tests/thesis/include")
    target_link_libraries(thesis_contact PUBLIC AMReX::amrex)

    add_executable(thesis_test_grid "${PROJECT_SOURCE_DIR}/tests/thesis/test_grid.cpp")
    target_link_libraries(thesis_test_grid PRIVATE thesis_contact)
    add_test(NAME thesis_grid COMMAND thesis_test_grid)

    add_executable(thesis_test_physics "${PROJECT_SOURCE_DIR}/tests/thesis/test_physics.cpp")
    target_link_libraries(thesis_test_physics PRIVATE thesis_contact)
    add_test(NAME thesis_physics COMMAND thesis_test_physics)
  else()
    message(STATUS "thesis tests skipped: no AMReX install found")
  endif()
endif()

# --- Install rules -----------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS delta delta2d delta2d_core delta3d_core delta2d_io
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/src/"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/delta"
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")
if(EXISTS "${PROJECT_SOURCE_DIR}/CMakePresets.json")
  install(FILES "${PROJECT_SOURCE_DIR}/CMakePresets.json"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/delta")
endif()
if(EXISTS "${PROJECT_SOURCE_DIR}/ui")
  install(DIRECTORY "${PROJECT_SOURCE_DIR}/ui/"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/delta/ui"
          PATTERN "node_modules" EXCLUDE
          PATTERN "__pycache__" EXCLUDE
          PATTERN "*.pyc" EXCLUDE)
endif()
if(EXISTS "${PROJECT_SOURCE_DIR}/examples")
  install(DIRECTORY "${PROJECT_SOURCE_DIR}/examples/"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/delta/examples")
endif()
if(EXISTS "${PROJECT_SOURCE_DIR}/ui/delta-ui")
  install(PROGRAMS "${PROJECT_SOURCE_DIR}/ui/delta-ui"
          DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
