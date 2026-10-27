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

runs the engine tests (plain and under UBSan, ASan, TSan), the Swift tests, the bridge tests (plain and under TSan), the plug-in builds and the VST3 smoke test; `scripts/check.sh --help` lists the single sections. Sections whose sources do not exist yet are reported as skipped.

The VST3 smoke test loads the built bundle without a host or UI, checks the parameters, renders 200 blocks with a playing transport, switches to an offline render and back the way a host does (deactivate, `setupProcessing`, activate), expects silence throughout, round-trips the state and loads malformed, legacy and foreign states:

```bash
RackBridge/tests/run_vst3_smoke.sh ~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3
```

### Environment variables

The bridge reads the first three once, when the first instance in a process starts (the first `Bridge::shared()`):

- `RACKBRIDGE_NO_DEVICE=1`: open and enumerate no audio hardware; once an instance asks for the hardware (after its first real-time block) the bridge reports the error "device disabled by RACKBRIDGE_NO_DEVICE" (before that it reads "stopped"), and the editor's device list is empty. The smoke test always sets it.
- `RACKBRIDGE_CONFIG_DIR=<dir>`: where `config.json` lives instead of `~/Library/Application Support/RackBridge` (a default file is written there at startup). Tests point it at a temporary directory.
- `RACKBRIDGE_LOCK_DIR=<dir>`: **test only.** Where the process-wide hardware lock (`bridge.lock`) lives instead of `~/Library/Application Support/RackBridge`. Never set it outside tests: two bridges could then drive one device. The smoke test points it at a temporary directory so it never collides with a running Live.
- `RACKBRIDGE_LOG=1`: read by every plug-in instance in its constructor (so it applies to instances created after it is set, not to ones already loaded); such an instance logs its status snapshot (JSON) once a second with `NSLog`; read it in Console.app (filter "RackBridge snapshot"). For Live, run `launchctl setenv RACKBRIDGE_LOG 1` before launching it, and `launchctl unsetenv RACKBRIDGE_LOG` afterwards.

## Editor

The SwiftUI editor (`RackBridge/UI/`) shows what the plug-in pushes as a JSON snapshot (`kMsgTagSnapshot`, every 250 ms while the editor is open and after every command) and sends JSON commands back (`kMsgTagCommand`); the rate and pulse width are ordinary host parameters. The header holds the instance label (it follows the track name until one is typed; "Follow track" hands it back), the role, the bridge's status and any notices (no instance slot, a refused command, a lost device, RackBridge rendering before Live, Live on another device or with another block size than the device buffer, another instance owning the clock). The **Clock** page picks the clock, run and reset ports (ports held by another instance or reserved are listed but disabled, ES-5 gates are hidden while the ES-5 is off; a port that could not be claimed shows why under its picker) and sets the rate and pulse width. The **Device** page sets the audio device, the ES-5, the trim (applied with "Apply") and has "Restart audio" and the bridge's counters; each of these restarts the audio device (about half a second, shown as busy).

Its pure logic (snapshot decoding, the port table, status text, commands) lives in `RackBridge/UI/Core` and is unit-tested with `swift test` in `RackBridge/` (section 3 of `scripts/check.sh`); the views are built by the Xcode project only.

## Design

See [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md); the M1 implementation plan is [docs/plans/2026-10-26-m1-walking-skeleton.md](docs/plans/2026-10-26-m1-walking-skeleton.md). Manual checks in Live are in [docs/testing/m1-live-checklist.md](docs/testing/m1-live-checklist.md).
