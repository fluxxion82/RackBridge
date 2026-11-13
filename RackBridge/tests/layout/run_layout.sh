#!/bin/bash
# The editor's offscreen layout harness (tests/layout/main.swift): builds it with the editor's Swift sources (every
# UI/*.swift and UI/Core/*.swift except the view controller, which needs the plug-in) and renders every page to PNGs
# in tests/build/layout/png. Needs AppKit and a window server, so it is not part of check.sh; no plug-in build, bridge
# or device. Usage: RackBridge/tests/layout/run_layout.sh [--render-only]   (then look at the PNGs)
# --render-only: the renders and the render-only checks only (no panel ordered in, no events sent), for a run while
# Ableton Live is open and in use.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=tests/build/layout
mkdir -p "$OUT/png"
printf '#import <Foundation/Foundation.h>\n#import "%s/RackBridge-Shared.h"\n' "$PWD" > "$OUT/rb-ui-bridge.h"
xcrun swiftc -O -target arm64-apple-macos15.0 -import-objc-header "$OUT/rb-ui-bridge.h" \
  $(ls UI/*.swift UI/Core/*.swift | grep -v RackBridgeViewController.swift) tests/layout/main.swift -o "$OUT/layout"
"$OUT/layout" "$OUT/png" tests/RackBridgeUICoreTests/Fixtures "$@"
ls "$OUT/png" | wc -l | xargs echo "pages rendered:"
