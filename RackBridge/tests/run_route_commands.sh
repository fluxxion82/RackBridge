#!/bin/bash
# The route commands' pure parts (tests/route_commands_test.cpp): RackBridge/route_commands.h is header-only, but it
# calls the engine's route and state functions, so the engine sources they live in are compiled with it, under ASan
# and UBSan like the calibration commands' test; M6: with the renderer, which renders the fading removal's bank. No
# plug-in build, bridge, device or microphone. M7 Task 18: with the Hardware page's commands (tests/studio_commands_test.cpp,
# studio_commands.h) and the engine's studio_apply.cpp they call.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/build
clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
  -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../engine/third_party -I ../bridge/include \
  tests/route_commands_test.cpp tests/studio_commands_test.cpp ../engine/src/config.cpp ../engine/src/studio_apply.cpp ../engine/src/studio.cpp ../engine/src/module_catalogue.cpp ../engine/src/routes.cpp ../engine/src/pitch.cpp \
  ../bridge/src/io_core.cpp ../engine/src/cycle_anchor.cpp ../engine/src/live_timeline.cpp ../engine/src/timeline_filter.cpp \
  ../engine/src/studio_table.cpp ../engine/src/device_output_table.cpp ../engine/src/input_trim.cpp ../engine/src/modulators.cpp ../engine/src/renderer.cpp \
  ../engine/src/es5.cpp ../engine/src/clock_generator.cpp -o tests/build/route_commands_test
tests/build/route_commands_test
