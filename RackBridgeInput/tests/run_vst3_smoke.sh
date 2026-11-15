#!/bin/bash
# RackBridge Input's VST3 smoke test. Pass the path of the built .vst3 bundle, e.g.
#   RackBridgeInput/tests/run_vst3_smoke.sh ~/Library/Audio/Plug-Ins/VST3/RackBridgeInput.vst3
# Runs it with RACKBRIDGE_NO_DEVICE=1 and a fresh RACKBRIDGE_CONFIG_DIR: without config.json (phase G: a new install's
# setup is empty, so there is no input port and the input 0.25 comes out as literal 0); with the v0.1 studio as a fixture
# (scripts/hil/fixtures/config-v2-default.v3.expected.json: an ES-8 on Live's device, untrimmed: 0.25 comes out as 0.25);
# then with a trim for ES-8 in 1 (gain 10.5, offset -0.1 V: (10.5 x 0.25 - 0.1) / 10 = 0.2525)
# and one for ES-8 in 3 (gain 9.5, offset 0.2 V: 0.2575), where the M7 state recall cases run (input_vst3_smoke.cpp);
# then (M7 Task 19a) with a v3 studio whose Live device is not the ES-8's: es8.in1 is captured directly (by UID), the
# capture hub is disabled by RACKBRIDGE_NO_DEVICE=1, so the input 0.25 comes out as literal 0; then (gate F #3) with a
# refused v3 studio (an ES-8 on its own device, then a module the reader does not know, Live's device after it): the
# partial studio is never used, so es8.in1 is not host audio: literal 0 again.
# The effect must write nothing there (each config.json stays byte for byte) and take no lock.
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
mkdir -p "$SCRATCH/raw" "$SCRATCH/studio" "$SCRATCH/trimmed" "$SCRATCH/direct" "$SCRATCH/refused" "$SCRATCH/lock"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/raw" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_vst3_smoke "$BUNDLE" 0
cp ../scripts/hil/fixtures/config-v2-default.v3.expected.json "$SCRATCH/studio/config.json"
cp -p "$SCRATCH/studio/config.json" "$SCRATCH/studio.json.orig"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/studio" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_vst3_smoke "$BUNDLE" 0.25
cmp -s "$SCRATCH/studio/config.json" "$SCRATCH/studio.json.orig" \
  || { echo "FAIL: the effect rewrote the studio case's config.json" >&2; exit 1; }
[ "$(ls -A "$SCRATCH/studio")" = "config.json" ] || { echo "FAIL: the effect wrote beside config.json" >&2; exit 1; }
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
cat > "$SCRATCH/direct/config.json" <<'JSON'
{"version":3,"devices":[{"id":"dev1","uid":"smoke:es8","name":"ES-8"}],"liveDevice":{"uid":"smoke:clarett","name":"Clarett 8Pre","channel":1},"modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]}]}
JSON
cp -p "$SCRATCH/direct/config.json" "$SCRATCH/direct.json.orig"
STAMP="$(stat -f '%i %Fm' "$SCRATCH/direct/config.json")"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/direct" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_vst3_smoke "$BUNDLE" 0
cmp -s "$SCRATCH/direct/config.json" "$SCRATCH/direct.json.orig" \
  && [ "$(stat -f '%i %Fm' "$SCRATCH/direct/config.json")" = "$STAMP" ] \
  || { echo "FAIL: the effect rewrote the direct case's config.json" >&2; exit 1; }
[ "$(ls -A "$SCRATCH/direct")" = "config.json" ] || { echo "FAIL: the effect wrote beside config.json" >&2; exit 1; }
[ -z "$(ls -A "$SCRATCH/lock")" ] || { echo "FAIL: the effect took a lock" >&2; exit 1; }
cat > "$SCRATCH/refused/config.json" <<'JSON'
{"version":3,"devices":[{"id":"dev1","uid":"smoke:es8","name":"ES-8"}],"modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},{"id":"x1","type":"es99","label":"X","device":"dev1"}],"liveDevice":{"uid":"smoke:clarett","name":"Clarett 8Pre","channel":1}}
JSON
cp -p "$SCRATCH/refused/config.json" "$SCRATCH/refused.json.orig"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/refused" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_vst3_smoke "$BUNDLE" 0
cmp -s "$SCRATCH/refused/config.json" "$SCRATCH/refused.json.orig" \
  || { echo "FAIL: the effect rewrote the refused case's config.json" >&2; exit 1; }
[ "$(ls -A "$SCRATCH/refused")" = "config.json" ] || { echo "FAIL: the effect wrote beside config.json" >&2; exit 1; }
[ -z "$(ls -A "$SCRATCH/lock")" ] || { echo "FAIL: the effect took a lock" >&2; exit 1; }
