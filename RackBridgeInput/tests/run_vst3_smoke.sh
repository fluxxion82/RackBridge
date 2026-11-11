#!/bin/bash
# RackBridge Input's VST3 smoke test. Pass the path of the built .vst3 bundle, e.g.
#   RackBridgeInput/tests/run_vst3_smoke.sh ~/Library/Audio/Plug-Ins/VST3/RackBridgeInput.vst3
# Runs it twice with RACKBRIDGE_NO_DEVICE=1 and a fresh RACKBRIDGE_CONFIG_DIR: without config.json (untrimmed: an input of
# 0.25 comes out as 0.25), then with a trim for ES-8 in 1 (gain 10.5, offset -0.1 V: (10.5 x 0.25 - 0.1) / 10 = 0.2525)
# and one for ES-8 in 3 (gain 9.5, offset 0.2 V: 0.2575), where the M7 state recall cases run (input_vst3_smoke.cpp).
# The effect must write nothing there (the trimmed config.json stays byte for byte) and take no lock.
set -euo pipefail
[ $# -eq 1 ] || { echo "usage: $0 /path/to/RackBridgeInput.vst3" >&2; exit 2; }
BUNDLE="$1"
[ -d "$BUNDLE" ] || { echo "run_vst3_smoke.sh: no bundle at $BUNDLE" >&2; exit 2; }
cd "$(dirname "$0")/.."
SDK=../../iPlug2/Dependencies/IPlug/VST3_SDK
[ -d "$SDK/pluginterfaces" ] || { echo "run_vst3_smoke.sh: VST3 SDK not found at $SDK" >&2; exit 2; }
mkdir -p tests/build
clang++ -std=c++17 -O2 -Wall -I "$SDK" tests/input_vst3_smoke.cpp \
  "$SDK/pluginterfaces/base/funknown.cpp" "$SDK/pluginterfaces/base/coreiids.cpp" \
  "$SDK/public.sdk/source/vst/vstinitiids.cpp" -framework CoreFoundation -o tests/build/input_vst3_smoke

SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/rackbridge-input-smoke.XXXXXX")"
trap 'rm -rf "$SCRATCH"' EXIT
mkdir -p "$SCRATCH/raw" "$SCRATCH/trimmed" "$SCRATCH/lock"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/raw" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_vst3_smoke "$BUNDLE" 0.25
cat > "$SCRATCH/trimmed/config.json" <<'JSON'
{"version":2,"deviceName":"Clarett","inputTrims":[{"deviceUid":"smoke:uid","input":1,"gain":10.5,"offset":-0.1,
 "reference":"es8.out2","referenceScale":1.0,"referenceOffset":0.0,"checkMv":[0.5,-0.5],"date":"2026-10-30T09:05:00"},
 {"deviceUid":"smoke:uid","input":3,"gain":9.5,"offset":0.2,
 "reference":"es8.out2","referenceScale":1.0,"referenceOffset":0.0,"checkMv":[0.5,-0.5],"date":"2026-10-30T09:05:00"}]}
JSON
cp -p "$SCRATCH/trimmed/config.json" "$SCRATCH/config.json.orig"
STAMP="$(stat -f '%i %Fm' "$SCRATCH/trimmed/config.json")"   # inode and mtime: an atomic or in-place rewrite changes one
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/trimmed" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_vst3_smoke "$BUNDLE" 0.2525 0.2575
[ -z "$(ls -A "$SCRATCH/raw")" ] || { echo "FAIL: the effect wrote into RACKBRIDGE_CONFIG_DIR" >&2; exit 1; }
cmp -s "$SCRATCH/trimmed/config.json" "$SCRATCH/config.json.orig" \
  && [ "$(stat -f '%i %Fm' "$SCRATCH/trimmed/config.json")" = "$STAMP" ] \
  || { echo "FAIL: the effect rewrote the trimmed config.json" >&2; exit 1; }
[ "$(ls -A "$SCRATCH/trimmed")" = "config.json" ] || { echo "FAIL: the effect wrote beside config.json" >&2; exit 1; }
[ -z "$(ls -A "$SCRATCH/lock")" ] || { echo "FAIL: the effect took a lock" >&2; exit 1; }
