#!/usr/bin/env sh
# MAGE - Project Metropolis launcher (Linux). Looks for MAGE_Runtime next to this script or in build/bin[/Release].
# Extra arguments are passed through, e.g.  ./launch_metropolis.sh --city-mode showcase --city-hour 19
# Status: this script has NOT been run on Linux (the project has only been built and tested on Windows for the city demo).
HERE="$(cd "$(dirname "$0")" && pwd)"
EXE=""
for p in "$HERE/MAGE_Runtime" "$HERE/bin/MAGE_Runtime" "$HERE/build/bin/MAGE_Runtime" "$HERE/build/bin/Release/MAGE_Runtime"; do
  if [ -x "$p" ]; then EXE="$p"; break; fi
done
if [ -z "$EXE" ]; then
  echo "MAGE_Runtime not found. Build it first:" >&2
  echo "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target MAGE_Runtime" >&2
  exit 1
fi
cd "$(dirname "$EXE")" || exit 1
"$EXE" --city --vulkan --raster "$@" && exit 0
echo "MAGE exited with an error; retrying on the OpenGL display path..." >&2
exec "$EXE" --city --gl --raster "$@"
