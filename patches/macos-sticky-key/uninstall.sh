#!/usr/bin/env bash
# Restore the original 1.14 BongoCat binary and remove the stickyfix dylib.
set -euo pipefail
APP="${BONGO_CAT_APP:-/Applications/BongoCat.app}"
BIN="$APP/Contents/MacOS/BongoCat"
ORIG="$APP/Contents/MacOS/BongoCat.orig"
DYLIB="$APP/Contents/MacOS/libbongocat_stickyfix.dylib"

killall BongoCat BongoCat.orig 2>/dev/null || true
sleep 1

if [[ ! -x "$ORIG" ]]; then
  echo "No BongoCat.orig backup found; nothing to uninstall." >&2
  exit 1
fi

mv -f "$ORIG" "$BIN"
rm -f "$DYLIB"
codesign --force --deep --sign - "$APP" 2>/dev/null || codesign --force --sign - "$BIN"
echo "Restored original BongoCat at $BIN"
open -a "$APP"
