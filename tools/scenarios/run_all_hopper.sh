#!/usr/bin/env bash
# Run the hopper benchmark with the three solver paths and render one
# side-by-side comparison video:
#   hopper_sph10000 + sphere  -> analytic sphere path
#   hopper_gran1000 + convex  -> GJK/EPA convex path
#   hopper_gran1000 + hybrid  -> triangle hybrid path
#
# CSV runs land in output/scenarios/<run>/adaptive/, individual videos in
# output/videos/<run>.mp4, and the combined video in output/videos/hopper_all.mp4.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="${BUILD:-$ROOT/builds/build_main}"
BIN="${BIN:-$BUILD/granulate_scenarios}"
OUT="${OUT:-$ROOT/output}"
VIDEOS="$OUT/videos"
LOGS="$OUT/scenarios/logs"
THREADS="${OMP_NUM_THREADS:-$(nproc)}"
GJK_MODEL="${GJK_MODEL:-convex}"
RENDER_ONLY="${RENDER_ONLY:-0}"

if [[ "$RENDER_ONLY" != "1" ]]; then
  if [[ ! -f "$BUILD/CMakeCache.txt" ]]; then
    echo "=== configure $BUILD ==="
    cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DDELTA_ENABLE_AVX2=ON
  fi
  echo "=== build granulate_scenarios -> $BIN ==="
  cmake --build "$BUILD" --target granulate_scenarios -j "${BUILD_JOBS:-$(nproc)}"
fi

mkdir -p "$OUT/scenarios" "$VIDEOS" "$LOGS"

run_case() {
  local scenario="$1" model="$2" tag="$3"
  local dir="$OUT/scenarios/${scenario}_${tag}/adaptive"
  local log="$LOGS/${scenario}_${tag}.log"
  local mp4="$VIDEOS/${scenario}_${tag}.mp4"
  mkdir -p "$dir"
  if [[ "$RENDER_ONLY" != "1" ]]; then
    echo "=== run ${scenario} [${tag}: ${model}] -> ${dir} ==="
    if ! OMP_NUM_THREADS="$THREADS" "$BIN" \
      --scenario "$scenario" --grid adaptive \
      --collision-model "$model" \
      --out "$dir" 2>&1 | tee "$log"; then
      echo "simulation failed: $scenario [$tag] (see $log)" >&2
      return 1
    fi
  fi
  echo "=== render ${tag} -> ${mp4} ==="
  python3 "$ROOT/tools/scenarios/render_scenarios.py" --dir "$dir" --out "$mp4"
}

run_case hopper_sph10000 sphere sphere
run_case hopper_gran1000 "$GJK_MODEL" gjk
run_case hopper_gran1000 hybrid hybrid

V_SPHERE="$VIDEOS/hopper_sph10000_sphere.mp4"
V_GJK="$VIDEOS/hopper_gran1000_gjk.mp4"
V_HYBRID="$VIDEOS/hopper_gran1000_hybrid.mp4"
if command -v ffprobe >/dev/null 2>&1; then
  DUR="$(for f in "$V_SPHERE" "$V_GJK" "$V_HYBRID"; do
    ffprobe -v error -show_entries format=duration -of csv=p=0 "$f"
  done | awk 'BEGIN{m=0} {if ($1>m) m=$1} END{printf "%.3f", m}')"
else
  DUR=34.4
fi

FONT="/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
label_filter() {
  local text="$1"
  if [[ -f "$FONT" ]]; then
    printf "scale=640:480,drawtext=fontfile=%s:text='%s':x=12:y=12:fontsize=20:fontcolor=white:box=1:boxcolor=black@0.65:boxborderw=6,tpad=stop_mode=clone:stop_duration=2,trim=duration=%s" "$FONT" "$text" "$DUR"
  else
    printf "scale=640:480,tpad=stop_mode=clone:stop_duration=2,trim=duration=%s" "$DUR"
  fi
}

F0="$(label_filter 'hopper sph10000 - sphere (analytic)')"
F1="$(label_filter 'hopper gran1000 - GJK/EPA')"
F2="$(label_filter 'hopper gran1000 - hybrid')"
MASTER="$VIDEOS/hopper_all.mp4"
echo "=== compose ${MASTER} ==="
ffmpeg -y \
  -i "$V_SPHERE" -i "$V_GJK" -i "$V_HYBRID" \
  -filter_complex "[0:v]${F0}[a];[1:v]${F1}[b];[2:v]${F2}[c];[a][b][c]hstack=inputs=3[v]" \
  -map "[v]" -c:v libx264 -preset medium -crf 20 -pix_fmt yuv420p -r 15 \
  -movflags +faststart "$MASTER" > "$LOGS/hopper_all_ffmpeg.log" 2>&1

echo "done:"
echo "  $V_SPHERE"
echo "  $V_GJK"
echo "  $V_HYBRID"
echo "  $MASTER"
