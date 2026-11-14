# Editor

What each part of the RackBridge editor shows and does. Back to the [README](../README.md).

Rate, pulse width, octave, fine tune, bend range and the eight CV values are ordinary host parameters, so Live can automate them. Everything else is set in the editor.

## Header

- **Label:** the instance name. While it's empty it follows the track name; type one to keep it, clear it to follow the track again.
- **Role:** Clock, Voice, CV or Mixer.
- **Status:** the bridge's state, plus notices such as no free instance slot, a refused command, a lost device, Live on a different device (its sample rate differs) or a clock that isn't running yet.

Below the header, tabs pick the active role's page, **Ports**, **Device** or **Calibrate**.

## Role pages

- **Clock:** clock, run and reset ports, rate and pulse width.
- **Voice:** mode (mono, unison or poly), voice count and legato. Each voice has its pitch and gate ports (the gate is optional), a calibration table and **Calibrate…**, which opens the calibration panel for that voice. Also velocity and mod outputs, octave, fine tune, bend range, an optional **Aux** output per voice, and counts of active voices and dropped events.
- **CV:** eight slots, each with a port, a range, a slew and a value slider showing its volts.
- **Mixer:** ES-8 outputs claimed by the Mixer, each the sum of up to four routes.

The Voice, CV and Mixer pages also have:

- **Modulators:**
  - LFO 1 and 2: free in Hz or synced to Live's song position, seven shapes.
  - Env 1 and 2: ADSR with one curve, triggered by a loop, the voices' gates, an ES-8 input crossing a threshold, or Live's tempo grid.
  - Each shows a live value bar.
- **Mod:** routes from an ES-8 input, LFO or envelope onto:
  - a voice's pitch (calibrated or raw, optionally quantized), fine tune or Aux output;
  - a CV slot's level.

  Each route has amount, offset, slew, an on switch and a clip light.

Port pickers list ports held by another instance or reserved, but disabled. ES-5 gates are hidden while the ES-5 is off and for signals that carry a level. If a port couldn't be claimed, the reason shows under its picker.

## Ports

All sixteen ports and which instance holds each one, under their modules' headings. With several interfaces (a file a later version plays), each interface's modules come under "On <interface>"; with one, there is no interface heading.

## Device

- The audio interface, the modules (the ES-5 among them) and the interface Live plays on are on the **Hardware** page since 0.2.0. The Ports page itself is read-only, and its first line says so.
- **Timing trim:** applied with **Apply**.
- **Inputs:** the "ES-8 inputs" switch and, per input, a meter, volts, clip light, trim and who's reading it. Also the microphone-permission notice with **Retry**, and how to hear an input in Live.
- **Restart audio**, the bridge's counters, and an info line with Live's block size, the device buffer, the last block's size and its offset in the IO cycle.

Applying the trim or a setup restarts audio ("Applying the setup…"). That takes about half a second, and the editor shows busy meanwhile.

## Hardware

New in 0.2.0: the setup (the audio interface RackBridge plays on, its modules and their channels, the interface Live plays on) as a draft you edit and apply. See [studios.md](studios.md).

## Calibrate

- **Calibration panel** (opened from a voice's **Calibrate…**):
  1. Pick any CoreAudio input to listen on; ES-8 in 1 over ADAT is recommended. macOS asks for microphone permission at the first **Start listening**, never when the plug-in loads.
  2. RackBridge sweeps the voice's pitch output and draws the curve in cents against linear.
  3. Choose **Save and use**, **Save only** or **Discard**.

  Leaving the page or closing the editor cancels the run.
- **Silent Way tables:** import, delete and rescan. Selecting a table draws its curve.
- **Output trim:** per ES-8 output, a test level, two readings, **Fit** and **Apply**. Procedure: [testing/m2-output-trim.md](testing/m2-output-trim.md).
- **Trim inputs:** patch a trimmed ES-8 output into an ES-8 input. Five levels, a fit and two checks, saved to `config.json`.

## RackBridge Input

A separate audio-effect plug-in. It applies an input's stored trim to the audio Live gives it and outputs volts / 10, with a meter and the volts in its own editor.
