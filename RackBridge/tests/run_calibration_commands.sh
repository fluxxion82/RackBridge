#!/bin/bash
# The calibration commands' pure parts (tests/calibration_commands_test.cpp): RackBridge/calibration_commands.h is
# header-only, so its doctest compiles with plain clang++ like the lease book's, under ASan and UBSan. No plug-in
# build, bridge, device or microphone.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/build
clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
  -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../engine/third_party \
  tests/calibration_commands_test.cpp -o tests/build/calibration_commands_test
tests/build/calibration_commands_test
