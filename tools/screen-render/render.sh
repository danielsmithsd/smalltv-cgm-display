#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Render the display's screens (demo data) into docs/images/ for the README.
# Needs the firmware built once (./build.sh) so the Adafruit GFX sources exist.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
GFX="$(find "$ROOT/src/.pio/libdeps" -maxdepth 2 -type d -name 'Adafruit GFX Library' | head -1)"
[ -n "$GFX" ] || { echo "Adafruit GFX not found: run ./build.sh first" >&2; exit 1; }
OUT="$ROOT/docs/images"; TMP="$(mktemp -d)"
mkdir -p "$OUT"
c++ -std=c++17 -O1 -w -DARDUINO=100 -I"$HERE/shim" -I"$GFX" "$HERE/render.cpp" "$GFX/Adafruit_GFX.cpp" -o "$TMP/render"
"$TMP/render" "$TMP"
for f in "$TMP"/*.bmp; do
  sips -s format png "$f" --out "$OUT/$(basename "${f%.bmp}").png" >/dev/null
done
rm -rf "$TMP"
ls "$OUT"/screen-*.png
