# RackBridge

RackBridge is a VST3/AU instrument for Ableton Live that drives a Eurorack system through an Expert Sleepers ES-8 (and an ES-5 on ES-8 out 7) on a Focusrite Clarett 8Pre. It opens the audio interface through CoreAudio from inside Live's process and sends Live's clock, run and reset to the ES-5 gates or ES-8 outputs chosen in its own UI, without any Live audio routing. The plug-in is built with [iPlug2](https://github.com/iPlug2/iPlug2) (a sibling checkout at `../iPlug2`) and a SwiftUI editor; host-independent logic lives in `engine/`, CoreAudio code in `bridge/`, the plug-in shell in `RackBridge/`.

## Build

Build and install the VST3 (to `~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3`), ad-hoc signed:

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

## Check

```bash
scripts/check.sh --all
```

runs the engine tests (plain and under UBSan, ASan, TSan), the Swift tests, the bridge tests and the plug-in builds; `scripts/check.sh --help` lists the single sections. Sections whose sources do not exist yet are reported as skipped.

## Design

See [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md); the M1 implementation plan is [docs/plans/2026-10-26-m1-walking-skeleton.md](docs/plans/2026-10-26-m1-walking-skeleton.md). Manual checks in Live are in [docs/testing/m1-live-checklist.md](docs/testing/m1-live-checklist.md).
