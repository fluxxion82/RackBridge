# RackBridge Input (plug-in shell)

The second iPlug2 plug-in of RackBridge: an audio effect (IGraphics) that applies a stored input trim to the audio
Live hands it and outputs the calibrated volts / 10. M7: it reads a port of the studio in `config.json` ("es9.in11", picked
in its editor and saved in its state chunk); the "Input" parameter keeps meaning ES-8 in 1-4. It builds the VST3 and the AU;
it reads `config.json` and never writes it. A port on Live's device never opens one (Live's track hands it the audio); a
port on another device is captured directly from it (design §9.3): CV and gates whose high and low phases last at least
2 samples, ~N ms behind (the editor shows N), 0 V in a bounce (direct capture is real time only). The device opens only
once Live plays the track in real time (never when the plug-in is loaded, scanned, validated by auval or recalled with a
set) and closes 5 s after the track's last real-time block. Microphone permission:
the plug-in shows no dialog of its own; it reads Live's authorization before it opens a capture and again at most once a
second while it holds one. Denied or restricted is 0 V with "microphone access for Live is denied or restricted: allow
Live in System Settings > Privacy & Security > Microphone" (a running capture is closed), retried every 2 s; not yet
determined, it asks macOS once (macOS's prompt, attributed to Live) and plays 0 V with "asking for microphone access for
Live" without starting anything until Live is allowed. A device that stops delivering holds its last value at most
250 ms, then plays 0 V ("no input from ES-8") and is reopened. Live's buffer above 4096 frames: 0 V with
"0 V: Live's buffer is N frames; direct capture takes up to 4096". The design and the plans live in `docs/plans/` at the
repo root.
Build it with `scripts/check.sh --plugin` from the repo root, or with the macOS Xcode project
`projects/RackBridgeInput-macOS.xcodeproj` (schemes `macOS-VST3`, `macOS-AUv2`).
`input_effect_core.h` holds the effect's pure parts; `tests/run_input_effect.sh` tests them (with a TSan run of the
concurrency cases), `tests/run_vst3_smoke.sh` loads the built VST3 and `tests/run_au_recall.sh` recalls states through
the installed AU.
