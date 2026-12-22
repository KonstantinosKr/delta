#!/usr/bin/env bash
# Run every granulate scenario on every broadphase grid with the hybrid solver,
# then render one mp4 per scenario. CSV/grid dumps land in
# output/scenarios/<scenario>/<grid>/ and the videos in
# output/videos/<scenario>.mp4.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/builds/build_main/granulate_scenarios}"
OUT="${OUT:-$ROOT/output/scenarios}"
JOBS="${JOBS:-8}"
SCENARIOS=${SCENARIOS:-"floor100 hopper100 floor1 hopper1 diagonal2 hopper_sph10000 hopper_gran1000"}
GRIDS=${GRIDS:-"adaptive"}
export BIN OUT ROOT

run_pair() {
  local sc="$1" g="$2"
  local dir="$OUT/$sc/$g"
  local mp4="$ROOT/output/videos/${sc}.mp4"
  mkdir -p "$dir" "$ROOT/output/videos" "$OUT/logs"
  if [[ "${RENDER_ONLY:-0}" != "1" ]]; then
    if ! OMP_NUM_THREADS=1 "$BIN" --scenario "$sc" --grid "$g" --out "$dir" \
      > "$OUT/logs/${sc}_${g}.log" 2>&1; then
      echo "simulation failed: $sc $g (see $OUT/logs/${sc}_${g}.log)" >&2
      return 1
    fi
  fi
  python3 "$ROOT/tools/scenarios/render_scenarios.py" --dir "$dir" --out "$mp4"
}
export -f run_pair

pairs=""
for sc in $SCENARIOS; do
  for g in $GRIDS; do
    pairs+="$sc $g"$'\n'
  done
done
printf '%s' "$pairs" | xargs -P "$JOBS" -n 2 bash -c 'set -euo pipefail; run_pair "$0" "$1"'

echo "done: $(find "$ROOT/output/videos" -name '*.mp4' | wc -l) scenario videos in $ROOT/output/videos"
