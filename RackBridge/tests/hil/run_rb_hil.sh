#!/bin/bash
# The hardware test host rb_hil (docs/plans/2026-10-28-hil-rig.md, Phase A).
#   RackBridge/tests/hil/run_rb_hil.sh build             compile and run hil_case_test (ASan, UBSan), then build rb_hil
#   RackBridge/tests/hil/run_rb_hil.sh selftest BUNDLE   build, then rb_hil --self-test with RACKBRIDGE_NO_DEVICE=1 and a
#                                                         scratch config, lock and TMPDIR (as run_vst3_smoke.sh)
# Both are safe with Live open: nothing is installed and no device is opened. The self-test appends lines to
# ~/Library/Logs/RackBridge/snapshots.log (the plug-in's snapshot log always goes there).
set -euo pipefail
cd "$(dirname "$0")/../.."   # RackBridge/
SDK=../../iPlug2/Dependencies/IPlug/VST3_SDK

build() {
  [ -d "$SDK/pluginterfaces" ] || { echo "run_rb_hil.sh: VST3 SDK not found at $SDK" >&2; exit 2; }
  mkdir -p tests/build
  clang++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -I . -I ../engine/include -I ../bridge/include -I ../engine/third_party \
    tests/hil/hil_case_test.cpp tests/hil/hil_case.cpp ../engine/src/config.cpp ../engine/src/ports.cpp \
    -o tests/build/hil_case_test
  tests/build/hil_case_test
  clang++ -std=c++17 -O2 -Wall -Wextra -fobjc-arc -I "$SDK" -I . -I ../engine/include -I ../bridge/include -I ../engine/third_party \
    tests/hil/rb_hil.mm tests/hil/hil_case.cpp ../engine/src/config.cpp ../engine/src/ports.cpp ../bridge/src/config_store.cpp \
    "$SDK/pluginterfaces/base/funknown.cpp" "$SDK/pluginterfaces/base/coreiids.cpp" "$SDK/public.sdk/source/vst/vstinitiids.cpp" \
    -framework CoreFoundation -framework Foundation -framework CoreAudio -o tests/build/rb_hil
}

selftest() {
  local bundle="$1"
  [ -d "$bundle" ] || { echo "run_rb_hil.sh: no bundle at $bundle" >&2; exit 2; }
  build
  SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/rackbridge-hil.XXXXXX")"
  mkdir -p "$SCRATCH/config" "$SCRATCH/lock" "$SCRATCH/tmp"
  RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/config" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" TMPDIR="$SCRATCH/tmp" \
    RACKBRIDGE_LOG=1 tests/build/rb_hil --self-test --bundle "$bundle" --case tests/hil/selftest-case.json
  # The bridge was constructed against the scratch directory, and never got as far as taking the hardware lock.
  [ -f "$SCRATCH/config/config.json" ] || { echo "FAIL: the bridge wrote no config.json to RACKBRIDGE_CONFIG_DIR" >&2; exit 1; }
  [ ! -e "$SCRATCH/lock/bridge.lock" ] || { echo "FAIL: the hardware lock was taken" >&2; exit 1; }
  rm -rf "$SCRATCH"
}

case "${1:-}" in
  build) [ $# -eq 1 ] || { echo "usage: $0 build" >&2; exit 2; }; build ;;
  selftest) [ $# -eq 2 ] || { echo "usage: $0 selftest /path/to/RackBridge.vst3" >&2; exit 2; }; selftest "$2" ;;
  *) echo "usage: $0 build | selftest /path/to/RackBridge.vst3" >&2; exit 2 ;;
esac
