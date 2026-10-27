#!/bin/bash
# RackBridge VST3 smoke test. Pass the path of a built macOS .vst3 bundle, e.g.
#   RackBridge/tests/run_vst3_smoke.sh ~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3
# No install or UI needed. The binary runs with RACKBRIDGE_NO_DEVICE=1 (the bridge opens and enumerates no
# hardware) and with RACKBRIDGE_CONFIG_DIR / RACKBRIDGE_LOCK_DIR in a fresh temporary directory (the bridge
# writes a default config.json at construction, and the hardware lock must not collide with a running Live).
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 /path/to/RackBridge.vst3" >&2; exit 2; }
BUNDLE="$1"
[ -d "$BUNDLE" ] || { echo "run_vst3_smoke.sh: no bundle at $BUNDLE" >&2; exit 2; }
cd "$(dirname "$0")/.."
SDK=../../iPlug2/Dependencies/IPlug/VST3_SDK
[ -d "$SDK/pluginterfaces" ] || { echo "run_vst3_smoke.sh: VST3 SDK not found at $SDK" >&2; exit 2; }
mkdir -p tests/build
clang++ -std=c++17 -O2 -Wall -I "$SDK" tests/vst3_smoke.cpp \
  "$SDK/pluginterfaces/base/funknown.cpp" "$SDK/pluginterfaces/base/coreiids.cpp" \
  "$SDK/public.sdk/source/vst/vstinitiids.cpp" -framework CoreFoundation -o tests/build/vst3_smoke

SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/rackbridge-smoke.XXXXXX")"
trap 'rm -rf "$SCRATCH"' EXIT
mkdir -p "$SCRATCH/config" "$SCRATCH/lock"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/config" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/vst3_smoke "$BUNDLE"
# The bridge was constructed against the temporary directory, and never got as far as taking the hardware lock.
[ -f "$SCRATCH/config/config.json" ] || { echo "FAIL: the bridge wrote no config.json to RACKBRIDGE_CONFIG_DIR" >&2; exit 1; }
[ ! -e "$SCRATCH/lock/bridge.lock" ] || { echo "FAIL: the hardware lock was taken" >&2; exit 1; }
