#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 || $# -gt 3 ]]; then
    echo "Usage: $0 <sd_mount_path> <camera_wifi_password> [remote_bssid]"
    echo "Example: $0 /media/user/GOPRO abc-def-123"
    echo "Example: $0 /media/user/GOPRO abc-def-123 d4:d9:19:aa:bb:cc"
    exit 1
fi

SD_DIR="$1"
WIFI_PW="$2"
REMOTE_BSSID="${3:-}"
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="$REPO_DIR/build/remote1_lcd"

if [[ ! -d "$SD_DIR" ]]; then
    echo "Error: SD card mount directory not found: $SD_DIR" >&2
    exit 1
fi

if [[ ! -f "$BIN" ]]; then
    echo "Building static aarch64 remote1_lcd binary..."
    make -C "$REPO_DIR" arm64
fi

# Validate password doesn't have newlines
if [[ "$WIFI_PW" == *$'\n'* || "$WIFI_PW" == *$'\r'* ]]; then
    echo "Error: camera Wi-Fi password must be a single line" >&2
    exit 1
fi

# Write gpauto (MUST only contain password on line 1 and [A-Za-z0-9%] commands after — no comments!)
printf '%s\nSC%%02\n' "$WIFI_PW" > "$SD_DIR/gpauto"
cp "$REPO_DIR/sdcard/scheduled_capture.sh" "$SD_DIR/scheduled_capture.sh"
chmod +x "$SD_DIR/scheduled_capture.sh" 2>/dev/null || true
cp "$BIN" "$SD_DIR/remote1_lcd"
chmod +x "$SD_DIR/remote1_lcd" 2>/dev/null || true

if [[ -n "$REMOTE_BSSID" ]]; then
    BSSID_LC="$(echo "$REMOTE_BSSID" | tr 'A-F' 'a-f')"
    if [[ ! "$BSSID_LC" =~ ^([0-9a-f]{2}:){5}[0-9a-f]{2}$ ]]; then
        echo "Error: remote_bssid must look like d4:d9:19:aa:bb:cc" >&2
        exit 1
    fi
    SUFFIX="$(echo "$BSSID_LC" | awk -F: '{print toupper($4 $5 $6)}')"
    printf 'RC_SSID="HERO-RC-%s"\nRC_BSSID="%s"\n' "$SUFFIX" "$BSSID_LC" > "$SD_DIR/remote1.conf"
    echo "Wrote $SD_DIR/remote1.conf (HERO-RC-$SUFFIX / $BSSID_LC)"
else
    echo "No BSSID passed — remote will be auto-discovered on first boot and saved to remote1.conf."
fi

sync
echo "Installed to $SD_DIR:"
ls -la "$SD_DIR/gpauto" "$SD_DIR/scheduled_capture.sh" "$SD_DIR/remote1_lcd"
echo ""
echo "Next steps:"
echo "  1. Safely eject the SD card and insert it into your GoPro."
echo "  2. Power on the GoPro."
echo "  3. Put your legacy Wi-Fi Smart Remote into Pairing Mode (once):"
echo "     Power remote OFF -> hold red Shutter button -> press Power/Mode -> release when pairing arrows appear."
echo "  4. Once the remote shows '1' camera paired, press the red Shutter button to exit pairing."
