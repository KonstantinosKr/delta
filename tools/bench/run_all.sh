#!/usr/bin/env bash
#
# One-go master benchmark runner for a dedicated machine.
#
# It configures and builds the project twice (portable/default SSE2 and, when
# the CPU supports it, opt-in AVX2), runs **all configured ctest tests**, then
# runs every solver benchmark:
#   solver_bench, all_solvers_bench, parallel_bench.
#
# Usage:
#   tools/bench/run_all.sh
#
# Environment:
#   OUT               result directory (default tools/bench/results/<UTC time>)
#   BUILD_ROOT        where build-bench-<label> directories live (default repo builds/)
#   JOBS              build parallelism (default nproc)
#   BENCH_THREADS     comma list for parallel_bench; default derived from nproc
#   RUN_AVX2          auto|on|off (default auto: on if /proc/cpuinfo has avx2)
#   RUN_SSE2          1|0 (default 0: the report uses AVX2 only)
#   WITH_AMREX        if set: on|off; otherwise let CMake auto-detect AMReX
#   DELTA_BENCH_CMAKE_FLAGS  extra CMake args
#   TEST_TIMEOUT      per-test timeout seconds (default 600)
#   RUN_TESTS        1|0 (default 1)
#   RUN_SOLVERS      1|0 (default 1)
#   BENCH_REPS        pair-solver repetitions for all_solvers_bench (default 1)
#   BENCH_WRAPPER_REPS  wall-wrapper repetitions (default 1)
#   BENCH_CONVEX_REPS convex repetition count (default 100)
#
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

OUT="${OUT:-$ROOT/tools/bench/results/$(date -u +%Y%m%d-%H%M%S)}"
BUILD_ROOT="${BUILD_ROOT:-$ROOT/builds}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
RUN_AVX2="${RUN_AVX2:-auto}"
RUN_TESTS="${RUN_TESTS:-1}"
RUN_SOLVERS="${RUN_SOLVERS:-1}"
RUN_SSE2="${RUN_SSE2:-0}"
mkdir -p "$OUT" "$BUILD_ROOT"

# Thread list for parallel_bench: keep only counts <= available CPUs.
if [ -z "${BENCH_THREADS:-}" ]; then
  cores="$(nproc 2>/dev/null || echo 4)"
  if [ "$cores" -ge 32 ]; then BENCH_THREADS="1,2,4,8,16,32"
  elif [ "$cores" -ge 16 ]; then BENCH_THREADS="1,2,4,8,16"
  elif [ "$cores" -ge 8 ]; then BENCH_THREADS="1,2,4,8"
  else BENCH_THREADS="1,2,4"; fi
  if [ "$cores" -lt 4 ]; then BENCH_THREADS="1,2"; fi
  if [ "$cores" -lt 2 ]; then BENCH_THREADS="1"; fi
fi
export BENCH_THREADS

if [ "$RUN_AVX2" = "auto" ]; then
  if grep -qw avx2 /proc/cpuinfo 2>/dev/null; then RUN_AVX2=on; else RUN_AVX2=off; fi
fi

GEN=()
if command -v ninja >/dev/null 2>&1; then GEN=(-G Ninja); fi

# shellcheck disable=SC2206
EXTRA=(${DELTA_BENCH_CMAKE_FLAGS:--DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON -DCMAKE_DISABLE_FIND_PACKAGE_assimp=ON})

overall=0

write_environment() {
  {
    echo "date_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "host=$(uname -a 2>/dev/null || true)"
    echo "cpus=$(nproc 2>/dev/null || true)"
    echo "git_commit=$(git rev-parse HEAD 2>/dev/null || true)"
    echo "git_status:"
    git status --short 2>/dev/null || true
    echo "gxx=$(g++ --version 2>/dev/null | head -1 || true)"
    echo "cmake=$(cmake --version 2>/dev/null | head -1 || true)"
    echo "BENCH_THREADS=$BENCH_THREADS"
    echo "RUN_AVX2=$RUN_AVX2"
    echo "RUN_SSE2=$RUN_SSE2"
    echo "JOBS=$JOBS"
    echo "WITH_AMREX=${WITH_AMREX:-auto}"
    echo "CMAKE_FLAGS=${EXTRA[*]}"
    if command -v lscpu >/dev/null 2>&1; then
      echo "--- lscpu ---"
      lscpu 2>/dev/null | head -40
    fi
  } > "$OUT/environment.txt"
}

run_config() {
  local label="$1" avx="$2"
  local build="$BUILD_ROOT/build-bench-$label"
  echo "== configure/build $label (DELTA_ENABLE_AVX2=$avx) =="
  local amrex_args=()
  if [ -n "${WITH_AMREX:-}" ]; then amrex_args=(-DDELTA_USE_AMREX="$WITH_AMREX"); fi
  cmake -S "$ROOT" -B "$build" "${GEN[@]}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DDELTA_ENABLE_AVX2="$avx" \
        "${amrex_args[@]}" "${EXTRA[@]}" \
        > "$OUT/${label}-configure.txt" 2>&1
  cmake --build "$build" -j "$JOBS" > "$OUT/${label}-build.txt" 2>&1

  if [ "$RUN_TESTS" = "1" ]; then
    if ! bash "$ROOT/tools/bench/run_tests.sh" "$build" "$OUT" "$label"; then
      overall=1
    fi
  fi

  if [ "$RUN_SOLVERS" = "1" ]; then
    if ! bash "$ROOT/tools/bench/run_solvers.sh" "$build" "$OUT" "$label"; then
      overall=1
    fi
  fi
}

write_environment
echo "results -> $OUT"
echo "BENCH_THREADS=$BENCH_THREADS RUN_AVX2=$RUN_AVX2 JOBS=$JOBS"

# The report renders the AVX2 build only (see tools/bench/make_report.py);
# set RUN_SSE2=1 to also build and benchmark the SSE2 variant.
if [ "$RUN_SSE2" = "1" ]; then
  run_config sse2 OFF
fi

if [ "$RUN_AVX2" = "on" ]; then
  run_config avx2 ON
else
  echo "AVX2 disabled or unavailable" | tee "$OUT/avx2-skipped.txt"
fi

{
  echo "# Benchmark run"
  echo
  echo "- Date (UTC): $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "- Commit: $(git rev-parse HEAD 2>/dev/null || echo unknown)"
  echo "- CPUs: $(nproc 2>/dev/null || echo unknown)"
  echo "- BENCH_THREADS: $BENCH_THREADS"
  echo "- AVX2: $RUN_AVX2"
  echo "- SSE2: $RUN_SSE2"
  echo "- Tests: $([ "$RUN_TESTS" = 1 ] && echo run || echo skipped)"
  echo "- Solvers: $([ "$RUN_SOLVERS" = 1 ] && echo run || echo skipped)"
  echo "- Exit status: $overall"
  echo
  echo "## Result files"
  echo '```'
  (cd "$OUT" && find . -maxdepth 1 -type f -printf '%f\n' 2>/dev/null | sort || ls -1)
  echo '```'
} > "$OUT/summary.md"

echo "wrote $OUT/summary.md"
if [ "$overall" -ne 0 ]; then
  echo "one or more tests/benchmarks failed (see $OUT)" >&2
  exit 1
fi
echo "all done -> $OUT"
