#!/bin/bash
# RackBridge Input's pure parts (tests/input_effect_test.cpp): input_effect_core.h with the engine sources it calls
# (config.json, the trims), a doctest under ASan and UBSan. No plug-in build, device or bridge.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/build
clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
  -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../engine/third_party \
  tests/input_effect_test.cpp ../engine/src/config.cpp ../engine/src/studio.cpp ../engine/src/module_catalogue.cpp ../engine/src/routes.cpp ../engine/src/pitch.cpp \
  ../engine/src/studio_table.cpp ../engine/src/device_output_table.cpp ../engine/src/input_trim.cpp ../engine/src/modulators.cpp -o tests/build/input_effect_test
tests/build/input_effect_test
