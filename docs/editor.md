# Editor

What each part of the RackBridge editor shows and does, as of version 0.3.0. Back to the [README](../README.md); for a first walk-through, see [getting-started.md](getting-started.md).

The editor has two levels in one window:

- **The instance**: what this track's RackBridge does. Its role page, and for a Voice the calibration page of one voice and the calibration tables. The editor always opens here.
- **The Rack**: what every RackBridge in Live's process shares. The overview of the modules and their jacks, a page per jack, Edit setup, Audio and timing, and Diagnostics. The **Rack** button in the instance's header opens it.

The role page is the home page; every other page has a visible Back button. Moving between pages applies no setup change: those wait for **Apply setup**. A value you were typing in a field is committed when you leave its page, as when you leave the field.

Rate, pulse width, octave, fine tune, bend range and the eight CV values are ordinary host parameters, so Live can automate them. Everything else is set in the editor.

## The instance

### Header

- **Label:** the instance name, shown to other instances next to the jacks this one holds. While it's empty it follows the track name; type one to keep it, clear it to follow the track again.
- **Role:** Clock, Voice, CV or Mixer. The other roles' settings are kept.
- **Rack:** opens the Rack. It carries an orange dot while this editor holds setup changes that are not applied yet (the Rack bar, below).
- **Status:** a green dot and "Playing" while the audio interface runs. Otherwise the whole status line, for example "Not set up · no audio interface chosen yet" (grey dot) on a new install, or "Device lost · …" (red dot).
- **Notices** under the status: see [Notices](#notices).

### Role pages

- **Clock:** clock, run and reset outputs, rate and pulse width.
- **Voice:** see [Voice](#voice).
- **CV:** eight slots, each with an output, a range, a slew and a value slider showing its volts. Each slot is the host parameter "CV n".
- **Mixer:** up to eight outputs, each the sum of up to four routes, within the output's range.

### Voice

- **Mode:** Mono or Poly. **Voices:** 1 to 4. **Legato** (Mono only): a new note while one is held changes the pitch without a new gate; off, the gate drops for 1 ms and rises again.
- Each voice has a row with its **Pitch** and **Gate** outputs (the gate is optional), an optional **Aux** output, its calibration table menu and **Calibrate…**. The table menu lists Linear (uncalibrated) and the library's tables, and ends with **Manage calibration tables…**.
- **Outputs:** **Velocity** (0–5 V or 0–8 V) and **Mod** (mod wheel or aftertouch).
- **Pitch:** octave, fine tune, bend range, and a line with the notes sounding and the dropped events.

How notes are handled:

- **Mono, one voice:** last-note priority. Releasing the sounding note returns to the newest note still held (with Legato as a pitch change, without it with a new gate).
- **Mono, several voices (unison):** the same as mono, on every voice: all voices play the same note, and their gates rise and fall together.
- **Poly:** each new note goes to a free voice, round-robin. With no voice free, the voice whose note was struck earliest is stolen: it takes the new note and its gate dips for 1 ms. A stolen note does not come back when the newer one is released. A note played again while it sounds retriggers the voice that plays it. At most four voices.

### Modulators and routes

The Voice, CV and Mixer pages also have:

- **Modulators:**
  - LFO 1 and 2: free in Hz or synced to Live's song position, seven shapes.
  - Env 1 and 2: ADSR with one curve, triggered by a loop, the voices' gates, an input crossing a threshold, or Live's tempo grid. Holding **Trigger** plays an envelope without notes.
  - Each shows a live value.
- **Routes:** from an input of the setup, an LFO or an envelope onto:
  - a voice's pitch (Calibrated or Raw, optionally quantized), fine tune or Aux output;
  - a CV slot's level;
  - on the Mixer page, an output.

  Each route has a depth, an offset, a slew and an **On** switch, and shows when it clips. A new route starts switched off. Voice and CV instances have up to eight routes.

### Output menus

An output menu lists the outputs of the interface this instance plays on, by module. Outputs held by another instance or reserved (for example "ES-5 data") are listed but disabled, with the reason. Gates are left out for a signal that carries a level (pitch, velocity, mod, CV, Aux). If an output couldn't be claimed, the reason shows under its menu.

### Voice calibration page

**Calibrate…** on a voice's row opens the page "Voice N calibration", with **‹ Voice** to go back. It shows "Opening the calibration panel for voice N…" until the panel is there, or the reason it did not open ("Calibrate… on the voice's row tries again.").

1. **Listen on**: choose an input. The inputs of the setup are under "Studio inputs", every other CoreAudio input under "Other inputs". Press **Start listening**. macOS asks for microphone permission at the first **Start listening**, never when the plug-in loads.
2. Set the table's **Name**, **A4 (Hz)** and the range in volts (**From (V)**, **To (V)**: at least 2 V wide, within ±9 V), then press **Start**. RackBridge sweeps the voice's pitch output and draws the curve in cents against linear. **Cancel** stops the run.
3. Choose **Save and use on voice N**, **Save only** or **Discard**.

Saving, discarding or **Close** ends the panel, and the editor goes back to the Voice page. Leaving the page by **‹ Voice**, a role change or closing the editor ends the run; a result not saved yet is discarded ("Not saved yet: Back discards this measurement.").

### Calibration tables

**Manage calibration tables…** (the last entry of a voice row's table menu) opens "Calibration tables", with **‹ Voice** to go back. Tables are in Silent Way format. Select a table to see its curve. **Import…** adds a file, **Delete** removes a table (voices using it play Linear until another table is chosen), **Rescan** reads the folder again.

## The Rack

### Rack header

**‹ Back to "Lead"** returns to the instance (it shows the instance's label). Every other Rack page has **‹ Rack**, back to the overview. The header names the page, says "Shared by every RackBridge in this Live set's process." and shows the notices.

### Rack overview

- A line per interface with its state ("ES-8 · playing", "ES-8 · not connected"), and "Live plays on …".
- While nothing plays because of the setup (none chosen, not connected, refused, lost, stopped): the reason and one button that leads to the fix, as the notice's **Show** does. For a refused setup that button is **Start a new draft**; for a lost interface, **Restart audio**.
- A card per module, in the setup's order: its label, its connection line ("8 outputs, 4 inputs · USB"), and its jacks as numbered round buttons in rows of eight, each row led by "out", "in" or "gate".
  - An output or gate is filled by what holds it: Voice, Clock, CV, Test level, Reserved, Other. It is ringed when this instance holds it, and empty when free. An input is filled when a route reads it.
  - Under the jacks, one line per held or reserved output and gate ("out 1 · Lead (this instance) · Pitch 1"), one per input that a route reads ("in 2 · read by Lead, Bass"), and the count of free outputs and gates ("5 outputs free").
  - Press a jack or its line to open the jack's page.
- A legend for the fills, and the line "Shows which instance uses which jack. Change jacks on each instance's own page; change the hardware in Rack › Edit setup."
- **Edit setup**, **Audio and timing**, **Diagnostics**: rows that open those pages.

With no module yet it says "No modules yet. Edit setup adds your audio interface and its modules."

### A jack's page

The header names the jack ("ES-8 out 3"). **‹ Previous** and **Next ›** walk the jacks of its module.

- **Any jack:** who holds or reads it ("Held by Lead · Voice · Pitch 1", "Free: no instance uses it.", "Read by Bass, Lead."), or why it is reserved. An output that carries an ES-5's data says "Carries the ES-5's data while the ES-5 is on; nothing else can use it."
- **Output:** its **Range**, and **Sending now**: the volts it sends ("not shown" where RackBridge has no value, never "0 V"). Then **Test level and output trim**:
  - **Test level**: a positive level, **0 V**, a negative level and **Off**. The levels are half the output's full scale, at most 5 V: **+5 V** and **−5 V** on a 10 V output (for example an ES-8 or ES-3 output), "+4.25 V" and "−4.25 V" on an 8.5 V one. The test sends a raw level, held as "Test".
  - **Trim**: the output's scale and offset.
  - Read the output with a DMM at both test levels and type the readings into the two fields under them (**Reading at +5 V** and **Reading at −5 V** on a 10 V output; each field names its level). Press **Fit**: the trim line shows the new values as pending. Press **Apply output trim** (restarts the audio).
  - A test bypasses the trim; check a trimmed output through a CV slot or a voice on Linear (uncalibrated).
  - Leaving the jack (Back, Previous, Next, a notice's Show), a role change or an audio restart releases the test level; leaving also drops a pending fit. Arriving at a jack never starts a test.
  - The procedure, with its record table: [testing/m2-output-trim.md](testing/m2-output-trim.md).
- **Input:** **Meter** with the volts, a clip light and the input's trim, and the inputs' state ("The inputs are switched off: no route reads them.", the microphone permission). **Turn inputs on** or **Retry** shows where it helps. Then **Input trim**:
  - Only the first four input ports of the setup on the interface this instance plays on can be trimmed (in the setup's order, whatever channels they are mapped to); for any other, **Start** says so.
  - Patch an output trimmed with the DMM into this input and choose it as **Reference**. Its DMM trim must have been measured with the output loaded as now: patched into this input, with any probe that stays on it ("… loaded exactly as when it was trimmed."). Press **Start**.
  - RackBridge holds that output for about 5 s, sends five levels from −4 V to +4 V, fits the trim, checks it at ±3 V and saves it to `config.json`. Those are the levels for two 10 V ports; when the input or the reference has a smaller range, the levels shrink in proportion. The routes reading the input are held at zero meanwhile. **Cancel** stops it.
  - When it cannot start, the line under **Start** says why.
- **Gate:** who holds it.
- Test levels, trims and meters work on the interface this instance plays on. A jack of another interface shows its holder and says so.

### Edit setup

The setup: the audio interface RackBridge plays on, its modules and how each is connected, and the interface Live plays on. Sections **Audio interface**, **Live plays on**, **Modules** and **Advanced**. Every change is a draft until **Apply setup** in the Rack bar. An **i** button beside a title shows a short explanation under it.

[getting-started.md](getting-started.md) walks through a first setup; [studios.md](studios.md) explains the setup and every field.

### The Rack bar

While this editor holds setup changes that are not applied, every Rack page shows the Rack bar under the header (and the instance's **Rack** button its orange dot). There is one draft for the whole Rack: it stays while you move between pages and back to the instance, until you apply it, revert it or close the editor.

- The check's line: "Your unapplied setup changes: checking…", "Your unapplied setup changes: valid. Apply setup restarts audio." or the problem in red. It ends with what changed ("Changes: modules, buffer.").
- What Apply would remove: every module of the setup in use the draft no longer has ("Apply setup removes ES-3, ES-5."), and the instances that would lose a jack ("Apply: … loses its port").
- **Revert setup** drops the draft. **Apply setup** applies it and restarts the audio. On Edit setup, Return presses **Apply setup**.
- **Apply setup** stays disabled while the draft is being checked, while the check finds a problem, and while a module's Connected to names a wiring its interface cannot have (the reason shows under Connected to). A refused Apply shows its reason in the bar.
- When another RackBridge applied a setup while you edited: the bar says so and offers **Use the applied setup** (drops your changes) and **Continue with my changes** (Apply setup then replaces what the other one applied).

Apply setup applies the modules, the interfaces, Live plays on, the channels, the buffers and the timing trims under Part of the setup. It does not touch the timing trim under Playing now, and it keeps the trims of the outputs that remain; those have their own buttons. Two exceptions: an output the setup no longer has loses its trim, and a recovered setup (**Start a new draft** from settings before 0.2.0) brings its output trims with it.

### Audio and timing

Two groups, by which setup they act on:

- **Playing now** (the setup in use; these act at once):
  - Each interface with its state ("running · 48 kHz · 128").
  - **Timing trim** in 0.1 ms steps, with **Apply timing trim**: shifts everything RackBridge plays against Live's audio, whichever interface Live plays on.
  - While Live plays on another interface: the alignment line ("Devices aligned 8.1 ms after Live's audio · …"), latency residuals and the interfaces' notices.
  - **Restart audio**: stops the audio interface and starts it again; the counters start from zero (rewinds and evictions count since the plug-in loaded).
- **Inputs**: the **Inputs** switch (off: no route reads the inputs and the interface opens without them), the microphone-permission state with **Retry** or **Turn on**, and how to hear an input in Live.
- **Part of the setup** (the draft; these take effect with **Apply setup**):
  - Per interface, **Timing trim** for Live on another interface (0.01 ms steps; greyed while Live plays on that interface) and **Buffer** ("Own" leaves the interface's own). A changed row says "changed: applies with Apply setup".
  - A row you have not changed follows the applied setup, also one another RackBridge applies; a row you changed keeps your value.

Apply timing trim and Restart audio restart the audio, about half a second; the editor shows busy meanwhile. [studios.md](studios.md#live-on-another-interface) says how to measure the timing trims.

### Diagnostics

The bridge's status line, Live's interface, the alignment and block lines, the counters, the Live timeline's locks and losses, and the last restart, as selectable text for a problem report. Counts start from zero at each device start, except rewinds and evictions, which count since the plug-in loaded.

## Notices

Notices show under the header on both levels. One that has a place to fix it carries **Show**, which opens that place and brings the row into view (its tooltip names the place, "Opens Rack › Edit setup › Audio interface"). Some carry **Restart audio** instead.

| Notice | Button |
|---|---|
| "No audio interface is chosen yet, so nothing plays. Choose the one RackBridge plays on." | **Show**: Rack › Edit setup › Audio interface |
| "The saved setup plays on …, which is not connected. Plug it in, or choose another interface." | **Show**: Rack › Edit setup › Audio interface |
| "The setup in config.json was refused …" | **Show**: Rack › Edit setup › Setup refused |
| "The audio interface is not running …" | **Show**: Rack › Audio and timing › Playing now |
| "Reconnect …, then press Restart audio." | **Restart audio** |
| "… is connected again. Press Restart audio." (the last start failed for want of the interface, which is back) | **Restart audio** |
| "Live runs at …, … at …. If Live plays on another interface, choose it under “Live plays on”." | **Show**: Rack › Edit setup › Live plays on |
| "RackBridge renders before Live in each cycle: loop resets land one buffer late. …" | **Restart audio** |

Others carry no button: "No free instance slot; reload the plug-in.", "Command refused: …", "Clock ports chosen; the clock is not running yet (retrying)", a sample-rate difference with Live's interface, and the bridge's warnings. When they do not all fit, a notice without a button gives way first, and "and N more" lists the rest in its tooltip.

## Keys

- **Escape** closes an open info text. While you type in a field it goes to that field only (a knob's or a number's type-in drops the text and closes). Otherwise it goes to Live, which closes the plug-in window. Escape never goes back a page.
- **⌘Z** and **⇧⌘Z** undo and redo the editor's own history of modulator and route edits, on every page, while no text field is being edited. Only when there is nothing to undo or redo does the key go to Live; one press too many beeps. In a text field they do nothing.
- **Return** in a field commits that field. On Edit setup it also presses **Apply setup**; on no other page does it apply the setup.

While a command restarts the audio (Apply setup, Apply timing trim, Apply output trim, Restart audio: about half a second), a busy panel covers both levels and the buttons that change page do nothing.

## Where the 0.2 pages went

| 0.2 editor | 0.3.0 |
|---|---|
| Page tabs | The **Rack** button; Back buttons |
| Ports page | Rack overview: jack buttons and their lines |
| Device page: Trim, Restart audio | Rack › Audio and timing › Playing now |
| Device page: inputs switch, microphone permission | Rack › Audio and timing › Inputs |
| Device page: an input's meter and trim | The input's jack page |
| Device page: Status | Rack › Diagnostics |
| Hardware page: Setup (check, Revert, Apply) | The Rack bar |
| Hardware page: Audio interface, Live plays on, Modules | Rack › Edit setup |
| Hardware page › Advanced: timing trim, buffer | Rack › Audio and timing › Part of the setup |
| Hardware page › Advanced: Live's output channel | Rack › Edit setup › Advanced |
| Calibrate page: a voice's calibration | **Calibrate…** on the voice's row |
| Calibrate page: calibration tables | **Manage calibration tables…** in a voice row's table menu |
| Calibrate page: Output trim | The output's jack page |
| Calibrate page: Trim inputs | The input's jack page |

## RackBridge Input

A separate audio-effect plug-in. It applies an input's stored trim to the audio Live gives it and outputs volts / 10, with a meter and the volts in its own editor. See [studios.md](studios.md#rackbridge-input-on-another-interface) for an input that is not on Live's interface.
