# RackBridge

A VST3/AU instrument for Ableton Live that drives a Eurorack system through Expert Sleepers modules or an audio interface with DC-coupled outputs. It talks to the audio interface directly through CoreAudio, so there's no Live audio routing to set up: describe your rack once in the editor, then on each track pick a role and the jacks it plays on.

Watch the [overview video](https://youtu.be/Q600MVBQr9s) for a quick tour.

[![Buy me a patch cable on Ko-fi](https://img.shields.io/badge/Buy%20me%20a%20patch%20cable-Ko--fi-FF5E5B?logo=kofi&logoColor=white)](https://ko-fi.com/fluxxion)

## Features

- **Clock:** Live's clock, run and reset on any output or gate, with rate and pulse width.
- **Voice:** MIDI notes become pitch, gate, velocity and mod. Mono, unison or poly (up to four voices), with legato, bend range and fine tune.
- **CV:** eight automatable control voltages with range and slew.
- **Mixer:** sums up to four routes onto each of up to eight outputs.
- **Modulation:** two LFOs (free or synced to Live) and two ADSR envelopes per instance. Route them, or the rack's inputs, onto pitch, fine tune, CV levels and more.
- **Pitch calibration:** listens to an oscillator through an input, sweeps it and builds a per-voice tuning table. It can also import Silent Way tables.
- **Trim:** voltage trim per output, and for the setup's first four input ports.
- **RackBridge Input:** a companion audio effect that turns a trimmed input into a signal Live can use.
- **Rack:** one place for what every instance shares: the setup (your interface, your modules and how they are connected), who uses which jack, test levels, timing and diagnostics. RackBridge can play on a different interface from Live and keeps the two in time.

## Requirements

- macOS 15 or later and Ableton Live 12.
- Hardware RackBridge knows, by how it connects:
  - **USB audio device:** ES-8, ES-9, NTX-8CV;
  - **ADAT:** ES-3, or an ES-8 in standalone mode, on an audio interface's or an ES-8's ADAT port;
  - **header cable:** ES-5 (on an ES-8, ES-3 or ES-9), ES-6 with an optional ES-7 (on an ES-8 or ES-3, plus a lightpipe into an ADAT input), ESX-8GT and ESX-8CV (on an ES-5);
  - **any audio interface** with DC-coupled outputs, using its own jacks.
- Tested on real hardware so far: ES-8, ES-3 and ES-5. The others follow Expert Sleepers' manuals ([details](docs/studios.md#other-supported-hardware)).

## Getting started

Download the signed plug-ins from the [Releases](../../releases) page, or build them (below), then follow the [getting-started guide](docs/getting-started.md): describe your rack once, send a clock, play and tune a voice.

## Build

RackBridge is built with [iPlug2](https://github.com/iPlug2/iPlug2), checked out next to this repository at `../iPlug2`.

```bash
xcodebuild -project RackBridge/projects/RackBridge-macOS.xcodeproj -scheme macOS-VST3 -configuration Debug \
  CODE_SIGN_STYLE=Manual CODE_SIGN_IDENTITY=- DEVELOPMENT_TEAM= PROVISIONING_PROFILE_SPECIFIER= CODE_SIGN_ENTITLEMENTS= build
```

Use `-scheme macOS-AUv2` for the Audio Unit. Both install into `~/Library/Audio/Plug-Ins`. Run every test with `scripts/check.sh --all`.

## Documentation

- [docs/getting-started.md](docs/getting-started.md): a short tutorial, from installing to a clock, a tuned voice and modulation.
- [docs/editor.md](docs/editor.md): the editor, page by page.
- [docs/studios.md](docs/studios.md): the setup in detail: every module and how it connects, Live on another interface, aggregates, config files.
- [docs/output-trim.md](docs/output-trim.md): trimming each output with a multimeter.
- [docs/development.md](docs/development.md): building, tests, logging and the hardware test rig.

## Support RackBridge

RackBridge is free and open source. If it’s helped you make music with your rack, you can [buy me a patch cable on Ko-fi](https://ko-fi.com/fluxxion).

## License

[MIT](LICENSE)
