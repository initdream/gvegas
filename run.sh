#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$DIR/build/gvegas"

if pgrep -f "[b]uild/gvegas$" >/dev/null 2>&1; then
  echo "gvegas is already running" >&2
  exit 1
fi

BUILD_LOG="$(mktemp)"
if ! cmake -S "$DIR" -B "$DIR/build" >"$BUILD_LOG" 2>&1 ||
  ! cmake --build "$DIR/build" -j"$(nproc)" >>"$BUILD_LOG" 2>&1; then
  cat "$BUILD_LOG"
  rm -f "$BUILD_LOG"
  exit 1
fi
rm -f "$BUILD_LOG"

export DISPLAY="${DISPLAY:-:0}"
export GV_DATA="${GV_DATA:-$DIR/data}"
export GV_TITLE="${GV_TITLE:-Gangstar Vegas}"
mkdir -p "$GV_DATA/saves"

cd "$DIR"
exec "$BIN" "$@"
