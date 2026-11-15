#!/bin/bash
# The hardware test host rb_hil (docs/plans/2026-10-28-hil-rig.md, Phase A).
#   RackBridge/tests/hil/run_rb_hil.sh build             compile and run hil_case_test (ASan, UBSan), build rb_hil, and
#                                                         check its Live refusal against a stand-in process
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
    tests/hil/hil_case_test.cpp tests/hil/hil_case.cpp ../engine/src/config.cpp ../engine/src/studio.cpp ../engine/src/module_catalogue.cpp ../engine/src/studio_table.cpp ../engine/src/device_output_table.cpp ../engine/src/routes.cpp \
    ../engine/src/pitch.cpp ../engine/src/modulators.cpp \
    -o tests/build/hil_case_test
  tests/build/hil_case_test
  clang++ -std=c++17 -O2 -Wall -Wextra -fobjc-arc -I "$SDK" -I . -I ../engine/include -I ../bridge/include -I ../engine/third_party \
    tests/hil/rb_hil.mm tests/hil/hil_case.cpp ../engine/src/config.cpp ../engine/src/studio.cpp ../engine/src/module_catalogue.cpp ../engine/src/studio_table.cpp ../engine/src/device_output_table.cpp ../engine/src/routes.cpp \
    ../engine/src/pitch.cpp ../engine/src/modulators.cpp ../bridge/src/config_store.cpp \
    "$SDK/pluginterfaces/base/funknown.cpp" "$SDK/pluginterfaces/base/coreiids.cpp" "$SDK/public.sdk/source/vst/vstinitiids.cpp" \
    -framework CoreFoundation -framework Foundation -framework CoreAudio -o tests/build/rb_hil
  refusals
}

# --hardware refuses while a process named like Live runs (exit 3), before any bundle or device. A stand-in
# ".../Contents/MacOS/Live" sleeps for the check; RACKBRIDGE_LOCK_DIR makes a missed refusal exit 2, not run.
refusals() {
  local dir="tests/build/fake-live/Fake Live.app/Contents/MacOS"
  mkdir -p "$dir"
  printf '#include <unistd.h>\nint main(void) { sleep(30); return 0; }\n' | clang -x c - -o "$dir/Live"
  "$dir/Live" & local pid=$!
  local code=0
  RACKBRIDGE_HIL=1 RACKBRIDGE_LOCK_DIR="$(pwd)/tests/build/fake-live/lock" \
    tests/build/rb_hil --hardware --bundle /nonexistent --case tests/hil/hw-cv-zero.json >/dev/null 2>&1 || code=$?
  kill "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  [ "$code" -eq 3 ] || { echo "FAIL: rb_hil --hardware with Live running exited $code, not 3" >&2; exit 1; }
  echo "rb_hil refuses --hardware while Live runs: OK"
}

selftest() {
  local bundle="$1"
  [ -d "$bundle" ] || { echo "run_rb_hil.sh: no bundle at $bundle" >&2; exit 2; }
  build
  SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/rackbridge-hil.XXXXXX")"
  mkdir -p "$SCRATCH/config" "$SCRATCH/lock" "$SCRATCH/tmp"
  # A missing config.json is an empty setup (Phase G), which has no es8.out1 / es5.gate1: start from the studio the old
  # built-in default was (Clarett, an ES-8 on ADAT, the ES-5 on it), so the case's ports exist without a device.
  cp ../scripts/hil/fixtures/config-v2-default.v3.expected.json "$SCRATCH/config/config.json"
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
