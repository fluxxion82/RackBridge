# Getting started

From a new install to a clock, a voice and a few control voltages on your rack. Back to the [README](../README.md).

## What you need

- A Mac with macOS 15 or later, and Ableton Live 12.
- Expert Sleepers hardware RackBridge knows, or an audio interface with DC-coupled outputs (the list is in the README's [Requirements](../README.md#requirements)).
- Patch cables. For tuning a voice: the oscillator you want to tune, and an input RackBridge can listen on.

## Install

Download the zips from the [Releases](../../../releases) page and unzip them. Move `RackBridge.vst3` into `~/Library/Audio/Plug-Ins/VST3`, or `RackBridge.component` into `~/Library/Audio/Plug-Ins/Components`; one format is enough. RackBridge Input, the companion effect that reads the rack's inputs, goes in the same way. Or build RackBridge from source as the README's [Build](../README.md#build) section says; the build installs the plug-in itself. Open Live and let it rescan its plug-ins (Settings › Plug-Ins); RackBridge appears as an instrument.

## Describe your rack once

The example below uses an ES-8 on USB; other modules are added the same way.

1. Put RackBridge on a MIDI track and open its editor. The status reads "Not set up · no audio interface chosen yet", with the notice "No audio interface is chosen yet, so nothing plays. Choose the one RackBridge plays on." Press **Show**.
2. Rack › Edit setup lists the audio devices your Mac sees. An ES-8 or ES-9 connected by USB is its own audio device and is listed under its own name; a module fed by ADAT or a header cable is not listed, and is added under Modules instead.
3. Add the interface, by the row's own button ([studios.md](studios.md#adding-the-interface-and-modules) has the details):
   - an ES-8, ES-9 or NTX-8CV on USB: **Add an ES-8 here** (or the ES-9's, the NTX-8CV's). Its form opens under **Modules**; check it and press **Done**;
   - an audio interface with modules on its ADAT ports: **Add as interface**;
   - an audio interface whose own DC-coupled jacks carry the CV: **Add, using its own jacks (DC-coupled)…**, fill in its form and press **Add**.
4. For each other module on that interface (an ES-5 on the ES-8's header, an ES-3 on its ADAT out), press **Add a module** and choose it. Its form opens with **Connected to** first, then the channels it uses: change them if yours are wired differently, then press **Done**. For a module on an ordinary interface's ADAT port, check the proposed channels against the channels your interface's manual gives that port: Connected to alone does not set them right.
5. Under **Live plays on**, choose the interface selected in Live's Settings › Audio ("The same interface" if Live plays on the ES-8 too).
6. Press **Apply setup** in the bar at the top. The audio restarts. Press **‹ Rack**: the overview shows each module with its jacks.

You describe the rack once; every RackBridge in the set uses it.

## Send a clock

1. On the overview, press **‹ Back to "…"** (your track's name) to return to the instance.
2. Set **Role** to Clock. Under Outputs, choose a jack in the **Clock** menu (for example ES-8 out 1), and set **Rate** to 1/4. **Run** and **Reset** are optional.
3. Patch the jack to a clock input and start Live's transport: it pulses once per beat.

## Play a voice and tune it

1. Put RackBridge on another MIDI track and set **Role** to Voice.
2. In the Voice 1 row, choose a **Pitch** jack and a **Gate** jack. Patch pitch to an oscillator's 1 V/oct input and gate to an envelope. Play notes from a clip or a keyboard.
3. **Mode** (Mono or Poly) and **Voices** (1 to 4) set how notes are shared; each voice has its own row, with its own jacks.

To tune the voice, RackBridge listens to the oscillator:

1. Patch the oscillator's output (before any VCA) into an input: an input of your rack (ES-8 in 1) or any other audio input of your Mac. Use one oscillator alone, with no FM or sync, and let it warm up.
2. Press **Calibrate…** in the voice's row. Under **Listen on**, choose that input and press **Start listening**. The first time, macOS asks to let Live use the microphone: allow it.
3. Press **Start**. RackBridge sweeps the voice's pitch and measures each note.
4. Press **Save and use on voice 1**. The voice now plays through its calibration table.

## Control voltages and modulation

- **Role** CV gives eight slots: choose a jack, a range and a value for each. Each slot is the host parameter "CV n", so Live can automate it.
- The Voice, CV and Mixer pages have two LFOs and two envelopes under **Modulators**. On the Voice and CV pages, **Add route** under **Routes** sends one (or an input) to a voice's pitch, fine tune or Aux output, or to a CV slot. A route starts switched off: set its **Depth**, then tick the checkbox at the left of the route.
- **Role** Mixer sums routes onto outputs: **Add output** under Outputs, then **Add route** beside that output; its routes sit under it.

## More tracks

Use up to 16 RackBridge instances in one Live process; they all share the one rack. Use one plug-in format per Live set, all VST3 or all AU: each format carries its own bridge to the hardware and only one bridge can hold it, so an instance of the other format shows "Error · another RackBridge bridge owns the hardware …" and plays nothing. A jack another instance holds is greyed in the menus, with its holder named. The Rack overview shows who uses which jack; press a jack for its page, where you can send a test level and trim the output with a DMM ([testing/m2-output-trim.md](testing/m2-output-trim.md)).

## When something is wrong

- The status line and the notices under the header say what is wrong. A notice with **Show** opens the place to fix it; one with **Restart audio** restarts the audio interface.
- Rack › **Diagnostics** shows the bridge's status and counters as text you can copy into a problem report.

## Read more

- [editor.md](editor.md): every page and control of the editor.
- [studios.md](studios.md): the setup in detail: every module and how it connects, other interfaces, Live on another interface, config files.
