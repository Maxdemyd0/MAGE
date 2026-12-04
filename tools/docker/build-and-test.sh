#!/bin/sh
# Copy the read-only source mount to a writable tree (the C# build writes obj/ next to its sources),
# then configure, build and run the headless ctest suites. CONFIG defaults to Release.
set -e
CONFIG=${CONFIG:-Release}
mkdir -p /work
tar -C /src --exclude=./build --exclude=./build-static --exclude=./.git -cf - . | tar -C /work -xf -
cmake -S /work -B /build -G Ninja -DCMAKE_BUILD_TYPE=$CONFIG ${CMAKE_EXTRA}
cmake --build /build -j$(nproc) -- -k 0
cd /build && ctest --output-on-failure
# Runtime smoke test on a virtual display with Mesa llvmpipe (software GL 4.5 / lavapipe: no ray tracing,
# so this checks start-up, scripting, streaming and shutdown, not performance).
cd /build/bin/$CONFIG
xvfb-run -a -s '-screen 0 1280x720x24 +extension GLX' timeout 120 ./MAGE_Runtime --env-demo --background --quit-after 5 > /build/runtime_smoke.log 2>&1 && echo "runtime smoke: OK" || { echo "runtime smoke: FAILED"; tail -n 30 /build/runtime_smoke.log; exit 1; }
