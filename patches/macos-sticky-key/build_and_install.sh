#!/usr/bin/env bash
# Build sticky-key fix dylib and install WITHOUT replacing/re-signing the main
# BongoCat binary (re-signing changes CDHash and breaks Input Monitoring TCC).
#
# Injection: DYLD_INSERT_LIBRARIES + GOT rebind of CGEventTapCreate in the
# main image. Launch via LaunchAgent so the process is not tied to a shell
# (shell-background `&` dies on SIGHUP when the agent terminal exits).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PATCH_DIR="$(cd "$(dirname "$0")" && pwd)"
APP="${BONGO_CAT_APP:-/Applications/BongoCat.app}"
BIN="$APP/Contents/MacOS/BongoCat"
DYLIB_NAME="libbongocat_stickyfix.dylib"
DYLIB_PATH="$APP/Contents/MacOS/$DYLIB_NAME"
LAUNCH_AGENT="$HOME/Library/LaunchAgents/com.bongocat.desktop.plist"
OUT_DIR="$PATCH_DIR/out"
LOG_OUT="$HOME/Library/Logs/BongoCat/stickyfix-stdout.log"
LOG_ERR="$HOME/Library/Logs/BongoCat/stickyfix-stderr.log"
mkdir -p "$OUT_DIR" "$(dirname "$LOG_OUT")"

if [[ ! -x "$BIN" ]]; then
  echo "BongoCat binary not found at $BIN" >&2
  exit 1
fi
if [[ "$(stat -f%z "$BIN")" -lt 1000000 ]]; then
  echo "Refusing to patch: $BIN looks like a launcher stub, not the real app." >&2
  echo "Restore the original binary first (see uninstall.sh)." >&2
  exit 1
fi

echo "======== [1/4] compile stickyfix dylib ========"
clang -dynamiclib -std=c11 -O2 \
  "$PATCH_DIR/interpose.c" \
  -framework ApplicationServices -framework CoreFoundation \
  -o "$OUT_DIR/$DYLIB_NAME"

echo "======== [2/4] stop running BongoCat ========"
launchctl bootout "gui/$(id -u)/com.bongocat.desktop" 2>/dev/null || true
killall BongoCat 2>/dev/null || true
sleep 1

echo "======== [3/4] install dylib (keep main binary CDHash) ========"
cp -f "$OUT_DIR/$DYLIB_NAME" "$DYLIB_PATH"
codesign --force --sign - "$DYLIB_PATH"

echo "======== [4/4] LaunchAgent (persistent; not shell-background) ========"
cat > "$LAUNCH_AGENT" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>com.bongocat.desktop</string>
	<key>ProgramArguments</key>
	<array>
		<string>$BIN</string>
		<string>--autostart</string>
	</array>
	<key>EnvironmentVariables</key>
	<dict>
		<key>DYLD_INSERT_LIBRARIES</key>
		<string>$DYLIB_PATH</string>
	</dict>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<false/>
	<key>StandardOutPath</key>
	<string>$LOG_OUT</string>
	<key>StandardErrorPath</key>
	<string>$LOG_ERR</string>
	<key>LimitLoadToSessionType</key>
	<string>Aqua</string>
</dict>
</plist>
EOF

cat > "$OUT_DIR/open-bongocat-stickyfix.sh" <<EOF
#!/usr/bin/env bash
# Dock / open -a strip DYLD_*; use this (or LaunchAgent) for a patched launch.
export DYLD_INSERT_LIBRARIES="$DYLIB_PATH"
# Detach from caller so SIGHUP from a closing terminal cannot take us down.
nohup "$BIN" "\$@" >>"$LOG_OUT" 2>>"$LOG_ERR" &
disown || true
echo "started pid=\$!"
EOF
chmod +x "$OUT_DIR/open-bongocat-stickyfix.sh"
cp -f "$OUT_DIR/open-bongocat-stickyfix.sh" "$PATCH_DIR/open-bongocat-stickyfix.sh"
chmod +x "$PATCH_DIR/open-bongocat-stickyfix.sh"

: >"$LOG_OUT"
: >"$LOG_ERR"
launchctl bootstrap "gui/$(id -u)" "$LAUNCH_AGENT"
# Ensure it is running even if RunAtLoad raced with bootout.
launchctl kickstart -k "gui/$(id -u)/com.bongocat.desktop" 2>/dev/null || true
sleep 3

echo
echo "output_dir=$OUT_DIR"
echo "binary_kept=$BIN"
echo "dylib=$DYLIB_PATH"
echo "stderr_log=$LOG_ERR"
pgrep -lf 'MacOS/BongoCat' || echo "warning: BongoCat not running"
rg 'stickyfix' "$LOG_ERR" "$LOG_OUT" 2>/dev/null | head -10 || true
