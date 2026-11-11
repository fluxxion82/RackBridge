# RackBridge Input (plug-in shell)

The second iPlug2 plug-in of RackBridge: an audio effect (IGraphics) that applies a stored input trim to the audio
Live hands it and outputs the calibrated volts / 10. M7: it reads a port of the studio in `config.json` ("es9.in11", picked
in its editor and saved in its state chunk); the "Input" parameter keeps meaning ES-8 in 1-4. It builds the VST3 and the AU; it reads `config.json` only and never
opens a device. The design and the plans live in `docs/plans/` at the repo root.
Build it with `scripts/check.sh --plugin` from the repo root, or with the macOS Xcode project
`projects/RackBridgeInput-macOS.xcodeproj` (schemes `macOS-VST3`, `macOS-AUv2`).
`input_effect_core.h` holds the effect's pure parts; `tests/run_input_effect.sh` tests them (with a TSan run of the
concurrency cases), `tests/run_vst3_smoke.sh` loads the built VST3 and `tests/run_au_recall.sh` recalls states through
the installed AU.
