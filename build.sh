#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build the CGM display firmware (ESP8266 / GeekMagic SmallTV-Ultra) from ./src,
# and optionally upload it over WiFi.
#
# Usage:
#   ./build.sh                       build -> ./cgm-display-firmware.bin
#   ./build.sh --upload <ip|host>    build, upload to http://<ip>/update, then
#                                    wait until the device reports the new build
#   ./build.sh --out <file.bin>      choose the output path
#
# First run creates ./.venv with PlatformIO and downloads the ESP8266 toolchain
# (a few minutes). Later runs reuse both.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$ROOT/src"
VENV="$ROOT/.venv"
OUT="$ROOT/cgm-display-firmware.bin"
ENV_NAME="smalltv_ultra"
UPLOAD_HOST=""

while [ $# -gt 0 ]; do
  case "$1" in
    --upload) UPLOAD_HOST="${2:?--upload needs an IP or hostname}"; shift 2 ;;
    --out)    OUT="${2:?--out needs a path}"; shift 2 ;;
    -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

# platformio.ini lives next to main.cpp in ./src, so point PlatformIO's source
# dir at ./src itself and keep build output out of the source tree.
export PLATFORMIO_SRC_DIR="$SRC"
export PLATFORMIO_BUILD_DIR="$ROOT/.pio-build"

# Unique build stamp: shown at /info, used to confirm an upload took effect.
BUILD_ID="$(date +%Y%m%d-%H%M%S)"
export PLATFORMIO_BUILD_FLAGS="-DFW_BUILD=\\\"$BUILD_ID\\\""

if [ ! -x "$VENV/bin/pio" ]; then
  echo "==> Setting up PlatformIO in $VENV"
  python3 -m venv "$VENV"
  "$VENV/bin/pip" install -q --upgrade pip
  "$VENV/bin/pip" install -q platformio
fi

echo "==> Building (build $BUILD_ID)"
"$VENV/bin/pio" run -d "$SRC" -e "$ENV_NAME"

BIN="$PLATFORMIO_BUILD_DIR/$ENV_NAME/firmware.bin"
cp "$BIN" "$OUT"
# Keep every build so any version can be re-flashed later.
FW_VERSION=$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' "$SRC/main.cpp")
mkdir -p "$ROOT/builds"
cp "$BIN" "$ROOT/builds/cgm-display-v${FW_VERSION}-${BUILD_ID}.bin"

# Refuse to ship a build that lacks the update route in its common setup.
if ! grep -q "/update" "$BIN"; then
  echo "ERROR: built firmware has no /update route; refusing to continue." >&2
  exit 1
fi
if ! grep -q "$BUILD_ID" "$BIN"; then
  echo "ERROR: build stamp $BUILD_ID not found in firmware; FW_BUILD flag not applied." >&2
  exit 1
fi

SIZE=$(stat -f%z "$OUT" 2>/dev/null || stat -c%s "$OUT")
echo
echo "==> Firmware: $OUT"
echo "    Build:    $BUILD_ID"
echo "    Size:     $SIZE bytes"
echo "    SHA-256:  $(shasum -a 256 "$OUT" | cut -d' ' -f1)"

if [ -z "$UPLOAD_HOST" ]; then
  echo
  echo "Upload with: ./build.sh --upload <device-ip>   (or open http://<device-ip>/update)"
  exit 0
fi

echo
echo "==> Device before upload:"
BEFORE=$(curl -fsS -m 10 "http://$UPLOAD_HOST/info" 2>/dev/null || true)
echo "    ${BEFORE:-(no /info - older firmware)}"

# The device keeps running its current firmware if an image doesn't fit, but
# check here anyway so we never even try.
OTA_SPACE=$(echo "$BEFORE" | sed -n 's/.*"ota_space":\([0-9]*\).*/\1/p')
if [ -n "$OTA_SPACE" ] && [ "$SIZE" -gt "$OTA_SPACE" ]; then
  echo "ERROR: image is $SIZE bytes but the device only has room for $OTA_SPACE." >&2
  exit 1
fi

# Opening /update pauses the device's glucose polling for a few minutes. This
# request only returns once any in-progress poll has finished.
curl -fsS -m 60 -o /dev/null "http://$UPLOAD_HOST/update" || true

echo "==> Uploading to http://$UPLOAD_HOST/update"
# The device may be mid-way through a LibreLinkUp poll; allow for that and retry once.
for attempt in 1 2; do
  if RESP=$(curl -sS -m 120 -F "firmware=@$OUT" "http://$UPLOAD_HOST/update"); then
    echo "    response: $(echo "$RESP" | sed 's/<[^>]*>//g' | tr -s ' \n' ' ' | head -c 200)"
    case "$RESP" in
      *Success*|*success*|*Rebooting*|*rebooting*) break ;;
    esac
    echo "ERROR: device did not report success." >&2
    exit 1
  fi
  [ "$attempt" = 2 ] && { echo "ERROR: upload failed twice." >&2; exit 1; }
  echo "    upload attempt $attempt failed, retrying in 10 s..."
  sleep 10
done

echo "==> Waiting for the device to come back with build $BUILD_ID"
for i in $(seq 1 45); do
  INFO=$(curl -fsS -m 3 "http://$UPLOAD_HOST/info" 2>/dev/null || true)
  if echo "$INFO" | grep -q "\"build\":\"$BUILD_ID\""; then
    echo "    $INFO"
    echo "==> OK: device is running build $BUILD_ID"
    exit 0
  fi
  sleep 2
done
echo "ERROR: device did not report build $BUILD_ID within 90 s." >&2
echo "Last /info: ${INFO:-none}" >&2
exit 1
