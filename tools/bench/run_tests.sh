#!/usr/bin/env bash
#
# Run the complete ctest suite for one build directory, capture the log and a
# compact per-test summary. Called by tools/bench/run_all.sh.
#
# Usage: tools/bench/run_tests.sh <build-dir> <out-dir> <label>
set -uo pipefail

BUILD="${1:?build dir required}"
OUT="${2:?out dir required}"
LABEL="${3:?label required}"
CTEST="${CTEST:-ctest}"
mkdir -p "$OUT"

LOG="$OUT/${LABEL}-ctest.txt"
LIST="$OUT/${LABEL}-ctest-list.txt"
SUMMARY="$OUT/${LABEL}-tests.tsv"
TIMEOUT="${TEST_TIMEOUT:-600}"

echo "== tests $LABEL =="
"$CTEST" --test-dir "$BUILD" -N > "$LIST" 2>&1 || true

set +e
"$CTEST" --test-dir "$BUILD" --output-on-failure --timeout "$TIMEOUT" 2>&1 | tee "$LOG"
rc=${PIPESTATUS[0]}
set -e

# Capture one line per test result into a TSV: test name, status, seconds.
awk '
/Test +#[0-9]+:/ {
    name = ""; status = ""; secs = "";
    for (i = 1; i <= NF; ++i) {
        if ($i ~ /^#[0-9]+:$/ && name == "") name = $(i + 1);
        if ($i == "Passed" || $i == "Failed") status = $i;
        if ($i == "sec") {
            if ($(i - 1) ~ /^[0-9.]+$/) secs = $(i - 1);
        }
    }
    if (name != "") print name "\t" (status != "" ? status : "Unknown") "\t" secs;
}' "$LOG" > "$SUMMARY"

echo "tests $LABEL exit=$rc -> $SUMMARY"
exit "$rc"
