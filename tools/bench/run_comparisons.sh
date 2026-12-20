#!/usr/bin/env bash
#
# Rebuild and rerun the comparison benchmarks recorded in comparisons.md:
# default SSE2 build and opt-in AVX2 build, solver-only + full parallel bench.
#
# Usage:
#   tools/bench/run_comparisons.sh
# Environment:
#   OUT                      log directory (default: tools/bench/logs)
#   JOBS                     build parallelism (default: nproc)
#   DELTA_BENCH_CMAKE_FLAGS  extra CMake args (default disables optional VTK/assimp,
#                            neither of which the benchmark targets use)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

OUT="${OUT:-$ROOT/tools/bench/logs}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
mkdir -p "$OUT"

GEN=()
if command -v ninja >/dev/null 2>&1; then
  GEN=(-G Ninja)
fi
# shellcheck disable=SC2206
EXTRA=(${DELTA_BENCH_CMAKE_FLAGS:--DCMAKE_DISABLE_FIND_PACKAGE_VTK=ON -DCMAKE_DISABLE_FIND_PACKAGE_assimp=ON})

run_build() {
  local name="$1" avx="$2"
  local dir="$ROOT/build-bench-$name"

  echo "== configuring/build $name (DELTA_ENABLE_AVX2=$avx) =="
  cmake -S "$ROOT" -B "$dir" "${GEN[@]}" -DCMAKE_BUILD_TYPE=Release \
        -DDELTA_ENABLE_AVX2="$avx" "${EXTRA[@]}"
  cmake --build "$dir" -j "$JOBS" --target \
        parallel_bench solver_bench \
        delta_narrowphase_test delta_parallel_test \
        delta_regression_test delta_convex_narrowphase_test

  echo "== tests $name =="
  "$dir/delta_narrowphase_test" > "$OUT/$name-narrowphase.txt"
  "$dir/delta_parallel_test" > "$OUT/$name-parallel.txt"
  "$dir/delta_regression_test" > "$OUT/$name-regression.txt"
  "$dir/delta_convex_narrowphase_test" > "$OUT/$name-convex_narrowphase.txt"
  tail -n 1 "$OUT/$name-narrowphase.txt" "$OUT/$name-parallel.txt" \
            "$OUT/$name-regression.txt" "$OUT/$name-convex_narrowphase.txt"

  echo "== solver_bench $name =="
  "$dir/solver_bench" | tee "$OUT/$name-solver_bench.txt"

  echo "== parallel_bench $name =="
  "$dir/parallel_bench" > "$OUT/$name-parallel_bench.txt"
  echo "wrote $OUT/$name-*.txt"
}

run_build sse2 OFF

if grep -qw avx2 /proc/cpuinfo 2>/dev/null; then
  run_build avx2 ON
else
  echo "AVX2 not available on this CPU; skipped avx2 run" >&2
fi

echo "done -> $OUT"
