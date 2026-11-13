#!/usr/bin/env bash
# One-shot check: runs every test suite of the repo, each section timed and wrapped in `timeout`, stopping at
# the first failure and printing a PASS/FAIL table at the end. Runs from any cwd (the repo root is resolved
# from this script's location).
#
#   scripts/check.sh            engine Debug build + ctest (section 1) only
#   scripts/check.sh --timing   ... plus the engine in Release (1b): the pitch detector's 1 s window under 10 ms
#   scripts/check.sh --ubsan    ... plus the engine (2) and the bridge (4b, when bridge/CMakeLists.txt exists) under UndefinedBehaviorSanitizer
#   scripts/check.sh --asan     ... plus the engine (2a) and the bridge (4c, when bridge/CMakeLists.txt exists) under AddressSanitizer
#   scripts/check.sh --tsan     ... plus the engine (2b) and the bridge (4a, when bridge/CMakeLists.txt exists) under ThreadSanitizer
#   scripts/check.sh --swift    ... plus `swift test` in RackBridge/ (when RackBridge/Package.swift exists)
#   scripts/check.sh --bridge   ... plus the CoreAudio bridge tests (when bridge/CMakeLists.txt exists)
#   scripts/check.sh --plugin   ... plus the snapshot golden test, the lease book's, calibration and route commands' tests, the Xcode schemes
#                               macOS-VST3, macOS-APP and macOS-AUv2 (no signing), the VST3 smoke test, then auval
#                               on the installed AU
#                               (section 5a; skipped only when auval is missing), and the rb_hil self-test; M4: RackBridge
#                               Input's doctest, its VST3 and AUv2 schemes, its VST3 smoke test, auval and (M7) its AU
#                               state recall host (section 5b)
#                               (RACKBRIDGE_NO_DEVICE=1; also builds rb_hil)
#   scripts/check.sh --hil      ... plus a build of rb_hil (the hardware test host), the HIL orchestrator's unit tests and
#                               its --dry-run (no device, no scope, nothing installed; safe with Live open). Never part of
#                               --all; the real run is scripts/hil/run.py (docs/testing/hil-rig.md)
#   scripts/check.sh --all      everything except --hil
# Flags combine; section 1 always runs first. Sections whose sources do not exist yet (engine/CMakeLists.txt,
# bridge/CMakeLists.txt, RackBridge/Package.swift) are reported as skipped, not failed.
#
# Sanitizers: UBSan, ASan and TSan each get their own build directory. On Apple clang 17 (Xcode 16) ASan
# deadlocked before main() and TSan hung, which is why every sanitizer step has a hard timeout; since
# Apple clang 21 (Xcode 27.1, 2026-10-24) all three run the full suite cleanly. `--all` includes them.

set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT" || exit 2

DEFAULT_TIMEOUT=300
UBSAN_TIMEOUT=600
PLUGIN_TIMEOUT=600   # a cold xcodebuild of the plug-in exceeds the default

want_ubsan=0 want_asan=0 want_tsan=0 want_swift=0 want_bridge=0 want_plugin=0 want_hil=0 want_timing=0
for arg in "$@"; do
    case "$arg" in
        --ubsan) want_ubsan=1 ;;
        --asan) want_asan=1 ;;
        --tsan) want_tsan=1 ;;
        --swift) want_swift=1 ;;
        --bridge) want_bridge=1 ;;
        --plugin) want_plugin=1 ;;
        --hil) want_hil=1 ;;
        --timing) want_timing=1 ;;
        --all) want_ubsan=1 want_asan=1 want_tsan=1 want_swift=1 want_bridge=1 want_plugin=1 want_timing=1 ;;
        -h|--help) sed -n '2,27p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "check.sh: unknown option '$arg' (try --help)" >&2; exit 2 ;;
    esac
done

if command -v timeout >/dev/null 2>&1; then
    TIMEOUT_CMD=timeout
elif command -v gtimeout >/dev/null 2>&1; then
    TIMEOUT_CMD=gtimeout
else
    echo "check.sh: neither timeout nor gtimeout found; install coreutils" >&2
    exit 2
fi

LOG_DIR="${TMPDIR:-/tmp}"
LOG_DIR="${LOG_DIR%/}"

SUMMARY=()     # "name|status|seconds"
FAILED=0

record() {  # name status seconds
    SUMMARY+=("$1|$2|$3")
}

# step <seconds> <command...>: one command under timeout; prints it first. Returns its status.
step() {
    local limit="$1"
    shift
    echo "+ $*"
    "$TIMEOUT_CMD" "$limit" "$@"
    local rc=$?
    if [ "$rc" -eq 124 ]; then
        echo "check.sh: timed out after ${limit}s: $*" >&2
    fi
    return "$rc"
}

# section <name> <function>: times the function, records PASS/FAIL, remembers the first failure.
section() {
    local name="$1" fn="$2"
    echo
    echo "=== $name ==="
    local start=$SECONDS
    "$fn"
    local rc=$?
    local took=$((SECONDS - start))
    if [ "$rc" -eq 0 ]; then
        record "$name" PASS "$took"
    else
        record "$name" FAIL "$took"
        FAILED=1
    fi
}

skip() {  # name reason
    echo
    echo "=== $1 === skipped: $2"
    record "$1" "SKIP ($2)" 0
}

# ---------------------------------------------------------------------------------------------------------

engine_debug() {
    # An explicit build type overrides whatever a cached configure left in CMakeCache.txt, so this section is
    # always unoptimised with asserts on, whatever was configured in engine/build before.
    step "$DEFAULT_TIMEOUT" cmake -S engine -B engine/build -DCMAKE_BUILD_TYPE=Debug || return 1
    step "$DEFAULT_TIMEOUT" cmake --build engine/build --config Debug -j8 || return 1
    (cd engine/build && step "$DEFAULT_TIMEOUT" ctest -C Debug --output-on-failure) || return 1
}

# M3 design §3.1: a 1 s window at 44.1 kHz costs the pitch detector under 10 ms. Enforced only in an optimised build
# (the test case checks NDEBUG): a Release build of the engine tests in engine/build-release, that one case run.
engine_timing() {
    step "$DEFAULT_TIMEOUT" cmake -S engine -B engine/build-release -DCMAKE_BUILD_TYPE=Release || return 1
    step "$DEFAULT_TIMEOUT" cmake --build engine/build-release --config Release -j8 --target engine_tests || return 1
    # The filter must match exactly one case: doctest exits 0 on a filter that matches nothing, which would drop the gate.
    local out
    out=$(step "$DEFAULT_TIMEOUT" engine/build-release/engine_tests -tc="pitch measure: a 1 s window*" 2>&1) || { echo "$out"; return 1; }
    echo "$out"
    grep -Eq 'test cases: +1 \| +1 passed' <<<"$out" || { echo "check.sh: the timing case did not run" >&2; return 1; }
}

engine_ubsan() {
    step "$UBSAN_TIMEOUT" cmake -S engine -B engine/build-ubsan -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=undefined -fno-sanitize-recover=all" \
        -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=undefined || return 1
    step "$UBSAN_TIMEOUT" cmake --build engine/build-ubsan --config Debug -j8 || return 1
    (cd engine/build-ubsan && step "$UBSAN_TIMEOUT" ctest -C Debug --output-on-failure) || return 1
}

# One sanitizer build: $1 = directory suffix, $2 = -fsanitize value, $3 = extra compile flags.
engine_sanitized() {
    local dir="engine/build-$1"
    step "$UBSAN_TIMEOUT" cmake -S engine -B "$dir" -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=$2 $3" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=$2" || return 1
    step "$UBSAN_TIMEOUT" cmake --build "$dir" --config Debug -j8 || return 1
    (cd "$dir" && step "$UBSAN_TIMEOUT" ctest -C Debug --output-on-failure) || return 1
}
engine_asan() { engine_sanitized asan address "-fno-omit-frame-pointer"; }
engine_tsan() { engine_sanitized tsan thread ""; }

swift_tests() {
    (cd RackBridge && step "$DEFAULT_TIMEOUT" swift test) || return 1
}

bridge_tests() {
    step "$DEFAULT_TIMEOUT" cmake -S bridge -B bridge/build -DCMAKE_BUILD_TYPE=Debug || return 1
    step "$DEFAULT_TIMEOUT" cmake --build bridge/build -j8 || return 1
    (cd bridge/build && step "$DEFAULT_TIMEOUT" ctest --output-on-failure) || return 1
}

# The bridge under ThreadSanitizer, built like engine_sanitized (own build directory, hard timeouts).
bridge_tsan() {
    local dir=bridge/build-tsan
    step "$UBSAN_TIMEOUT" cmake -S bridge -B "$dir" -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=thread" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread" || return 1
    step "$UBSAN_TIMEOUT" cmake --build "$dir" --config Debug -j8 || return 1
    (cd "$dir" && step "$UBSAN_TIMEOUT" ctest -C Debug --output-on-failure) || return 1
}

# The bridge under UndefinedBehaviorSanitizer and AddressSanitizer, built like bridge_tsan.
bridge_ubsan() {
    local dir=bridge/build-ubsan
    step "$UBSAN_TIMEOUT" cmake -S bridge -B "$dir" -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=undefined -fno-sanitize-recover=all" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=undefined" || return 1
    step "$UBSAN_TIMEOUT" cmake --build "$dir" --config Debug -j8 || return 1
    (cd "$dir" && step "$UBSAN_TIMEOUT" ctest -C Debug --output-on-failure) || return 1
}

bridge_asan() {
    local dir=bridge/build-asan
    step "$UBSAN_TIMEOUT" cmake -S bridge -B "$dir" -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address" || return 1
    step "$UBSAN_TIMEOUT" cmake --build "$dir" --config Debug -j8 || return 1
    (cd "$dir" && step "$UBSAN_TIMEOUT" ctest -C Debug --output-on-failure) || return 1
}

# One Xcode scheme, built unsigned; $2 is the project (RackBridge's when absent; M4: RackBridge Input's). Fails when "BUILD SUCCEEDED" is missing from the log, or when the log
# holds any error or warning that points into RackBridge/, engine/ or bridge/ of this repo (third-party and SDK
# noise is ignored). The Swift driver's "Could not read priors" warning names a .priors file under
# RackBridge/build-mac/; it only means the incremental-build cache was stale (first build after an Xcode update), so it is ignored too.
plugin_scheme() {
    local scheme="$1"
    local project="${2:-RackBridge/projects/RackBridge-macOS.xcodeproj}"
    local log="$LOG_DIR/$(basename "$project" -macOS.xcodeproj | tr '[:upper:]' '[:lower:]')-xcodebuild-$scheme.log"
    echo "+ xcodebuild -project $project -scheme $scheme (log: $log)"
    "$TIMEOUT_CMD" "$PLUGIN_TIMEOUT" xcodebuild -project "$project" \
        -scheme "$scheme" -configuration Debug \
        CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= \
        CODE_SIGN_ENTITLEMENTS= build >"$log" 2>&1
    local rc=$?
    if [ "$rc" -eq 124 ]; then
        echo "check.sh: xcodebuild $scheme timed out after ${PLUGIN_TIMEOUT}s (see $log)" >&2
        return 1
    fi
    if [ "$rc" -ne 0 ]; then
        echo "check.sh: xcodebuild $scheme exited with status $rc (see $log); tail:" >&2
        tail -n 25 "$log" >&2
        return 1
    fi
    if ! grep -q "BUILD SUCCEEDED" "$log"; then
        echo "check.sh: BUILD SUCCEEDED missing for scheme $scheme; tail of $log:" >&2
        tail -n 25 "$log" >&2
        return 1
    fi
    local noise
    noise="$(grep -E "error:|warning:" "$log" \
        | grep -F -e "$ROOT/RackBridge/" -e "$ROOT/RackBridgeInput/" -e "$ROOT/engine/" -e "$ROOT/bridge/" \
        | grep -v "Could not read priors")"
    if [ -n "$noise" ]; then
        echo "check.sh: diagnostics in project sources for scheme $scheme (see $log):" >&2
        echo "$noise" >&2
        return 1
    fi
    echo "scheme $scheme: BUILD SUCCEEDED, no diagnostics in RackBridge/, engine/ or bridge/"
}

plugin_builds() {
    if [ ! -d RackBridge/projects/RackBridge-macOS.xcodeproj ]; then
        echo "check.sh: RackBridge/projects/RackBridge-macOS.xcodeproj not found" >&2
        return 1
    fi
    snapshot_golden || return 1
    lease_book || return 1
    calibration_commands || return 1
    route_commands || return 1
    plugin_scheme macOS-VST3 || return 1
    plugin_scheme macOS-APP || return 1
    plugin_scheme macOS-AUv2 || return 1
    vst3_smoke || return 1
    rb_hil_selftest || return 1
    input_effect_builds || return 1
}

# M4: RackBridge Input, the second plug-in entry (its own iPlug2 project, RackBridgeInput/): its pure parts' doctest, the
# VST3 and AUv2 schemes (installed next to RackBridge's bundles), and its VST3 smoke test (untrimmed and trimmed).
INPUT_PROJECT=RackBridgeInput/projects/RackBridgeInput-macOS.xcodeproj
INPUT_VST3_BUNDLE="$HOME/Library/Audio/Plug-Ins/VST3/RackBridgeInput.vst3"
input_effect_builds() {
    step "$DEFAULT_TIMEOUT" RackBridgeInput/tests/run_input_effect.sh || return 1
    plugin_scheme macOS-VST3 "$INPUT_PROJECT" || return 1
    plugin_scheme macOS-AUv2 "$INPUT_PROJECT" || return 1
    if [ ! -d ../iPlug2/Dependencies/IPlug/VST3_SDK/pluginterfaces ]; then
        echo "check.sh: RackBridge Input VST3 smoke skipped: no VST3 SDK at ../iPlug2/Dependencies/IPlug/VST3_SDK"
        return 0
    fi
    step "$DEFAULT_TIMEOUT" RackBridgeInput/tests/run_vst3_smoke.sh "$INPUT_VST3_BUNDLE" || return 1
}

# The editor snapshot's golden test (RackBridge/tests/run_snapshot_golden.sh): the plug-in's snapshotJson() must
# write exactly the fixture bytes the Swift decoder's tests read. Plain clang++, no Xcode or bridge needed.
snapshot_golden() {
    step "$DEFAULT_TIMEOUT" RackBridge/tests/run_snapshot_golden.sh || return 1
}

# The plug-in's lease bookkeeping and wants (RackBridge/tests/run_lease_book.sh): lease_book.h and wants.h are pure,
# so their doctest compiles with plain clang++, no Xcode or bridge needed.
lease_book() {
    step "$DEFAULT_TIMEOUT" RackBridge/tests/run_lease_book.sh || return 1
}

# The calibration commands' pure parts (RackBridge/tests/run_calibration_commands.sh): calibration_commands.h is
# header-only, so its doctest compiles with plain clang++, no Xcode, bridge or device.
calibration_commands() {
    step "$DEFAULT_TIMEOUT" RackBridge/tests/run_calibration_commands.sh || return 1
}

# The route commands' pure parts (RackBridge/tests/run_route_commands.sh, M4): route_commands.h with the engine sources
# it calls, a doctest under ASan and UBSan; no Xcode, bridge, device or microphone.
route_commands() {
    step "$DEFAULT_TIMEOUT" RackBridge/tests/run_route_commands.sh || return 1
}

# The VST3 smoke test (RackBridge/tests/run_vst3_smoke.sh) against the bundle the macOS-VST3 scheme just installed
# (VST3_PATH in iPlug2's common-mac.xcconfig). The script runs it with RACKBRIDGE_NO_DEVICE=1 and a temporary
# RACKBRIDGE_CONFIG_DIR / RACKBRIDGE_LOCK_DIR. Skipped (not failed) when iPlug2's VST3 SDK is missing.
VST3_BUNDLE="$HOME/Library/Audio/Plug-Ins/VST3/RackBridge.vst3"
vst3_smoke() {
    if [ ! -d ../iPlug2/Dependencies/IPlug/VST3_SDK/pluginterfaces ]; then
        echo "check.sh: VST3 smoke skipped: no VST3 SDK at ../iPlug2/Dependencies/IPlug/VST3_SDK"
        return 0
    fi
    step "$DEFAULT_TIMEOUT" RackBridge/tests/run_vst3_smoke.sh "$VST3_BUNDLE" || return 1
}

# The hardware test host's self-test (RackBridge/tests/hil/run_rb_hil.sh selftest): builds rb_hil, then loads the same
# bundle with RACKBRIDGE_NO_DEVICE=1 and a scratch config, lock and TMPDIR. Skipped (not failed) without the VST3 SDK.
rb_hil_selftest() {
    if [ ! -d ../iPlug2/Dependencies/IPlug/VST3_SDK/pluginterfaces ]; then
        echo "check.sh: rb_hil self-test skipped: no VST3 SDK at ../iPlug2/Dependencies/IPlug/VST3_SDK"
        return 0
    fi
    step "$DEFAULT_TIMEOUT" RackBridge/tests/hil/run_rb_hil.sh selftest "$VST3_BUNDLE" || return 1
}

# The HIL rig without hardware (section 6, --hil only): build rb_hil and its unit tests, the orchestrator's unit
# tests, and run.py --dry-run (every case file through rb_hil --check-case). No device, no scope, nothing installed.
hil_dry_run() {
    if [ -d ../iPlug2/Dependencies/IPlug/VST3_SDK/pluginterfaces ]; then
        step "$DEFAULT_TIMEOUT" RackBridge/tests/hil/run_rb_hil.sh build || return 1
    else
        echo "check.sh: rb_hil build skipped: no VST3 SDK at ../iPlug2/Dependencies/IPlug/VST3_SDK"
    fi
    local py="${RIGOL_MCP_DIR:-$HOME/Development/tools/rigol-mcp}/.venv/bin/python"
    [ -x "$py" ] || py=python3
    step "$DEFAULT_TIMEOUT" "$py" -m unittest discover -s scripts/hil -p 'test_*.py' || return 1
    step "$DEFAULT_TIMEOUT" "$py" scripts/hil/run.py --dry-run --out "$LOG_DIR/rackbridge-hil-dry" || return 1
}

# auval on the AU the macOS-AUv2 scheme just installed (~/Library/Audio/Plug-Ins/Components/RackBridge.component;
# 'aumu' = PLUG_TYPE 1, 'ERJC' = PLUG_UNIQUE_ID, 'Ster' = PLUG_MFR_ID in RackBridge/config.h). auval loads the AU
# into its own process (the environment carries over), so the bridge runs with RACKBRIDGE_NO_DEVICE=1 and a temporary RACKBRIDGE_CONFIG_DIR,
# RACKBRIDGE_LOCK_DIR and TMPDIR: it never opens hardware (it would only do so from OnIdle after a real-time block,
# and auval pumps no idle timer) and writes nothing to the user's Application Support folder. Fails on anything but
# "AU VALIDATION SUCCEEDED", and when the bridge took the lock or wrote no config.json to the temporary directory.
AU_TYPE=aumu AU_SUBTYPE=ERJC AU_MFR=Ster
au_validation() {
    local scratch log
    scratch="$(mktemp -d "$LOG_DIR/rackbridge-auval.XXXXXX")" || return 1
    mkdir -p "$scratch/config" "$scratch/lock" "$scratch/tmp" || return 1
    log="$LOG_DIR/rackbridge-auval.log"
    echo "+ auval -v $AU_TYPE $AU_SUBTYPE $AU_MFR (RACKBRIDGE_NO_DEVICE=1, scratch $scratch, log: $log)"
    RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$scratch/config" RACKBRIDGE_LOCK_DIR="$scratch/lock" \
        TMPDIR="$scratch/tmp" "$TIMEOUT_CMD" "$DEFAULT_TIMEOUT" auval -v "$AU_TYPE" "$AU_SUBTYPE" "$AU_MFR" >"$log" 2>&1
    local rc=$?
    local ok=1
    if [ "$rc" -ne 0 ] || ! grep -q "AU VALIDATION SUCCEEDED" "$log"; then
        echo "check.sh: auval failed (status $rc, see $log); tail:" >&2
        tail -n 25 "$log" >&2
        echo "check.sh: if auval cannot find the component, 'killall -9 AudioComponentRegistrar' and retry" >&2
        ok=0
    fi
    if [ -e "$scratch/lock/bridge.lock" ]; then
        echo "check.sh: the bridge took the hardware lock under auval" >&2
        ok=0
    fi
    if [ "$ok" -eq 1 ] && [ ! -f "$scratch/config/config.json" ]; then
        echo "check.sh: the bridge wrote no config.json to RACKBRIDGE_CONFIG_DIR under auval" >&2
        ok=0
    fi
    rm -rf "$scratch"
    [ "$ok" -eq 1 ] || return 1
    grep -E "^WARNING" "$log" | sed 's/^/auval: /'
    echo "auval: AU VALIDATION SUCCEEDED"
}

# M4: auval on RackBridge Input's AU ('aufx' = PLUG_TYPE 0, 'RBIn' = PLUG_UNIQUE_ID, 'Ster' = PLUG_MFR_ID in
# RackBridgeInput/config.h), with the same scratch environment as RackBridge's: the effect reads config.json and opens no
# device; it must write nothing and take no lock. M7: then its AU state recall host (run_au_recall.sh).
input_au_validation() {
    local scratch log
    scratch="$(mktemp -d "$LOG_DIR/rackbridge-input-auval.XXXXXX")" || return 1
    mkdir -p "$scratch/config" "$scratch/lock" "$scratch/tmp" || return 1
    log="$LOG_DIR/rackbridge-input-auval.log"
    echo "+ auval -v aufx RBIn Ster (RACKBRIDGE_NO_DEVICE=1, scratch $scratch, log: $log)"
    RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$scratch/config" RACKBRIDGE_LOCK_DIR="$scratch/lock" \
        TMPDIR="$scratch/tmp" "$TIMEOUT_CMD" "$DEFAULT_TIMEOUT" auval -v aufx RBIn Ster >"$log" 2>&1
    local rc=$?
    local ok=1
    if [ "$rc" -ne 0 ] || ! grep -q "AU VALIDATION SUCCEEDED" "$log"; then
        echo "check.sh: auval of RackBridge Input failed (status $rc, see $log); tail:" >&2
        tail -n 25 "$log" >&2
        echo "check.sh: if auval cannot find the component, 'killall -9 AudioComponentRegistrar' and retry" >&2
        ok=0
    fi
    if [ -n "$(ls -A "$scratch/config")" ] || [ -n "$(ls -A "$scratch/lock")" ]; then   # one directory per ls: no headings
        echo "check.sh: RackBridge Input wrote into its scratch config or lock directory under auval" >&2
        ok=0
    fi
    rm -rf "$scratch"
    [ "$ok" -eq 1 ] || return 1
    grep -E "^WARNING" "$log" | sed 's/^/auval: RackBridge Input: /'
    echo "auval: RackBridge Input: AU VALIDATION SUCCEEDED"
    # M7 Task 19: the state chunk recalled through the installed AU (legacy, framed, malformed, automation, a recall from
    # a background thread while main idles and a third thread renders).
    step "$DEFAULT_TIMEOUT" RackBridgeInput/tests/run_au_recall.sh || return 1
}

# ---------------------------------------------------------------------------------------------------------

print_summary() {
    echo
    echo "================ check.sh summary ================"
    printf '%-28s %-40s %s\n' "section" "result" "seconds"
    printf '%-28s %-40s %s\n' "----------------------------" "----------------------------------------" "-------"
    local row
    for row in "${SUMMARY[@]}"; do
        IFS='|' read -r name status secs <<EOF2
$row
EOF2
        printf '%-28s %-40s %s\n' "$name" "$status" "$secs"
    done
    echo "=================================================="
    if [ "$FAILED" -eq 0 ]; then
        echo "ALL PASS"
    else
        echo "FAILED (stopped at the first failing section)"
    fi
}

if [ -f engine/CMakeLists.txt ]; then
    section "1 engine Debug" engine_debug
    if [ "$FAILED" -eq 0 ] && [ "$want_timing" -eq 1 ]; then
        section "1b engine Release timing" engine_timing
    fi
    if [ "$FAILED" -eq 0 ] && [ "$want_ubsan" -eq 1 ]; then
        section "2 engine UBSan" engine_ubsan
    fi
    if [ "$FAILED" -eq 0 ] && [ "$want_asan" -eq 1 ]; then
        section "2a engine ASan" engine_asan
    fi
    if [ "$FAILED" -eq 0 ] && [ "$want_tsan" -eq 1 ]; then
        section "2b engine TSan" engine_tsan
    fi
else
    skip "1 engine Debug" "no engine/CMakeLists.txt"
    [ "$want_timing" -eq 1 ] && skip "1b engine Release timing" "no engine/CMakeLists.txt"
    [ "$want_ubsan" -eq 1 ] && skip "2 engine UBSan" "no engine/CMakeLists.txt"
    [ "$want_asan" -eq 1 ] && skip "2a engine ASan" "no engine/CMakeLists.txt"
    [ "$want_tsan" -eq 1 ] && skip "2b engine TSan" "no engine/CMakeLists.txt"
fi

if [ "$FAILED" -eq 0 ] && [ "$want_swift" -eq 1 ]; then
    if [ -f RackBridge/Package.swift ]; then
        section "3 swift test" swift_tests
    else
        skip "3 swift test" "no RackBridge/Package.swift"
    fi
fi

if [ "$FAILED" -eq 0 ] && [ "$want_bridge" -eq 1 ]; then
    if [ -f bridge/CMakeLists.txt ]; then
        section "4 bridge tests" bridge_tests
    else
        skip "4 bridge tests" "no bridge/CMakeLists.txt"
    fi
fi

if [ "$FAILED" -eq 0 ] && [ "$want_tsan" -eq 1 ]; then
    if [ -f bridge/CMakeLists.txt ]; then
        section "4a bridge TSan" bridge_tsan
    else
        skip "4a bridge TSan" "no bridge/CMakeLists.txt"
    fi
fi

if [ "$FAILED" -eq 0 ] && [ "$want_ubsan" -eq 1 ]; then
    if [ -f bridge/CMakeLists.txt ]; then
        section "4b bridge UBSan" bridge_ubsan
    else
        skip "4b bridge UBSan" "no bridge/CMakeLists.txt"
    fi
fi

if [ "$FAILED" -eq 0 ] && [ "$want_asan" -eq 1 ]; then
    if [ -f bridge/CMakeLists.txt ]; then
        section "4c bridge ASan" bridge_asan
    else
        skip "4c bridge ASan" "no bridge/CMakeLists.txt"
    fi
fi

if [ "$FAILED" -eq 0 ] && [ "$want_plugin" -eq 1 ]; then
    section "5 plugin (xcodebuild)" plugin_builds
fi

if [ "$FAILED" -eq 0 ] && [ "$want_plugin" -eq 1 ]; then
    if command -v auval >/dev/null 2>&1; then
        section "5a AU validation (auval)" au_validation
        section "5b AU validation, RackBridge Input (auval)" input_au_validation
    else
        skip "5a AU validation (auval)" "auval not found"
        skip "5b AU validation, RackBridge Input (auval)" "auval not found"
    fi
fi

if [ "$FAILED" -eq 0 ] && [ "$want_hil" -eq 1 ]; then
    section "6 HIL dry run" hil_dry_run
fi

print_summary
exit "$FAILED"
