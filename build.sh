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
#   ./build.sh --installer           build the small installer instead
#   ./build.sh --release             build both, write release files to ./dist
#
# Images are signed with ~/.config/smalltv-cgm-display/signing-key.pem (or
# $SIGNING_KEY). Devices running official builds only install signed images
# (recovery mode accepts any). Without the key, builds are unsigned.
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
MODE="firmware"
SIGNING_KEY="${SIGNING_KEY:-$HOME/.config/smalltv-cgm-display/signing-key.pem}"

while [ $# -gt 0 ]; do
  case "$1" in
    --upload) UPLOAD_HOST="${2:?--upload needs an IP or hostname}"; shift 2 ;;
    --out)    OUT="${2:?--out needs a path}"; shift 2 ;;
    --installer) MODE="installer"; shift ;;
    --release) MODE="release"; shift ;;
    -h|--help) sed -n '2,17p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

# Unique build stamp: shown at /info, used to confirm an upload took effect.
BUILD_ID="$(date +%Y%m%d-%H%M%S)"
FW_VERSION=$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' "$SRC/main.cpp")
export PLATFORMIO_BUILD_DIR="$ROOT/.pio-build"

if [ ! -x "$VENV/bin/pio" ]; then
  echo "==> Setting up PlatformIO in $VENV"
  python3 -m venv "$VENV"
  "$VENV/bin/pip" install -q --upgrade pip
  "$VENV/bin/pip" install -q platformio
fi

# sign <in> <out>: append the release signature (or copy unsigned without a key).
sign() {
  local signer
  signer="$(ls -d "$HOME"/.platformio/packages/framework-arduinoespressif8266/tools/signing.py 2>/dev/null | head -1)"
  if [ -f "$SIGNING_KEY" ] && [ -n "$signer" ]; then
    python3 "$signer" --mode sign --privatekey "$SIGNING_KEY" --bin "$1" --out "$2" 2>/dev/null
    echo "    signed with $SIGNING_KEY"
  else
    cp "$1" "$2"
    echo "    WARNING: unsigned (no key at $SIGNING_KEY). Devices on official builds will refuse it;" >&2
    echo "             install it from recovery mode instead." >&2
  fi
}

# build_firmware <out.bin>
build_firmware() {
  # platformio.ini lives next to main.cpp in ./src, so point PlatformIO's source
  # dir at ./src itself and keep build output out of the source tree.
  echo "==> Building firmware $FW_VERSION (build $BUILD_ID)"
  PLATFORMIO_SRC_DIR="$SRC" PLATFORMIO_BUILD_FLAGS="-DFW_BUILD=\\\"$BUILD_ID\\\"" \
    "$VENV/bin/pio" run -d "$SRC" -e "$ENV_NAME"
  local bin="$PLATFORMIO_BUILD_DIR/$ENV_NAME/firmware.bin"
  # Refuse to ship a build that lacks the update route or the build stamp.
  grep -q "/update" "$bin" || { echo "ERROR: built firmware has no /update route." >&2; exit 1; }
  grep -q "$BUILD_ID" "$bin" || { echo "ERROR: build stamp $BUILD_ID not found in firmware." >&2; exit 1; }
  sign "$bin" "$1"
  # Keep every build so any version can be re-flashed later.
  mkdir -p "$ROOT/builds"
  cp "$1" "$ROOT/builds/cgm-display-v${FW_VERSION}-${BUILD_ID}.bin"
}

# build_installer <out.bin>
build_installer() {
  echo "==> Building installer $FW_VERSION"
  PLATFORMIO_SRC_DIR="$ROOT/installer" PLATFORMIO_BUILD_DIR="$ROOT/.pio-build-installer" \
    PLATFORMIO_BUILD_FLAGS="-DINSTALLER_VERSION=\\\"$FW_VERSION\\\"" \
    "$VENV/bin/pio" run -d "$ROOT/installer" -e installer
  sign "$ROOT/.pio-build-installer/installer/firmware.bin" "$1"
  # The stock GeekMagic updater has about 524 KB of room.
  local size; size=$(stat -f%z "$1" 2>/dev/null || stat -c%s "$1")
  [ "$size" -lt 480000 ] || { echo "ERROR: installer is $size bytes; it must stay well under 524 KB." >&2; exit 1; }
  echo "    installer: $1 ($size bytes)"
}

case "$MODE" in
  installer)
    build_installer "$ROOT/cgm-display-installer.bin"
    exit 0 ;;
  release)
    DIST="$ROOT/dist"; rm -rf "$DIST"; mkdir -p "$DIST"
    [ -f "$SIGNING_KEY" ] || { echo "ERROR: releases must be signed; no key at $SIGNING_KEY" >&2; exit 1; }
    build_firmware "$DIST/smalltv-cgm-display-v$FW_VERSION.bin"
    cp "$DIST/smalltv-cgm-display-v$FW_VERSION.bin" "$DIST/smalltv-cgm-display.bin"  # fixed name for auto-update
    build_installer "$DIST/smalltv-cgm-display-installer-v$FW_VERSION.bin"
    echo; echo "==> Release files in $DIST:"; ls -l "$DIST"
    exit 0 ;;
esac

build_firmware "$OUT"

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
