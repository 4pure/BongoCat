#!/usr/bin/env bash
# Dock / open -a strip DYLD_*; use this (or LaunchAgent) for a patched launch.
set -euo pipefail

APP="${BONGO_CAT_APP:-/Applications/BongoCat.app}"
BIN="$APP/Contents/MacOS/BongoCat"
DYLIB="$APP/Contents/MacOS/libbongocat_stickyfix.dylib"
LOG_DIR="${BONGO_CAT_LOG_DIR:-$HOME/Library/Logs/BongoCat}"
LOG_OUT="$LOG_DIR/stickyfix-stdout.log"
LOG_ERR="$LOG_DIR/stickyfix-stderr.log"

if [[ ! -x "$BIN" ]]; then
  echo "BongoCat not found at $BIN" >&2
  exit 1
fi
if [[ ! -f "$DYLIB" ]]; then
  echo "stickyfix dylib missing at $DYLIB (run build_and_install.sh first)" >&2
  exit 1
fi

mkdir -p "$LOG_DIR"
export DYLD_INSERT_LIBRARIES="$DYLIB"
# Detach from caller so SIGHUP from a closing terminal cannot take us down.
nohup "$BIN" "$@" >>"$LOG_OUT" 2>>"$LOG_ERR" &
disown || true
echo "started pid=$!"
