#!/usr/bin/env sh
# One-command local demo: start the Delta UI workbench server.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BIN="${DELTA_BINARY:-$ROOT/builds/build_main/delta}"
PORT="${DELTA_UI_PORT:-8765}"
if [ ! -x "$BIN" ]; then
  printf 'warning: delta binary not found at %s (build with: cmake -S . -B builds/build_main && cmake --build builds/build_main -j)\n' "$BIN" >&2
fi
printf 'Starting Delta UI on http://127.0.0.1:%s/ (Ctrl-C to stop)\n' "$PORT"
exec env PYTHONPATH="$ROOT/ui${PYTHONPATH:+:$PYTHONPATH}" python3 -m delta_ui \
  --binary "$BIN" --workspace "$ROOT" --port "$PORT" "$@"
