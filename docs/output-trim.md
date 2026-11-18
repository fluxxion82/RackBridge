# Output trim

Measure an output with a multimeter and enter a correction for it, so that the volts RackBridge sends are the volts that arrive. Back to the [README](../README.md); the controls are described in [editor.md](editor.md).

An output is usually a few millivolts off, and its scale a few parts per thousand off. A trim is two numbers per output: the **scale** stretches every level and the **offset** shifts it. The plug-in applies them to every level it sends to that output (pitch on Linear (uncalibrated), velocity, modulation, CV slots, gates). A pitch calibration table sends its own raw voltages and bypasses the trim, and so does the test level.

With a good trim, 1 V per octave pitch lands within about ±5 mV over −5 V to +5 V.

## What you need

- A multimeter with 4 digits, on its 20 V DC range. An oscilloscope is usually not accurate enough: it catches a wrong output or a missing trim but cannot check pitch.
- A Voice instance to check the result, with the tuning notes C2, C3, C4 and C5 (MIDI 48, 60, 72 and 84) in a clip.

## Before each output

1. Unplug every cable from the output under test, including any scope probe. Leave only the multimeter leads, between the output and ground. Any load changes the reading.
2. Free the output. Press **Rack** in an instance's header and press the output's jack. The first line of its page says who holds it ("Held by …"); set that signal to None in the instance that holds it. A test level cannot share an output with a claim.

## Procedure

Stay on the output's jack page for steps 1 to 4. Leaving it releases the test level and drops a fit you have not applied.

The page's section **Test level and output trim** has the test buttons, the **Trim** line (scale · offset), the two reading fields, **Fit** and **Apply output trim**. An output is tested at half its full scale, at most 5 V: **+5 V** and **−5 V** on a 10 V output (for example an ES-8 output), "+4.25 V" and "−4.25 V" on an 8.5 V one. The buttons and the reading fields show the level.

1. Under **Test level**, press **+5 V**. Wait a second, read the multimeter and write it down as V+.
2. Press **−5 V**, wait a second and write the reading down as V−.
3. Type V+ into **Reading at +5 V** and V− into **Reading at −5 V**, in volts, and press **Fit**. The **Trim** line shows the new scale and offset, marked "pending". If the readings give a trim out of bounds, a red line appears instead (see below).
4. Press **Apply output trim**. The audio restarts for about half a second, the test level switches off and the **Trim** line shows the applied values.
5. Check the trim. Set a Voice instance's Pitch 1 to this output, with Linear (uncalibrated), Octave 0, Fine 0 and no pitch bend, play C2 to C5 and read the multimeter: −1.000 V, 0.000 V, +1.000 V and +2.000 V, each within 5 mV. A CV slot on this output works too: 0 V at 50 %, −5 V at 0 % and +5 V at 100 % of a ±5 V range. On an output with a smaller full scale, check levels it can reach, for example 0 V and ±1 V.
6. If a reading is more than 5 mV off, read V+ and V− again and repeat from step 1. The test level shows the untrimmed output even after Apply, because the test is never trimmed.
7. Put back the signal you freed and any cable you removed.

An output that carries an expander's data (an ES-5's, for example) cannot be tested while the expander is on. To trim it, remove the expander or move it to another pair in Rack › Edit setup, press **Apply setup**, trim the output, then put the expander back.

## What the numbers mean

- The trim is stored in `~/Library/Application Support/RackBridge/config.json`, under `outputTrims`, by port, for example `"es8.out3": {"scale": 1.001, "offset": 0.0025}`. An output with a scale of 1.0 and an offset of 0.0 is left out.
- The offset is stored as a fraction of 10 V, so 0.001 is 10 mV. The jack page shows it in mV.
- The fit is `scale = 2T / (V+ − V−)` and `offset = −(V+ + V−) / 2 × scale / 10`, where T is the test level (5 V on a 10 V output). Readings of exactly 5.000 and −5.000 give a scale of 1.000 and an offset of 0.
- The bounds are a scale from 0.9 to 1.1 and an offset within ±500 mV. Readings that give a trim outside them are refused with a red line: "These readings give a trim outside 0.9–1.1 / ±500 mV; check the DMM and the cable." That points to a wrong reading, not a faulty module: check the meter range, a swapped sign, a cable still on the output, or the wrong output.

## Record

An empty table to keep your own readings in:

| Output | V+ (V) | V− (V) | scale | offset (mV) | check C2 / C3 / C4 / C5 (V) | date |
|---|---|---|---|---|---|---|
| | | | | | | |
