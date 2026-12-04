#!/usr/bin/env bash
# Build sticky-key fix dylib and inject into the installed BongoCat.app (1.14.x).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PATCH_DIR="$(cd "$(dirname "$0")" && pwd)"
APP="${BONGO_CAT_APP:-/Applications/BongoCat.app}"
BIN="$APP/Contents/MacOS/BongoCat"
ORIG="$APP/Contents/MacOS/BongoCat.orig"
DYLIB_NAME="libbongocat_stickyfix.dylib"
DYLIB_PATH="$APP/Contents/MacOS/$DYLIB_NAME"
OUT_DIR="$PATCH_DIR/out"
mkdir -p "$OUT_DIR"

if [[ ! -x "$BIN" && ! -x "$ORIG" ]]; then
  echo "BongoCat binary not found at $BIN" >&2
  exit 1
fi

# Prefer the untouched original if we already installed once.
if [[ -x "$ORIG" ]]; then
  REAL_BIN="$ORIG"
else
  REAL_BIN="$BIN"
fi

echo "======== [1/4] compile stickyfix dylib ========"
SDL_CFLAGS="$(pkg-config --cflags sdl3 2>/dev/null || true)"
if [[ -z "$SDL_CFLAGS" && -d /opt/homebrew/include/SDL3 ]]; then
  SDL_CFLAGS="-I/opt/homebrew/include"
elif [[ -z "$SDL_CFLAGS" && -d /usr/local/include/SDL3 ]]; then
  SDL_CFLAGS="-I/usr/local/include"
fi
if [[ -z "$SDL_CFLAGS" ]]; then
  echo "SDL3 headers not found. Install with: brew install sdl3 pkg-config" >&2
  exit 1
fi

clang -dynamiclib -std=c11 -O2 -fno-objc-arc \
  -DBONGO_CAT_STICKYFIX_BUILD_DYLIB \
  -I"$PATCH_DIR/stub_include" \
  -I"$ROOT/include" \
  -I"$ROOT/src/platform/macos" \
  $SDL_CFLAGS \
  "$ROOT/src/platform/macos/macos_input.m" \
  "$PATCH_DIR/interpose.c" \
  -undefined dynamic_lookup \
  -framework ApplicationServices -framework AppKit -framework Cocoa \
  -o "$OUT_DIR/$DYLIB_NAME"

echo "======== [2/4] stop running BongoCat ========"
killall BongoCat 2>/dev/null || true
sleep 1

echo "======== [3/4] install into app bundle ========"
if [[ ! -x "$ORIG" ]]; then
  cp -p "$BIN" "$ORIG"
fi
cp -f "$OUT_DIR/$DYLIB_NAME" "$DYLIB_PATH"

# Tiny launcher so Finder / LaunchAgent / open -a all get the insert.
cat > "$OUT_DIR/BongoCat-launcher.c" <<'EOF'
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <libgen.h>
#include <mach-o/dyld.h>

int main(int argc, char **argv) {
    char path[4096];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0) return 1;
    char *dir = dirname(path);
    char dylib[4096];
    char realbin[4096];
    snprintf(dylib, sizeof(dylib), "%s/libbongocat_stickyfix.dylib", dir);
    snprintf(realbin, sizeof(realbin), "%s/BongoCat.orig", dir);
    setenv("DYLD_INSERT_LIBRARIES", dylib, 1);
    /* Allow insert into adhoc-signed host. */
    setenv("DYLD_FORCE_FLAT_NAMESPACE", "0", 0);
    execv(realbin, argv);
    perror("execv BongoCat.orig");
    return 127;
}
EOF
clang -O2 -o "$OUT_DIR/BongoCat" "$OUT_DIR/BongoCat-launcher.c"
cp -f "$OUT_DIR/BongoCat" "$BIN"
chmod +x "$BIN" "$ORIG" "$DYLIB_PATH"

echo "======== [4/4] adhoc re-sign ========"
codesign --force --deep --sign - "$APP" 2>/dev/null || \
  codesign --force --sign - "$BIN" "$ORIG" "$DYLIB_PATH"

echo
echo "产物目录：$OUT_DIR"
echo "可执行文件：$BIN (launcher → BongoCat.orig + stickyfix dylib)"
echo
echo "Starting BongoCat..."
open -a "$APP"
sleep 2
pgrep -lf BongoCat || echo "warning: BongoCat not running yet"
