# RackBridge

A VST3/AU instrument for Ableton Live that drives a Eurorack system through Expert Sleepers modules. It talks to the audio interface directly through CoreAudio, so there's no Live audio routing to set up: describe your hardware once in the editor's Rack (Edit setup), then pick a role and the outputs you want on each track.

## Features

- **Clock:** Live's clock, run and reset to any output or ES-5 gate, with rate and pulse width.
- **Voice:** MIDI notes become pitch, gate, velocity and mod. Mono, unison or poly, with legato, bend range and fine tune.
- **CV:** eight automatable control voltages with range and slew.
- **Mixer:** sums up to four routes onto each of up to eight outputs.
- **Modulation:** two LFOs (free or synced to Live) and two ADSR envelopes per instance, plus routes from the inputs onto pitch, fine tune or CV levels.
- **Pitch calibration:** listens to an oscillator through an input, sweeps it and builds a per-voice tuning table. It can also import Silent Way tables.
- **Trim:** per-output voltage trim, and per-input trim for the first four inputs of the interface, for accurate volts.
- **RackBridge Input:** a companion audio effect that turns a trimmed input into a signal Live can use.
- **Rack:** one page for the setup every instance shares: each module's jacks and who uses them, a page per jack for its test level and trims, the setup itself (the audio interface, the modules and how each is connected), audio and timing, and diagnostics. An ES-8 or ES-9 can sit on USB while Live plays on another interface; RackBridge keeps the two in time.

## Requirements

- macOS 15 or later and Ableton Live 12.
- Expert Sleepers modules, or an audio interface with DC-coupled outputs. RackBridge knows these:
  - on USB: an ES-8, ES-9 or NTX-8CV;
  - on ADAT: an ES-3, or an ES-8 in standalone mode, behind an audio interface or an ES-8;
  - on a header: an ES-5 (on an ES-8, ES-3 or ES-9), an ES-6 with an optional ES-7 (on an ES-8 or ES-3), an ESX-8GT or ESX-8CV (on an ES-5);
  - an audio interface of your own with DC-coupled outputs.
- Run on hardware: an ES-8 (behind a Focusrite Clarett 8Pre's ADAT, and on USB with Live playing on the Clarett), an ES-3 and an ES-5. The others are described from Expert Sleepers' manuals and not yet tested on hardware; see [docs/studios.md](docs/studios.md#hardware-beyond-this-rack).

## Build

RackBridge is built with [iPlug2](https://github.com/iPlug2/iPlug2), checked out next to this repository at `../iPlug2`.

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

Use `-scheme macOS-AUv2` for the Audio Unit. Both install into `~/Library/Audio/Plug-Ins`. Run every test with `scripts/check.sh --all`.

## Documentation

- [docs/editor.md](docs/editor.md): the editor's two levels, the instance and the Rack, page by page.
- [docs/studios.md](docs/studios.md): the setup: a first setup on a new install, which interfaces are listed, modules and how they connect, Edit setup, older versions and config files, Live on another interface, aggregates, other hardware.
- [docs/development.md](docs/development.md): building, tests, environment variables, logging and the hardware checklists.
- [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md): the original design.

## License

[MIT](LICENSE)
