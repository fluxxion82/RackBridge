#!/bin/bash
# RackBridge Input's AU state recall (M7 Task 19): tests/input_au_recall.mm against the installed component (aufx RBIn
# Ster; check.sh --plugin section 5b, after auval, Live closed), or against the bundle given (registered in the test's
# process only, nothing installed):
#   RackBridgeInput/tests/run_au_recall.sh [/path/to/RackBridgeInput.component]
# Runs with RACKBRIDGE_NO_DEVICE=1 and a fresh RACKBRIDGE_CONFIG_DIR holding trims for ES-8 in 1 (gain 10.5, offset
# -0.1 V: 0.2525 for an input of 0.25) and ES-8 in 3 (gain 9.5, offset 0.2 V: 0.2575). The effect must write nothing
# there and take no lock.
set -euo pipefail
[ $# -le 1 ] || { echo "usage: $0 [/path/to/RackBridgeInput.component]" >&2; exit 2; }
BUNDLE=()
if [ $# -eq 1 ]; then   # absolute before the cd below: a relative bundle path stays valid
  [ -d "$1" ] || { echo "run_au_recall.sh: no bundle at $1" >&2; exit 2; }
  BUNDLE=("$(cd "$1" && pwd)")
fi
cd "$(dirname "$0")/.."
mkdir -p tests/build
clang++ -std=c++17 -O2 -Wall -Wextra -fobjc-arc tests/input_au_recall.mm -framework AudioToolbox -framework CoreFoundation \
  -o tests/build/input_au_recall

SCRATCH="$(mktemp -d "${TMPDIR:-/tmp}/rackbridge-input-au-recall.XXXXXX")"
trap 'rm -rf "$SCRATCH"' EXIT
mkdir -p "$SCRATCH/config" "$SCRATCH/lock"
cat > "$SCRATCH/config/config.json" <<'JSON'
{"version":2,"deviceName":"Clarett","inputTrims":[{"deviceUid":"smoke:uid","input":1,"gain":10.5,"offset":-0.1,
 "reference":"es8.out2","referenceScale":1.0,"referenceOffset":0.0,"checkMv":[0.5,-0.5],"date":"2026-10-30T09:05:00"},
 {"deviceUid":"smoke:uid","input":3,"gain":9.5,"offset":0.2,
 "reference":"es8.out2","referenceScale":1.0,"referenceOffset":0.0,"checkMv":[0.5,-0.5],"date":"2026-10-30T09:05:00"}]}
JSON
cp -p "$SCRATCH/config/config.json" "$SCRATCH/config.json.orig"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$SCRATCH/config" RACKBRIDGE_LOCK_DIR="$SCRATCH/lock" \
  tests/build/input_au_recall 0.2525 0.2575 ${BUNDLE[@]+"${BUNDLE[@]}"}
cmp -s "$SCRATCH/config/config.json" "$SCRATCH/config.json.orig" \
  || { echo "FAIL: the effect rewrote config.json" >&2; exit 1; }
[ "$(ls -A "$SCRATCH/config")" = "config.json" ] || { echo "FAIL: the effect wrote beside config.json" >&2; exit 1; }
[ -z "$(ls -A "$SCRATCH/lock")" ] || { echo "FAIL: the effect took a lock" >&2; exit 1; }
