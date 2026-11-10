# RackBridge

A VST3/AU instrument for Ableton Live that drives a Eurorack system through an Expert Sleepers ES-8 (and optional ES-5). It talks to the audio interface directly through CoreAudio, so there's no Live audio routing to set up: pick a role and the outputs you want in the plug-in's own editor.

## Features

- **Clock:** Live's clock, run and reset to any ES-8 output or ES-5 gate, with rate and pulse width.
- **Voice:** MIDI notes become pitch, gate, velocity and mod. Mono, unison or poly, with legato, bend range and fine tune.
- **CV:** eight automatable control voltages with range and slew.
- **Mixer:** sums up to four routes onto an ES-8 output.
- **Modulation:** two LFOs (free or synced to Live) and two ADSR envelopes per instance, plus routes from the ES-8 inputs onto pitch, fine tune or CV levels.
- **Pitch calibration:** listens to an oscillator through an ES-8 input, sweeps it and builds a per-voice tuning table. It can also import Silent Way tables.
- **Trim:** per-output and per-input voltage trim for accurate volts.
- **RackBridge Input:** a companion audio effect that turns a trimmed ES-8 input into a signal Live can use.

## Requirements

- macOS and Ableton Live 12.
- An Expert Sleepers ES-8. An ES-5 on ES-8 out 7 adds gates.
- Tested with a Focusrite Clarett 8Pre, with the ES-8 connected over ADAT.

## Build

RackBridge is built with [iPlug2](https://github.com/iPlug2/iPlug2), checked out next to this repository at `../iPlug2`.

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

Use `-scheme macOS-AUv2` for the Audio Unit. Both install into `~/Library/Audio/Plug-Ins`. Run every test with `scripts/check.sh --all`.

## Documentation

- [docs/editor.md](docs/editor.md): the editor's pages and controls.
- [docs/development.md](docs/development.md): building, tests, environment variables, logging and the hardware checklists.
- [docs/plans/2026-10-26-rackbridge-design.md](docs/plans/2026-10-26-rackbridge-design.md): the original design.

## License

[MIT](LICENSE)
