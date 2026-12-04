#!/usr/bin/env bash
# Remove stickyfix dylib injection; leave the main BongoCat binary alone.
set -euo pipefail
APP="${BONGO_CAT_APP:-/Applications/BongoCat.app}"
BIN="$APP/Contents/MacOS/BongoCat"
ORIG="$APP/Contents/MacOS/BongoCat.orig"
DYLIB="$APP/Contents/MacOS/libbongocat_stickyfix.dylib"
LAUNCH_AGENT="$HOME/Library/LaunchAgents/com.bongocat.desktop.plist"

killall BongoCat BongoCat.orig 2>/dev/null || true
sleep 1

# Recover from the old launcher-based install if present.
if [[ -x "$ORIG" ]]; then
  mv -f "$ORIG" "$BIN"
  echo "Restored BongoCat.orig -> BongoCat"
fi

rm -f "$DYLIB"

# Restore a clean LaunchAgent without DYLD insert.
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
	<key>RunAtLoad</key>
	<true/>
</dict>
</plist>
EOF

launchctl bootout "gui/$(id -u)/com.bongocat.desktop" 2>/dev/null || true
launchctl bootstrap "gui/$(id -u)" "$LAUNCH_AGENT" 2>/dev/null || \
  launchctl load "$LAUNCH_AGENT" 2>/dev/null || true

echo "Removed stickyfix. Starting stock BongoCat..."
open -a "$APP"
