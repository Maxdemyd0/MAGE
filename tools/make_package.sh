#!/usr/bin/env bash
# Builds the playable Windows package from a finished Release build.
#   tools/make_package.sh <bin-dir> <out-dir> <label>
# e.g. tools/make_package.sh build/clean/bin/Release dist/MAGE-Metropolis "main de52f7f, no gameplay"
set -e
BIN="$1"; OUT="$2"; LABEL="${3:-unlabelled}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -f "$BIN/MAGE_Runtime.exe" ] || { echo "no MAGE_Runtime.exe in $BIN"; exit 1; }
rm -rf "$OUT.new"; mkdir -p "$OUT.new/docs"
for f in MAGE_Runtime.exe MAGE_Engine.dll nethost.dll mage_runtime.ini; do [ -f "$BIN/$f" ] && cp "$BIN/$f" "$OUT.new/"; done
cp -r "$BIN/assets" "$BIN/shaders" "$OUT.new/"
[ -d "$BIN/Scripts" ] && cp -r "$BIN/Scripts" "$OUT.new/"
cp "$ROOT/Launch_Metropolis.bat" "$OUT.new/"
cp "$ROOT"/release/*.md "$OUT.new/docs/"
cp -r "$ROOT/release/screenshots" "$ROOT/release/video" "$OUT.new/docs/"
echo "$LABEL" > "$OUT.new/BUILD.txt"
git -C "$ROOT" rev-parse HEAD >> "$OUT.new/BUILD.txt"
rm -rf "$OUT"; mv "$OUT.new" "$OUT"
echo "package written to $OUT"; du -sh "$OUT"
