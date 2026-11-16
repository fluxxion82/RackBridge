# RackBridge

A VST3/AU instrument for Ableton Live that drives a Eurorack system through Expert Sleepers modules or an audio interface with DC-coupled outputs. It talks to the audio interface directly through CoreAudio, so there's no Live audio routing to set up: describe your rack once in the editor, then on each track pick a role and the jacks it plays on.

## Features

- **Clock:** Live's clock, run and reset on any output or gate, with rate and pulse width.
- **Voice:** MIDI notes become pitch, gate, velocity and mod. Mono, unison or poly (up to four voices), with legato, bend range and fine tune.
- **CV:** eight automatable control voltages with range and slew.
- **Mixer:** sums up to four routes onto each of up to eight outputs.
- **Modulation:** two LFOs (free or synced to Live) and two ADSR envelopes per instance, plus routes from them or from the inputs onto pitch, fine tune, an Aux output, CV levels or Mixer outputs.
- **Pitch calibration:** listens to an oscillator through an input, sweeps it and builds a per-voice tuning table. It can also import Silent Way tables.
- **Trim:** per-output voltage trim, and per-input trim for the setup's first four input ports, for accurate volts.
- **RackBridge Input:** a companion audio effect that turns a trimmed input into a signal Live can use.
- **Rack:** one place for what every instance shares: each module's jacks and who uses them, a page per jack for its test level and trims, the setup itself (the audio interface, the modules and how each is connected), audio and timing, and diagnostics. RackBridge can play on another interface than Live's and keeps the two in time.

## Requirements

- macOS 15 or later and Ableton Live 12.
- Hardware RackBridge knows, by how it connects:
  - **USB audio device:** ES-8, ES-9, NTX-8CV;
  - **ADAT:** ES-3, or an ES-8 in standalone mode, on an audio interface's or an ES-8's ADAT port;
  - **header cable:** ES-5 (on an ES-8, ES-3 or ES-9), ES-6 with an optional ES-7 (on an ES-8 or ES-3), ESX-8GT and ESX-8CV (on an ES-5);
  - **any audio interface** with DC-coupled outputs, using its own jacks.
- Tested on real hardware so far: ES-8, ES-3 and ES-5. The others follow Expert Sleepers' manuals ([details](docs/studios.md#hardware-beyond-this-rack)).

## Quick start

The [getting-started guide](docs/getting-started.md) walks through each step.

1. Build and install the plug-in (see Build below).
2. Put RackBridge on a MIDI track in Live and open its editor.
3. In Rack › Edit setup, choose your interface, add your modules and press **Apply setup**.
4. Set a track's role to Clock and choose the jack its clock plays on.
5. Set another track's role to Voice, choose its pitch and gate jacks, and tune it with **Calibrate…**.
6. Add CV tracks and route the LFOs and envelopes to pitch or CV.

## Build

RackBridge is built with [iPlug2](https://github.com/iPlug2/iPlug2), checked out next to this repository at `../iPlug2`.

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

Use `-scheme macOS-AUv2` for the Audio Unit. Both install into `~/Library/Audio/Plug-Ins`. Run every test with `scripts/check.sh --all`.

## Documentation

- [docs/getting-started.md](docs/getting-started.md): a short tutorial, from installing to a clock, a tuned voice and modulation.
- [docs/editor.md](docs/editor.md): the editor's two levels, the instance and the Rack, page by page.
- [docs/studios.md](docs/studios.md): the setup in detail: adding the interface and modules in every case, which interfaces are listed, modules and how they connect, Edit setup, older versions and config files, Live on another interface, aggregates, other hardware.
- [docs/development.md](docs/development.md): building, tests, environment variables, logging and the hardware checklists.
- [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md): the original design.

## License

[MIT](LICENSE)
