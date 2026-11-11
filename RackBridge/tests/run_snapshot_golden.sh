#!/bin/bash
# Golden test for the editor snapshot (tests/snapshot_golden.cpp): compiles RackBridge/snapshot_json.cpp, the
# serialisation the plug-in runs, and compares its output byte for byte with the fixtures the Swift decoder's
# tests read (tests/RackBridgeUICoreTests/Fixtures). Needs no plug-in build, bridge or device.
#   RackBridge/tests/run_snapshot_golden.sh                              compare
#   RACKBRIDGE_WRITE_FIXTURES=1 RackBridge/tests/run_snapshot_golden.sh  rewrite the fixtures (then run swift test)
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p tests/build
# Schema 7: the builders call the engine (studioJson, StudioTable), so the engine sources they reach are compiled in.
clang++ -std=c++17 -O1 -Wall -Wextra -Wpedantic -Wshadow -Werror -I . -I ../engine/include -I ../engine/third_party \
  tests/snapshot_golden.cpp snapshot_json.cpp ../engine/src/config.cpp ../engine/src/studio.cpp \
  ../engine/src/module_catalogue.cpp ../engine/src/studio_table.cpp ../engine/src/routes.cpp ../engine/src/pitch.cpp \
  ../engine/src/modulators.cpp ../engine/src/studio_apply.cpp -o tests/build/snapshot_golden
FIXTURES=tests/RackBridgeUICoreTests/Fixtures
if [ "${RACKBRIDGE_WRITE_FIXTURES:-0}" != "0" ]; then
  mkdir -p "$FIXTURES"
  tests/build/snapshot_golden "$FIXTURES" --write
else
  tests/build/snapshot_golden "$FIXTURES"
fi
