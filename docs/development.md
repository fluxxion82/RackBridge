# Development

Building, checking and testing RackBridge. For what the plug-in does, see the [README](../README.md); for the editor, see [editor.md](editor.md).

## Build

Build and install the VST3 (to `~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3`), ad-hoc signed:

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

The AU (Audio Unit v2, an instrument: type `aumu`, subtype `ERJC`, manufacturer `Ster`) builds the same way with `-scheme macOS-AUv2` and installs to `~/Library/Audio/Plug-Ins/Components/RackBridge.component`. Both formats accept MIDI (Live needs an event input bus on an instrument VST3, and an AU music device must): it drives the Voice role and the envelopes that follow its gates, while the instrument's own audio output stays silent; the VST3 wrapper therefore lists 130 MIDI CC parameters besides the plug-in's 13 own parameters. Validate it with `auval`, always with the bridge kept off the hardware and out of the user's config folder (auval loads the AU into its own process, so the variables reach the bridge):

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

runs the engine tests (plain and under UBSan, ASan, TSan), the Swift tests, the bridge tests (plain and under UBSan, ASan, TSan), the snapshot golden test, the plug-in builds and the VST3 smoke test; `scripts/check.sh --help` lists the single sections. Sections whose sources do not exist yet are reported as skipped. `--plugin` (part of `--all`) builds the schemes macOS-VST3, macOS-APP and macOS-AUv2, runs the VST3 smoke test and the `rb_hil` self-test (the hardware test host of [docs/testing/hil-rig.md](testing/hil-rig.md), no device), then `auval` on the installed AU with the environment above (section 5a: it fails on anything but `AU VALIDATION SUCCEEDED`, or when the bridge took the hardware lock, and is skipped only when `auval` is missing).

The VST3 smoke test loads the built bundle without a host or UI, checks the parameters (13 own parameters plus the wrapper's 130 MIDI CC parameters, 143 in all), renders 200 blocks with a playing transport, switches to an offline render and back twice the way a host does (deactivate, `setupProcessing`, activate), expects silence throughout, round-trips the state and loads malformed, legacy and foreign states:

```bash
RackBridge/tests/run_vst3_smoke.sh ~/Library/Audio/Plug-Ins/VST3/RackBridge.vst3
```

### CI

`.github/workflows/tests.yml` runs on GitHub's `xcode-27` runner (Xcode 27.1): on every push and pull request to `main`, `scripts/check.sh --swift --bridge` (engine, Swift and bridge tests) and the plug-in's plain-clang++ doctests (snapshot golden, lease book, calibration and route commands, RackBridge Input's effect core); the sanitizer sections weekly and on manual dispatch; `check.sh --plugin`, with iPlug2 cloned next to the checkout at the commit the project is built against and the VST3 SDK downloaded, only on manual dispatch. Nothing in CI needs audio hardware, signs anything or uses secrets.

### Environment variables

The bridge reads the first three once, when the first instance in a process starts (the first `Bridge::shared()`):

- `RACKBRIDGE_NO_DEVICE=1`: open and enumerate no audio hardware; once an instance asks for the hardware (after its first real-time block) the bridge reports the error "device disabled by RACKBRIDGE_NO_DEVICE" (before that it reads "stopped"), and Edit setup lists no audio device. The smoke test and `check.sh`'s auval step always set it (with `RACKBRIDGE_CONFIG_DIR`, `RACKBRIDGE_LOCK_DIR` and `TMPDIR` in a temporary directory).
- `RACKBRIDGE_CONFIG_DIR=<dir>`: where `config.json` lives instead of `~/Library/Application Support/RackBridge` (a file with an empty setup is written there at startup when there is none). Tests point it at a temporary directory.
- `RACKBRIDGE_LOCK_DIR=<dir>`: **test only.** Where the process-wide hardware lock (`bridge.lock`) lives instead of `~/Library/Application Support/RackBridge`. Never set it outside tests: two bridges could then drive one device. The smoke test points it at a temporary directory so it never collides with a running Live.
- Snapshot log: with `RACKBRIDGE_LOG=1` in the environment, or with a file `log-snapshots` in the config directory (`touch ~/Library/Application\ Support/RackBridge/log-snapshots`), every plug-in instance created afterwards (the switch is read in the constructor, not by instances already loaded) logs its status snapshot (JSON) once a second: with `NSLog`, and appended as `<time> <json>` to `~/Library/Logs/RackBridge/snapshots.log` (`tail -f` it; no rotation, about one line a second per instance, so delete the flag file when done). The flag file is the way for Live: `launchctl setenv RACKBRIDGE_LOG 1` never reached its plug-ins in Live 12.4.7.


## Releases

A release is one zip, `RackBridge-<version>-macOS.zip`, and a `SHA256SUMS` file, built on this Mac (the signing certificate never leaves its keychain) and uploaded to the repository's GitHub Releases page by hand. The zip unzips to one folder, `RackBridge-<version>/`, holding the four bundles (`RackBridge.vst3`, `RackBridge.component`, `RackBridgeInput.vst3`, `RackBridgeInput.component`) and an `Install.txt`.

### Cutting one

With `PLUG_VERSION_STR` set to the new version in both `RackBridge/config.h` and `RackBridgeInput/config.h`, everything committed and the release commit tagged `v<version>`:

```bash
scripts/release.sh 0.3.0
```

The script refuses a dirty tree, a version that differs from either `config.h`, and an existing `releases/v<version>/`. It then:

1. builds both projects' `macOS-VST3` and `macOS-AUv2` schemes in the Release configuration into `build/release-<version>/`. The projects normally install into `~/Library/Audio/Plug-Ins` (`DEPLOYMENT_LOCATION` with `DSTROOT` set to iPlug2's `VST3_PATH` and `AU_PATH`); the script redirects all three, skips iPlug2's AU-cache reset, and fails if the installed RackBridge bundles changed (it compares every file's size and modification time before and after);
2. signs every bundle with the keychain's Developer ID Application identity, hardened runtime and a secure timestamp, nested code first, and checks it with `codesign --verify --deep --strict` and `spctl --assess --type install`;
3. notarizes the four bundles in one submission (`xcrun notarytool submit --wait`), staples the ticket to each bundle and validates it (Apple's notarization guide: tickets can be stapled to an app, bundle, disk image or flat installer package, never to a zip, so the bundles are stapled first and zipped afterwards);
4. writes `releases/v<version>/` (git-ignored): the one zip (the stapled bundles and `Install.txt` copied with `ditto` into a staging folder `RackBridge-<version>/`, then `ditto -c -k --keepParent`, extended attributes left out), `SHA256SUMS` (one line), and the debug symbols in `local/` (kept for crash reports, not uploaded). The script then unzips the zip into a temporary folder and checks each bundle again with `codesign --verify --deep --strict`, `xcrun stapler validate` and `spctl --assess --type install`;
5. prints the `gh release create … --draft --verify-tag` command that would upload the zip and `SHA256SUMS`. Nothing is uploaded by the script.

Exit status 0 means signed, notarized and stapled; 3 means signed but not notarized (see below); the zip then exists but is not for upload (only the signature is re-checked in it).

A Release build gives universal binaries (arm64 and x86_64): the projects' `ARCHS` is `$(ARCHS_STANDARD_64_BIT)` and only the Debug configuration sets `ONLY_ACTIVE_ARCH`. The Intel slice is built but untested.

### Notarization prerequisite

Notarization uses a notarytool keychain profile, `rackbridge-notary` by default (`RACKBRIDGE_NOTARY_PROFILE` names another). Without it the script stops after signing and says so. Create it once, in a terminal, with an app-specific password made at account.apple.com (notarytool prompts for it):

```bash
xcrun notarytool store-credentials rackbridge-notary --apple-id <apple-id> --team-id <team-id>
```

or with an App Store Connect API key (`--key <path to .p8> --key-id <id> --issuer <issuer>`). The credentials stay in the login keychain; the script only passes the profile's name. When the keychain holds more than one Developer ID Application identity, set `RACKBRIDGE_SIGN_IDENTITY` to the SHA-1 of the one to use (`security find-identity -v -p codesigning`).

### Installing a release

RackBridge needs macOS 15 or later. Download the zip and `SHA256SUMS` into one folder, check the zip with `shasum -a 256 -c SHA256SUMS`, and double-click it. Move the `.vst3` bundles from the unzipped folder to `~/Library/Audio/Plug-Ins/VST3` and the `.component` bundles to `~/Library/Audio/Plug-Ins/Components` (or the same folders under `/Library` for every user on the Mac), then restart or rescan the host. If a host does not list a new Audio Unit, log out and in, or run `killall -9 AudioComponentRegistrar`.

A notarized bundle with its ticket stapled loads without a warning, also offline: macOS checks the quarantined download against the stapled ticket. A bundle that is signed but not notarized (a build stopped at exit status 3) is blocked after a download: the host fails to load it or macOS reports that it cannot check it for malicious software, until the user removes the quarantine (`xattr -dr com.apple.quarantine <bundle>`); only hand such a build to people who know that.

## config.json files

What the bridge keeps of `~/Library/Application Support/RackBridge/config.json` (`bridge/src/config_store.cpp`, `engine/src/config.cpp`). The musician's side is in [studios.md](studios.md#when-configjson-cannot-be-used).

- **No file** (a new install): a file with an empty setup is written.
- **A setup that is refused** (a studio error, or a text that mentions `"modules"` but does not parse: "config.json does not parse: …"): the file is left as it is and Edit setup shows **Setup refused**. **Start a new draft** builds a draft from `config.v2.json` when it exists, else an empty one; nothing is saved until **Apply setup**.
- **Not a JSON file at all** (and no `"modules"` in it): renamed `config.json.broken` (replacing an older one) and replaced by an empty setup, which is saved.
- **A file that exists but cannot be read** (its permissions): the bridge runs on an empty setup and saves nothing over it. At the next save (an applied setup), the original stays in place and is first kept by a hard link as `config.json.unreadable` (or `.unreadable.1`, `.2`… if that exists) before the new file is renamed over `config.json`. If no link can be made, nothing is saved and the editor says why.
- **Settings from before 0.2.0** (file version 1 or 2): the first save by 0.2.0 or later keeps the old file once as `config.v2.json` (never replacing one); if that backup fails, the save fails and the next save tries again. A version 1 or 2 file at `config.json` without `"modules"` is read as first-version settings; one with `"modules"` is refused (`"modules" needs "version" 3 or later`).
- **Config version 4** (0.3.0): a file before version 4 has its wiring filled in once when it is read (an ES-3 on an ES-8's ADAT out when the device is an ES-8, an ES-6 on the first free header; where there was more than one possibility the module is marked `wiringToConfirm`), and the next save writes version 4. No copy of a version 3 file is kept.
- **Older builds are not supported on a newer file.** For the record: 0.2.x reads a version 4 file without the recorded wiring (it ignores `adatPort`), refuses a setup with an ES-6 (its `host` is recorded), and a save by it writes version 4 without the wiring, which 0.3.0 then does not fill in again. A first-version build reading a later file finds none of its own device settings in it and uses its defaults (the Clarett, outputs 11–18, inputs 13–16, the ES-5 on), keeping the timing trim, the ES-8 input trims and the inputs switch; a save by it writes a file with no setup, which a later build reads as first-version settings.

## Editor internals

Its pure logic (snapshot decoding, the port table, status text, commands, and `EditorCore`: the busy state, label commits and no-op commands) lives in `RackBridge/UI/Core` and is unit-tested with `swift test` in `RackBridge/` (section 3 of `scripts/check.sh`); the views are built by the Xcode project only. The snapshot JSON comes from a pure function, `rackbridge::plugin::snapshotJson()` (`RackBridge/snapshot_json.h`), that `RackBridge::BuildSnapshot()` feeds. Its output for a running and a no-device instance is committed as fixtures in `RackBridge/tests/RackBridgeUICoreTests/Fixtures/`: the golden test (`RackBridge/tests/run_snapshot_golden.sh`, part of `check.sh --plugin`) fails when the function's output differs from them by a byte, and the Swift tests decode them and fail when the decoder reads a key the plug-in does not write, or the plug-in writes one the decoder does not read. After a deliberate schema change, rewrite them with `RACKBRIDGE_WRITE_FIXTURES=1 RackBridge/tests/run_snapshot_golden.sh` and update the Swift tests.

## Testing

`scripts/check.sh --all` is the automated part (see Check above): unit and sanitizer tests, the Swift tests, the snapshot golden test, the plug-in builds (VST3, APP, AU), the VST3 smoke test and `auval`, none of which touch audio hardware or run inside Live. What needs the rack, Live or the oscilloscope is verified by hand and recorded in the files below. The checklists before 0.3.0 name the editor pages of their time (Ports, Device, Hardware, Calibrate); a note at the top of each says where those are now.

- [docs/testing/rack-editor-live-checklist.md](testing/rack-editor-live-checklist.md): 0.3.0's editor in two levels, the instance and the Rack, inside Live 12 and on the rack.
- [docs/testing/m1-hardware-checklist.md](testing/m1-hardware-checklist.md): `bridge_cli --clock` against the Clarett, ES-8 and ES-5 (counters, the hardware lock, the LEDs).
- [docs/testing/m1-live-checklist.md](testing/m1-live-checklist.md): the plug-in inside Live 12 (loading, the editor, transport and clock on the LEDs, ownership, device loss, export, the AU and both formats in one set, set reload, the microphone-permission prompt).
- [docs/testing/m1-trim-measurement.md](testing/m1-trim-measurement.md): the scope procedure and record table for the timing trim and the jitter.
- [docs/testing/m2-live-checklist.md](testing/m2-live-checklist.md): the M2 plug-in inside Live 12 (the Voice and CV roles, several clocks, the Calibrate page of that version and the output trim, gate timing, the AU).
- [docs/testing/m2-output-trim.md](testing/m2-output-trim.md): the DMM procedure and record table for the per-output trim, on each output's jack page.
- [docs/testing/m3-calibration-checklist.md](testing/m3-calibration-checklist.md): the M3 pitch calibrator inside Live 12 (the microphone prompt, Calibrate… and the panel, a run through ES-8 in 1 over ADAT and a Clarett line input, repeatability, a tuner and the scope's frequency counter over four octaves, the aborts, the Silent Way table retired).
- [docs/testing/m3-rig-proposal.md](testing/m3-rig-proposal.md): a frequency-counter tuning case proposed for the rig (not implemented).
- [docs/testing/m5-live-checklist.md](testing/m5-live-checklist.md): M5 inside Live 12 (the Modulators section, free and synced LFOs against Live's metronome, locate and loop jumps, resets, each envelope trigger, the Aux port's claims, set reload, bypass, export and freeze, the AU, the editor sizes); the rig's modulator cases run with `scripts/hil/run.py --case mod`.
- [docs/testing/m4-live-checklist.md](testing/m4-live-checklist.md): M4 inside Live 12 (the inputs and the microphone prompt, the loopback input trim, RackBridge Input against the DMM, the three recipes, routes and their fades, the Mixer, set reload, bypass and export, the AU, the editor sizes); the rig's loopback cases run with `scripts/hil/run.py --case loopback --loopback [--ch2]`.
- [docs/testing/m6-live-checklist.md](testing/m6-live-checklist.md): M6 inside Live 12 (the knobs, the modulator rows and their shape panels, routes born off, the Trigger button, the editor's undo, the volts readouts).
- [docs/testing/m7-live-checklist.md](testing/m7-live-checklist.md): 0.2.0 on the rig and inside Live 12 (timing on a device that is not Live's, the migration of first-version settings and sets, the Hardware page of that version and the ES-8's move between ADAT and USB, aggregate devices, the expanders, interfaces of your own, RackBridge Input and its direct reading); [docs/testing/m7-hardware-facts.md](testing/m7-hardware-facts.md): the module facts to confirm at the rack.
- [docs/testing/hil-rig.md](testing/hil-rig.md): the hardware test rig: `rb_hil` and `scripts/hil/run.py` drive the installed VST3 without Live and read the ES-8 outputs on the scope, with one command and one report (`scripts/check.sh --hil` is its dry run).

## Design

See [docs/plans/2026-10-26-rackbridge-design.md](plans/2026-10-26-rackbridge-design.md); the M1 implementation plan is [docs/plans/2026-10-26-m1-walking-skeleton.md](plans/2026-10-26-m1-walking-skeleton.md).
