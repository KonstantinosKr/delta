#!/usr/bin/env bash
#
# Run every solver benchmark executable for one build directory:
#   solver_bench       - bf/penalty scalar/SIMD + accuracy + Newton histogram
#   all_solvers_bench  - bf, penalty scalar/block, boundary-aware, wrappers, convex
#   parallel_bench     - engine per-model + thread scaling (all collision models)
#
# Usage: tools/bench/run_solvers.sh <build-dir> <out-dir> <label>
set -uo pipefail

BUILD="${1:?build dir required}"
OUT="${2:?out dir required}"
LABEL="${3:?label required}"
mkdir -p "$OUT"

overall=0

run_one() {
  local exe="$1"; shift
  local log="$OUT/${LABEL}-${exe}.txt"
  if [ ! -x "$BUILD/$exe" ]; then
    echo "missing benchmark binary: $BUILD/$exe" >&2
    overall=1
    return
  fi
  echo "== $exe $LABEL =="
  set +e
  "$BUILD/$exe" "$@" 2>&1 | tee "$log"
  local rc=${PIPESTATUS[0]}
  set -e
  echo "$exe $LABEL exit=$rc"
  if [ "$rc" -ne 0 ]; then overall=1; fi
}

run_one solver_bench

if [ -x "$BUILD/all_solvers_bench" ]; then
  echo "== all_solvers_bench $LABEL =="
  set +e
  "$BUILD/all_solvers_bench" --csv "$OUT/${LABEL}-all_solvers.csv" \
    2>&1 | tee "$OUT/${LABEL}-all_solvers_bench.txt"
  rc=${PIPESTATUS[0]}
  set -e
  echo "all_solvers_bench $LABEL exit=$rc"
  if [ "$rc" -ne 0 ]; then overall=1; fi
else
  echo "missing benchmark binary: $BUILD/all_solvers_bench" >&2
  overall=1
fi

run_one parallel_bench

echo "benchmark outputs -> $OUT"
exit "$overall"
