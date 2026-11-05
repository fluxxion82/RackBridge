# RackBridge

RackBridge is a VST3/AU instrument for Ableton Live that drives a Eurorack system through an Expert Sleepers ES-8 (and an ES-5 on ES-8 out 7) on a Focusrite Clarett 8Pre. It opens the audio interface through CoreAudio from inside Live's process and works in one of three roles chosen in its own UI (Clock, Voice and CV): Clock sends Live's clock, run and reset, Voice turns MIDI notes into pitch, gate, velocity and mod, and CV gives eight automatable control voltages, all to the ES-5 gates or ES-8 outputs chosen there, without any Live audio routing. The plug-in is built with [iPlug2](https://github.com/iPlug2/iPlug2) (a sibling checkout at `../iPlug2`) and a SwiftUI editor; host-independent logic lives in `engine/`, CoreAudio code in `bridge/`, the plug-in shell in `RackBridge/`.

## Build

Build and install the VST3 (to `~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3`), ad-hoc signed:

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

The AU (Audio Unit v2, an instrument: type `aumu`, subtype `ERJC`, manufacturer `Ster`) builds the same way with `-scheme macOS-AUv2` and installs to `~/Library/Audio/Plug-Ins/Components/RackBridge.component`. Both formats accept MIDI (Live needs an event input bus on an instrument VST3, and an AU music device must) and ignore it; the VST3 wrapper therefore lists 130 MIDI CC parameters besides the plug-in's 13 own parameters. Validate it with `auval`, always with the bridge kept off the hardware and out of the user's config folder (auval loads the AU into its own process, so the variables reach the bridge):

```bash
S="$(mktemp -d)"; mkdir -p "$S/config" "$S/lock" "$S/tmp"
RACKBRIDGE_NO_DEVICE=1 RACKBRIDGE_CONFIG_DIR="$S/config" RACKBRIDGE_LOCK_DIR="$S/lock" TMPDIR="$S/tmp" \
  auval -v aumu ERJC Ster
```

Expect `AU VALIDATION SUCCEEDED` (the one warning, "Preset name is not retained in retrieved class data", comes from iPlug2's preset handling). If auval does not find a freshly built component, `killall -9 AudioComponentRegistrar` and retry.

## Check

```bash
scripts/check.sh --all
```

runs the engine tests (plain and under UBSan, ASan, TSan), the Swift tests, the bridge tests (plain and under UBSan, ASan, TSan), the snapshot golden test, the plug-in builds and the VST3 smoke test; `scripts/check.sh --help` lists the single sections. Sections whose sources do not exist yet are reported as skipped. `--plugin` (part of `--all`) builds the schemes macOS-VST3, macOS-APP and macOS-AUv2, runs the VST3 smoke test and the `rb_hil` self-test (the hardware test host of [docs/testing/hil-rig.md](docs/testing/hil-rig.md), no device), then `auval` on the installed AU with the environment above (section 5a: it fails on anything but `AU VALIDATION SUCCEEDED`, or when the bridge took the hardware lock, and is skipped only when `auval` is missing).

The VST3 smoke test loads the built bundle without a host or UI, checks the parameters (13 own parameters plus the wrapper's 130 MIDI CC parameters, 143 in all), renders 200 blocks with a playing transport, switches to an offline render and back twice the way a host does (deactivate, `setupProcessing`, activate), expects silence throughout, round-trips the state and loads malformed, legacy and foreign states:

```bash
RackBridge/tests/run_vst3_smoke.sh ~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3
```

### Environment variables

The bridge reads the first three once, when the first instance in a process starts (the first `Bridge::shared()`):

- `RACKBRIDGE_NO_DEVICE=1`: open and enumerate no audio hardware; once an instance asks for the hardware (after its first real-time block) the bridge reports the error "device disabled by RACKBRIDGE_NO_DEVICE" (before that it reads "stopped"), and the editor's device list is empty. The smoke test and `check.sh`'s auval step always set it (with `RACKBRIDGE_CONFIG_DIR`, `RACKBRIDGE_LOCK_DIR` and `TMPDIR` in a temporary directory).
- `RACKBRIDGE_CONFIG_DIR=<dir>`: where `config.json` lives instead of `~/Library/Application Support/RackBridge` (a default file is written there at startup). Tests point it at a temporary directory.
- `RACKBRIDGE_LOCK_DIR=<dir>`: **test only.** Where the process-wide hardware lock (`bridge.lock`) lives instead of `~/Library/Application Support/RackBridge`. Never set it outside tests: two bridges could then drive one device. The smoke test points it at a temporary directory so it never collides with a running Live.
- Snapshot log: with `RACKBRIDGE_LOG=1` in the environment, or with a file `log-snapshots` in the config directory (`touch ~/Library/Application\ Support/RackBridge/log-snapshots`), every plug-in instance created afterwards (the switch is read in the constructor, not by instances already loaded) logs its status snapshot (JSON) once a second: with `NSLog`, and appended as `<time> <json>` to `~/Library/Logs/RackBridge/snapshots.log` (`tail -f` it; no rotation, about one line a second per instance, so delete the flag file when done). The flag file is the way for Live: `launchctl setenv RACKBRIDGE_LOG 1` never reached its plug-ins in Live 12.4.7.

## Editor

The SwiftUI editor (`RackBridge/UI/`) shows what the plug-in pushes as a JSON snapshot (`kMsgTagSnapshot`, every 250 ms while the editor is open and after every command) and sends JSON commands back (`kMsgTagCommand`); the rate, pulse width, octave, fine tune, bend range and the eight CV values are ordinary host parameters. The header holds the instance label (an empty field whose placeholder is the track name: the label follows the track until one is typed; clearing the field hands it back), the role, the bridge's status and any notices (no instance slot, a refused command, a lost device, RackBridge rendering before Live, Live probably on another device because its sample rate differs, a clock that is not running yet; more than a few scroll). A snapshot the editor cannot read shows the error in the status pill and disables the editor until a readable one arrives. Below the header a segmented control picks one of four pages: the active role's page, **Ports**, **Device** and **Calibrate**. The role page is the **Clock** page (the clock, run and reset ports, rate and pulse width), the **Voice** page (mode, voices and legato, per voice the pitch and gate ports and a calibration table, the velocity and mod outputs, octave, fine tune and bend range, and the count of active voices and dropped events); each voice row has **Calibrate…**, which opens the calibration panel for that voice on the Calibrate page or the **CV** page (eight slots, each a port, a range, a slew and the value slider with its volts), or the **Mixer** page (M4: ES-8 outputs claimed by the Mixer, each the sum of up to four routes); the Voice and CV pages end with a **Mod** section (M4: routes from the ES-8 inputs onto a voice's pitch, Calibrated or Raw, with Quantize, or its fine tune, or a CV slot's level: source, destination, amount, offset, slew, on, a clip light; M5: also from the instance's LFOs and envelopes, and onto a voice's **Aux** output, an optional ES-8 output per voice picked on the Voice page); the Voice, CV and Mixer pages have a **Modulators** section above it (the Mixer's above its **Outputs**; M5: LFO 1 and 2, free in Hz or synced to Live's song position with bars of four beats, seven shapes; Env 1 and 2, ADSR with one curve, triggered by a loop, the voices' gates, an ES-8 input's threshold or Live's tempo grid; each with a live value bar); ports held by another instance or reserved are listed but disabled, ES-5 gates are hidden while the ES-5 is off and for signals that carry a level, and a port that could not be claimed shows why under its picker. **Ports** lists the sixteen ports and who holds them across every instance. **Device** has the **Inputs** section (M4: the "ES-8 inputs" switch, a meter, volts, clip light, trim and readers per input, the microphone notice with Retry, and how to hear an input in Live), and sets the audio device (an exact device name wins over a longer one that contains it), the ES-5, the trim (applied with "Apply") and has "Restart audio", the bridge's counters and an information line with Live's block size, the device buffer, the last block's size and its offset in the IO cycle; each setting restarts the audio device (about half a second, shown as busy). **Calibrate** has the calibration panel while one is open (listen on any CoreAudio input channel, ES-8 in 1 over ADAT recommended; the microphone permission is asked at the first Start listening, never at load; then a sweep of the voice's pitch output, its curve of cents against Linear, and Save and use / Save only / Discard; leaving the page or closing the editor cancels), imports, deletes and rescans the Silent Way calibration tables (selecting one draws its curve, or says "imported"), and trims each ES-8 output with a test level, two readings, Fit and Apply (procedure in [docs/testing/m2-output-trim.md](docs/testing/m2-output-trim.md)), and **Trim inputs** (M4: a DMM-trimmed ES-8 output patched into an ES-8 input; five levels, a fit and two checks, saved to `config.json`). A second plug-in, **RackBridge Input** (`RackBridgeInput/`, an audio effect), applies an input's stored trim to the audio Live gives it and outputs volts / 10, with a meter and its volts in its own editor.

Its pure logic (snapshot decoding, the port table, status text, commands, and `EditorCore`: the busy state, label commits and no-op commands) lives in `RackBridge/UI/Core` and is unit-tested with `swift test` in `RackBridge/` (section 3 of `scripts/check.sh`); the views are built by the Xcode project only. The snapshot JSON comes from a pure function, `rackbridge::plugin::snapshotJson()` (`RackBridge/snapshot_json.h`), that `RackBridge::BuildSnapshot()` feeds. Its output for a running and a no-device instance is committed as fixtures in `RackBridge/tests/RackBridgeUICoreTests/Fixtures/`: the golden test (`RackBridge/tests/run_snapshot_golden.sh`, part of `check.sh --plugin`) fails when the function's output differs from them by a byte, and the Swift tests decode them and fail when the decoder reads a key the plug-in does not write, or the plug-in writes one the decoder does not read. After a deliberate schema change, rewrite them with `RACKBRIDGE_WRITE_FIXTURES=1 RackBridge/tests/run_snapshot_golden.sh` and update the Swift tests.

## Testing

`scripts/check.sh --all` is the automated part (see Check above): unit and sanitizer tests, the Swift tests, the snapshot golden test, the plug-in builds (VST3, APP, AU), the VST3 smoke test and `auval`, none of which touch audio hardware or run inside Live. What needs the rack, Live or the oscilloscope is verified by hand and recorded in:

- [docs/testing/m1-hardware-checklist.md](docs/testing/m1-hardware-checklist.md): `bridge_cli --clock` against the Clarett, ES-8 and ES-5 (counters, the hardware lock, the LEDs).
- [docs/testing/m1-live-checklist.md](docs/testing/m1-live-checklist.md): the plug-in inside Live 12 (loading, the editor, transport and clock on the LEDs, ownership, device loss, export, the AU and both formats in one set, set reload, the microphone-permission prompt).
- [docs/testing/m1-trim-measurement.md](docs/testing/m1-trim-measurement.md): the scope procedure and record table for the timing trim and the jitter.
- [docs/testing/m2-live-checklist.md](docs/testing/m2-live-checklist.md): the M2 plug-in inside Live 12 (the Voice and CV roles, several clocks, the Calibrate page and the output trim, gate timing, the AU).
- [docs/testing/m2-output-trim.md](docs/testing/m2-output-trim.md): the DMM procedure and record table for the per-output trim of the ES-8's eight outputs.
- [docs/testing/m3-calibration-checklist.md](docs/testing/m3-calibration-checklist.md): the M3 pitch calibrator inside Live 12 (the microphone prompt, Calibrate… and the panel, a run through ES-8 in 1 over ADAT and a Clarett line input, repeatability, a tuner and the scope's frequency counter over four octaves, the aborts, the Silent Way table retired).
- [docs/testing/m3-rig-proposal.md](docs/testing/m3-rig-proposal.md): a frequency-counter tuning case proposed for the rig (not implemented).
- [docs/testing/m5-live-checklist.md](docs/testing/m5-live-checklist.md): M5 inside Live 12 (the Modulators section, free and synced LFOs against Live's metronome, locate and loop jumps, resets, each envelope trigger, the Aux port's claims, set reload, bypass, export and freeze, the AU, the editor sizes); the rig's modulator cases run with `scripts/hil/run.py --case mod`.
- [docs/testing/m4-live-checklist.md](docs/testing/m4-live-checklist.md): M4 inside Live 12 (the inputs and the microphone prompt, the loopback input trim, RackBridge Input against the DMM, the three recipes, routes and their fades, the Mixer, set reload, bypass and export, the AU, the editor sizes); the rig's loopback cases run with `scripts/hil/run.py --case loopback --loopback [--ch2]`.
- [docs/testing/hil-rig.md](docs/testing/hil-rig.md): the hardware test rig: `rb_hil` and `scripts/hil/run.py` drive the installed VST3 without Live and read the ES-8 outputs on the scope, with one command and one report (`scripts/check.sh --hil` is its dry run).

## Design

See [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md); the M1 implementation plan is [docs/plans/2026-10-26-m1-walking-skeleton.md](docs/plans/2026-10-26-m1-walking-skeleton.md).
