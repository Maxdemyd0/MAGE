#!/bin/sh
# Exercises launch_metropolis.sh on Linux (virtual display, software GL / lavapipe). Run after build-and-test.sh in the same container.
# Copies the launcher next to the built runtime, starts the city for a few seconds and checks the exit status and the city log line.
set -e
CONFIG=${CONFIG:-Release}
cp /src/launch_metropolis.sh /build/bin/$CONFIG/launch_metropolis.sh
chmod +x /build/bin/$CONFIG/launch_metropolis.sh
cd /build/bin/$CONFIG
xvfb-run -a -s '-screen 0 1280x720x24 +extension GLX' timeout 180 ./launch_metropolis.sh --background --quit-after 12 > /build/launcher_test.log 2>&1 && echo "launcher: exit 0" || { echo "launcher: FAILED"; tail -n 40 /build/launcher_test.log; exit 1; }
grep -E "City:|retrying|OpenGL|Vulkan" /build/launcher_test.log | head -8
grep -q "static entities" /build/launcher_test.log && echo "launcher: city built OK" || { echo "launcher: city did not start"; exit 1; }
