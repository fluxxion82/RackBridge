#!/usr/bin/env bash
# Builds the timing spike. Runs test_spike_math (no device), then compiles timing_spike into build/ (git-ignored).
# It never runs timing_spike: that opens audio devices (see README.md).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
xcrun clang++ -std=c++17 -Wall -Wextra -Werror test_spike_math.cpp -o build/test_spike_math
./build/test_spike_math
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -fobjc-arc timing_spike.mm -framework CoreAudio -framework Foundation -o build/timing_spike
echo "built build/timing_spike (not run: it opens audio devices)"
