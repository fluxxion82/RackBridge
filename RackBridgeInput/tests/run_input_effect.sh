#!/bin/bash
# RackBridge Input's pure parts (tests/input_effect_test.cpp): input_effect_core.h with the engine sources it calls
# (config.json, the studio and its table, the trims), a doctest under ASan and UBSan, then (M7 Task 19) the concurrency
# cases again under TSan (the processing snapshot's seqlock against its writers and automation; Task 19a: every direct
# capture case, the ring's writer and readers and the render pins among them). No plug-in build or device; of the bridge
# only the header-only capture_ring.h.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/build
SOURCES=(tests/input_effect_test.cpp ../engine/src/config.cpp ../engine/src/studio.cpp ../engine/src/module_catalogue.cpp
  ../engine/src/routes.cpp ../engine/src/pitch.cpp ../engine/src/studio_table.cpp ../engine/src/device_output_table.cpp
  ../engine/src/input_trim.cpp ../engine/src/modulators.cpp)
clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
  -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../bridge/include -I ../engine/third_party \
  "${SOURCES[@]}" -o tests/build/input_effect_test
tests/build/input_effect_test
clang++ -std=c++17 -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
  -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../bridge/include -I ../engine/third_party \
  "${SOURCES[@]}" -o tests/build/input_effect_test_tsan
echo "TSan: the concurrency and direct capture cases"
TSAN_OPTIONS="halt_on_error=1" tests/build/input_effect_test_tsan --test-case="M7 concurrency*,M7: direct capture*"
