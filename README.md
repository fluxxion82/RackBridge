# RackBridge

RackBridge is a VST3/AU instrument for Ableton Live that drives a Eurorack system through Expert Sleepers modules (an ES-8 and an ES-5 on ES-8 out 7 in the first version; from 0.2.0 the studio you describe on its Hardware page, see [M7: studios (version 0.2.0)](#m7-studios-version-020)) on an audio interface such as a Focusrite Clarett 8Pre. It opens the audio interface through CoreAudio from inside Live's process and works in one of three roles chosen in its own UI (Clock, Voice and CV): Clock sends Live's clock, run and reset, Voice turns MIDI notes into pitch, gate, velocity and mod, and CV gives eight automatable control voltages, all to the ES-5 gates or ES-8 outputs chosen there, without any Live audio routing. The plug-in is built with [iPlug2](https://github.com/iPlug2/iPlug2) (a sibling checkout at `../iPlug2`) and a SwiftUI editor; host-independent logic lives in `engine/`, CoreAudio code in `bridge/`, the plug-in shell in `RackBridge/`.

## M7: studios (version 0.2.0)

Version 0.2.0 replaces the fixed setup of the first version (one interface, eight ES-8 outputs on its channels 11–18, four ES-8 inputs, an ES-5 on ES-8 out 7) with a **studio** you describe: the audio device RackBridge plays on, the Expert Sleepers modules on it, and the device Live plays on. A Live set and the settings made with the first version keep working without any change: the first time 0.2.0 starts, it reads your old settings as a studio with the same jacks.

### Modules, devices and ports

- A **device** is a CoreAudio audio device (the ES-8 on USB, a Clarett, an aggregate device from Audio MIDI Setup). RackBridge finds it by its identity once it has seen it, and by its name until then.
- A **module** is a piece of hardware on a device: an ES-8, ES-3, ES-9, ES-6 (with an ES-7) or NTX-8CV on the device's channels, an ES-5 on an ES-8, ES-3 or ES-9, an ESX-8GT or ESX-8CV on an ES-5 header, or an interface of your own (below).
- Every jack is a **port** named after its module's type: `es8.out1`, `es3.out4`, `es5.gate2`, `esx8cv.out3`, `generic.out1`. The editor shows them by the module's label ("ES-3 out 4"). Because the name follows the type, replacing a module by one of another type (an ES-8 by a generic interface) leaves the sets that use `es8.out1` showing that port as unresolved, in red, until you pick a port again in each of them. The Hardware page says so before you remove a module.
- In 0.2.0 a studio has **one device**: RackBridge plays on one device at a time (several at once come in a later version).

### The Hardware page

The editor's **Hardware** page (beside Device) shows the studio as a draft you edit and then apply:

- **Devices**: each device with its status ("running · 48 kHz · 128", "offline: not connected", or why it does not start), **Replace** (another connected device takes its place; its modules stay on it), **Remove**, its **Trim** and its **Buffer** (the buffer size RackBridge sets on it inside Live; "Own" leaves the device's). Connected devices that are not in the studio are listed under it.
- **Live's device**: where Live plays (the device chosen in Live's Settings › Audio), and the channel of Live's main output on it. "Same as ES-8" (the studio's device's name) means Live plays on RackBridge's own device.
- **Modules on <device>**: the modules as a tree (an ES-5 under its ES-8, an expander under its ES-5), each with its channels ("outs 1–8 · ins 1–4"), **Edit** (label, channels, the ES-5's pair, an expander's header, the ESX-8CV's range, the ES-8's link) and **Remove**, which first lists the instances that would lose a port. **Add a module** offers the types that fit.
- The ES-8's **Link** moves it between USB ("USB (its own device)": outputs 1–8, inputs 1–4, the ES-8 becomes the studio's device) and ADAT behind an interface ("ADAT behind Clarett 8Pre": outputs 11–18, inputs 13–16 on a Clarett) in one step; Live's device stays where it was.
- Every edit is checked at once; a problem shows in red and **Apply** stays disabled until it is solved. **Apply** saves the studio and restarts RackBridge's audio; **Revert** drops the draft.
- If `config.json` holds a studio RackBridge cannot use, the page shows why and offers **Start from a fresh migrated studio**: a draft made from your first-version settings (the backup `config.v2.json`, else the defaults), to edit and apply.
- Settings saved by a first version that pointed at the ES-8 on USB with the Clarett's channels (11–18) do not start; the page explains it and offers **Use the ES-8's USB channels (outs 1–8, ins 1–4)**.

### Live on another device

RackBridge can play on a device that is not Live's, for example Live on the Clarett and the ES-8 on USB as RackBridge's device. RackBridge then opens Live's device a second time, only to read its timing (no audio goes there), and places what each instance plays on Live's timeline.

- **The delay.** Everything RackBridge plays sounds a fixed time after Live's own audio, the same for every module, so the modules stay in time with each other (the Device page lists a module whose own latency differs, as "Latency residual: …"). The Device page shows it: "Devices aligned 8.1 ms after Live's audio · … · up to 14 Live blocks held · ES-8 buffer 128 frames". It grows with the devices' buffer sizes (about 6 ms with the ES-8 at 64 frames, 17 ms at 256, at 48 kHz).
- **Device trim.** The drivers do not report every delay (the converters' own), so each device has a trim on the Hardware page: a positive trim plays that device later, a negative one earlier. To measure it, send Live's click (a pulse at least 50 ms long on every beat, on Live's device) and a RackBridge clock (Clock role, Rate 1/4, on an ES-8 output) to a two-channel scope, measure the average time from the click's rising edge to the clock's, and set the trim to: the trim in force − (measured − the delay the Device page shows). The rig in this repository does it with `scripts/hil/run.py --timing-live --measure-trim` (Live closed; see [docs/testing/hil-rig.md](docs/testing/hil-rig.md)). On the measured machine below the ES-8 needed −0.45 ms at 48 kHz. The page's Trim moves in 0.1 ms steps; a finer value goes into `config.json`'s `deviceTrimMs` (for example `"deviceTrimMs": {"dev1": -0.45}`) with Live closed.
- **Which buffer sizes start.** RackBridge holds Live's blocks until its own device plays them, at most 32 at a time. The number needed grows with RackBridge's device buffer and shrinks with Live's buffer; above 32 RackBridge does not start and says why ("ES-8 buffer too large for Live's block (256 frames against 64)"). With the ES-8 on USB and Live on the Clarett, at 44.1 or 48 kHz, as computed with typical driver latencies (the Device page shows your own count; the measured machine below showed the same):

  | Live's buffer | ES-8 at 64 frames | ES-8 at 128 | ES-8 at 256 |
  |---|---|---|---|
  | 64 | 16 blocks | 22 | 38: does not start |
  | 128 | 10 | 14 | 22 |
  | 256 | 8 | 10 | 14 |
  | 512 | 6 | 8 | 10 |

  So with Live at 64 samples, set the ES-8's Buffer to 64 or 128 on the Hardware page. Live at 44.1 kHz and 64 samples against a device at 48 kHz and 256 frames does not start either. A positive trim adds to the count.
- **When a device breaks.** When Live's device has a dropout, the instances hold (gates low, CVs where they were) until Live's timeline is back, about a second; so do they for about a second after every Apply or restart. When RackBridge's own device has a dropout, it cuts what the instances were playing at that moment: their gates go low, so the notes then playing stop (the next note plays normally); the Device page counts it ("cut 1×").
- **Measured on one machine** (Ableton Live 12 on a Clarett 8Pre at 48 kHz, the ES-8 on USB at 128 frames, trim −0.45 ms): with Live's buffer at 256 and at 128 samples, RackBridge's clock against Live's click stayed within about 55 µs peak-to-peak (10 µs RMS), and its average was within 0.02 ms of the delay the Device page showed; loops, scene launches and a buffer change kept it in time. With Live's buffer at 64, Live's own output on that machine broke about once a minute (a click split, doubled or late), with or without RackBridge processing, so the timing could not be confirmed there. This is one machine's measurement, not a promise for other computers or interfaces; on that Clarett, Live's device also had an occasional dropout (between 0.06 and 0.3 a minute), each costing about a second of hold.

### Aggregate devices

An aggregate device (Audio MIDI Setup) can be the studio's device; its channels are its sub-devices' in the order they are listed. macOS resamples ("drift-corrects") every sub-device that is not the aggregate's clock source, and an ES-5's (or an expander's) data must reach the ES-8 untouched. So with an ES-5 on an ES-8 inside an aggregate, either make the ES-8 the clock source, or turn its Drift Correction off and lock its clock to the others. Otherwise RackBridge does not start and says what to do: "ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source", or, when the aggregate has a clock device, "…: the aggregate's clock device resamples it: clear the clock device, or make ES-8 the clock". A multi-output device cannot carry ES-5 data at all ("…: a multi-output aggregate cannot carry encoded data"). CV outputs on a drift-corrected sub-device play, resampled, and the Device page notes it. Changing the clock source or a sub-device's drift correction while RackBridge plays restarts its audio once; choosing what is already set restarts nothing.

### RackBridge Input on another device

RackBridge Input picks any input port of the studio. When the port is on Live's device, it applies the input's trim to the audio Live gives the track, as before. When it is not (an ES-8 input while Live plays on the Clarett), it reads the port directly, shows "direct from ES-8, ~N ms" and the clock correction's counts ("CV only: 0 skips, …": each correction moves an edge by one sample, fine for CV and gates, not for audio), and plays 0 V in a bounce or freeze (direct reading works in real time only).

### First version and 0.2.0 side by side

- **Do not run a first-version build and a 0.2.0 build on one machine.** A first-version build reading a 0.2.0 `config.json` accepts it but finds none of its own device settings in it, so it uses its defaults (the Clarett, outputs 11–18, inputs 13–16, the ES-5 on), and keeps the timing trim, the ES-8 input trims and the inputs switch. If it then saves, the file it writes has no studio, and 0.2.0 reads it as first-version settings again (your Hardware page edits are gone).
- **Going back to your first-version settings.** The first time 0.2.0 saves over first-version settings it keeps them once as `config.v2.json` beside `config.json` (in `~/Library/Application Support/RackBridge`). To restore them: quit Live, copy `config.v2.json` over `config.json`; the next start of 0.2.0 reads them as a studio again.

### Hardware beyond this rack

RackBridge 0.2.0 was run on an ES-8, ES-3 and ES-5. It also describes:

- **NTX-8CV**: eight CV outputs on its own USB device. In Expert Sleepers' NTX configuration tool, tick "Enable audio channel" for each output RackBridge uses. Its CoreAudio name and channel order are not confirmed yet.
- **Your own interface** ("Other interface (DC-coupled)…" in Add a module): up to 32 outputs and 24 inputs on the device's channels. Only a DC-coupled output can carry CV; most interfaces' inputs are AC-coupled and cannot carry CV (leave "Inputs are DC-coupled" off and RackBridge will not use them for CV). Enter its **volts at full scale**: the voltage an output reaches at digital full scale. Not known? Enter 10 and Apply, then on the Calibrate page's Output trim send the output's "+5 V" test level (Test menu; half of 10), measure the jack and enter twice what the meter reads, and Apply. To check, send the Test menu's positive level again: the jack reads the level the menu shows, which is half the volts entered but never more than 5 V (enter 12 and it still sends +5 V). Use TRS-to-TS cables with the ring unconnected: a mono lead shorts a balanced output's ring. Outputs above ±10 V are not reached, and outputs that invert the signal are not supported.
- **Coupling notes**: the ES-9's inputs carry CV only with its DC-block filters off (per input pair, in its Configurator; the factory setting is not documented); an ES-6 mk3 ships with a DC-blocking jumper on each input pair (remove them to read CV); the ESX-8CV's wide range is about ±9.1–9.5 V (measure and trim).
- **Not yet tested on hardware** (the Hardware page marks them so): ES-9, ES-6 and ES-7, ESX-8GT (until its bit order is confirmed), ESX-8CV, NTX-8CV and every interface of your own. If you run one, please open an issue with what worked and what did not (the interface, its firmware, the volts you measured).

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

The SwiftUI editor (`RackBridge/UI/`) shows what the plug-in pushes as a JSON snapshot (`kMsgTagSnapshot`, every 250 ms while the editor is open and after every command) and sends JSON commands back (`kMsgTagCommand`); the rate, pulse width, octave, fine tune, bend range and the eight CV values are ordinary host parameters. The header holds the instance label (an empty field whose placeholder is the track name: the label follows the track until one is typed; clearing the field hands it back), the role, the bridge's status and any notices (no instance slot, a refused command, a lost device, RackBridge rendering before Live, Live probably on another device because its sample rate differs, a clock that is not running yet; more than a few scroll). A snapshot the editor cannot read shows the error in the status pill and disables the editor until a readable one arrives. Below the header a segmented control picks one of five pages: the active role's page, **Ports**, **Device**, **Hardware** (from 0.2.0: the studio, see [M7: studios](#m7-studios-version-020)) and **Calibrate**. The role page is the **Clock** page (the clock, run and reset ports, rate and pulse width), the **Voice** page (mode, voices and legato, per voice the pitch and gate ports and a calibration table, the velocity and mod outputs, octave, fine tune and bend range, and the count of active voices and dropped events); each voice row has **Calibrate…**, which opens the calibration panel for that voice on the Calibrate page or the **CV** page (eight slots, each a port, a range, a slew and the value slider with its volts), or the **Mixer** page (M4: ES-8 outputs claimed by the Mixer, each the sum of up to four routes); the Voice and CV pages end with a **Mod** section (M4: routes from the ES-8 inputs onto a voice's pitch, Calibrated or Raw, with Quantize, or its fine tune, or a CV slot's level: source, destination, amount, offset, slew, on, a clip light; M5: also from the instance's LFOs and envelopes, and onto a voice's **Aux** output, an optional ES-8 output per voice picked on the Voice page); the Voice, CV and Mixer pages have a **Modulators** section above it (the Mixer's above its **Outputs**; M5: LFO 1 and 2, free in Hz or synced to Live's song position with bars of four beats, seven shapes; Env 1 and 2, ADSR with one curve, triggered by a loop, the voices' gates, an ES-8 input's threshold or Live's tempo grid; each with a live value bar); ports held by another instance or reserved are listed but disabled, ES-5 gates are hidden while the ES-5 is off and for signals that carry a level, and a port that could not be claimed shows why under its picker. **Ports** lists the sixteen ports and who holds them across every instance. **Device** has the **Inputs** section (M4: the "ES-8 inputs" switch, a meter, volts, clip light, trim and readers per input, the microphone notice with Retry, and how to hear an input in Live), the trim (applied with "Apply"; from 0.2.0 the audio device and the ES-5 are on the Hardware page) and has "Restart audio", the bridge's counters and an information line with Live's block size, the device buffer, the last block's size and its offset in the IO cycle; each setting restarts the audio device (about half a second, shown as busy). **Calibrate** has the calibration panel while one is open (listen on any CoreAudio input channel, ES-8 in 1 over ADAT recommended; the microphone permission is asked at the first Start listening, never at load; then a sweep of the voice's pitch output, its curve of cents against Linear, and Save and use / Save only / Discard; leaving the page or closing the editor cancels), imports, deletes and rescans the Silent Way calibration tables (selecting one draws its curve, or says "imported"), and trims each ES-8 output with a test level, two readings, Fit and Apply (procedure in [docs/testing/m2-output-trim.md](docs/testing/m2-output-trim.md)), and **Trim inputs** (M4: a DMM-trimmed ES-8 output patched into an ES-8 input; five levels, a fit and two checks, saved to `config.json`). A second plug-in, **RackBridge Input** (`RackBridgeInput/`, an audio effect), applies an input's stored trim to the audio Live gives it and outputs volts / 10, with a meter and its volts in its own editor.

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
- [docs/testing/m6-live-checklist.md](docs/testing/m6-live-checklist.md): M6 inside Live 12 (the knobs, the modulator rows and their shape panels, routes born off, the Trigger button, the editor's undo, the volts readouts).
- [docs/testing/m7-live-checklist.md](docs/testing/m7-live-checklist.md): 0.2.0 on the rig and inside Live 12 (timing on a device that is not Live's, the migration of first-version settings and sets, the Hardware page and the ES-8's move between ADAT and USB, aggregate devices, the expanders, interfaces of your own, RackBridge Input and its direct reading); [docs/testing/m7-hardware-facts.md](docs/testing/m7-hardware-facts.md): the module facts to confirm at the rack.
- [docs/testing/hil-rig.md](docs/testing/hil-rig.md): the hardware test rig: `rb_hil` and `scripts/hil/run.py` drive the installed VST3 without Live and read the ES-8 outputs on the scope, with one command and one report (`scripts/check.sh --hil` is its dry run).

## Design

See [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md); the M1 implementation plan is [docs/plans/2026-10-26-m1-walking-skeleton.md](docs/plans/2026-10-26-m1-walking-skeleton.md).
