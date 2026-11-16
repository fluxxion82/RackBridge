# The setup

RackBridge plays through a **setup** you describe: the audio interface RackBridge plays on, the Expert Sleepers modules wired to it and how each is connected, and the interface Live plays on. It is shared by every RackBridge in Live's process and saved in `~/Library/Application Support/RackBridge/config.json` (where it is called the studio). You edit it in **Rack › Edit setup**. Back to the [README](../README.md); the rest of the editor is in [editor.md](editor.md).

Versions:

- Version 0.2.0 replaced the fixed setup of the first version (one interface, eight ES-8 outputs on its channels 11–18, four ES-8 inputs, an ES-5 on ES-8 out 7) with a setup you describe. A Live set and the settings made with the first version keep working: the first time a later version starts, it reads the old settings as a setup with the same jacks.
- Version 0.3.0 moved the setup's page into the Rack (Edit setup, with Apply in the Rack bar and the timing trims and buffers in Audio and timing), starts a new install with an empty setup, and records how each module is connected (Connected to).

## First setup

A new install starts with an **empty setup**: no interface and no module, nothing assumed about your rig. These steps take it to a clock pulse on a jack.

1. Put RackBridge on a MIDI track in Live and open its editor. The status reads "Not set up · no audio interface chosen yet", with the notice "No audio interface is chosen yet, so nothing plays. Choose the one RackBridge plays on." Press **Show**: it opens Rack › Edit setup at the Audio interface section.
2. The section lists the audio devices your Mac sees ("ES-8 · 16 out / 12 in"; see [Which interfaces are listed](#which-interfaces-are-listed)). Add the one RackBridge plays on. Nothing is added until you press one of these:
   - an ES-8, ES-9 or NTX-8CV on USB: **Add an ES-8 here** (or **Add an ES-9 here**, **Add an NTX-8CV here**). This adds the interface and its module in one step; the module's form opens under Modules. Check it and press **Done**.
   - any other interface: **Add as interface**. Then add its modules in step 3.
   - an interface whose own outputs are DC-coupled and should carry CV: **Add, using its own jacks (DC-coupled)…**. Its form is unlike the module forms: it starts with **Label**, has no Connected to, and creates the interface only when you press **Add** (**Cancel** drops it). Fill in **Outputs**, **First output** and **Outputs' volts at full scale**. If you set **Inputs** above 0, also fill in **First input** and **Inputs' volts at full scale**, and switch on **Inputs are DC-coupled** only if they are. Then press **Add**.

   With no interface connected the section says so: modules are added to an interface, so connect it first.
3. Under **Modules**, press **Add a module** for each remaining module wired to that interface (not the one step 2 added). Each opens in its form with **Connected to** first, then the channels it uses. Change them if yours are wired differently, then press **Done**.
4. Under **Live plays on**, choose the interface selected in Live's Settings › Audio ("The same interface" when it is RackBridge's own).
5. The Rack bar at the top reads "Your unapplied setup changes: valid. Apply setup restarts audio." Press **Apply setup**. The audio restarts and the page stays on Edit setup; press **‹ Rack** to see each module with its jacks on the overview.
6. On the overview, press **‹ Back to "…"** (your track's name) to return to the instance. Set **Role** to Clock. In the **Clock** menu under Outputs, choose an output (for example ES-8 out 1), and set **Rate** to 1/4.
7. Patch that jack to a module that shows a clock (an LED, a sequencer's clock input). Start Live's transport: the jack pulses once per beat.

For the other roles, pick each instance's outputs the same way. For accurate volts, trim each output on its jack page ([testing/m2-output-trim.md](testing/m2-output-trim.md)).

Two examples of step 2 and 3:

- ES-8 on USB with an ES-3 on its ADAT out: **Add an ES-8 here** on the ES-8, then **Add a module** › ES-3, Connected to "ADAT out of ES-8".
- ES-8 behind an audio interface's ADAT port (Live on that interface): **Add as interface** on the interface, then **Add a module** › ES-8, Connected to "ADAT out of" that interface. Then set its channels to the ones your interface gives its ADAT port.

Sample rates: an ES-8 over ADAT (behind an interface or standalone), an ES-3, an ES-6, an ES-5 and its expanders work at 44.1 or 48 kHz only. At 88.2 or 96 kHz RackBridge refuses the setup and says which module ("… over ADAT needs 44.1 or 48 kHz", "… needs 44.1 or 48 kHz").

## Which interfaces are listed

The list shows the audio devices macOS sees, nothing else:

- **An ES-8 or ES-9 connected by USB is its own audio device in macOS** and appears in the list under its own name. RackBridge can play on it while Live keeps playing on another interface ([Live on another interface](#live-on-another-interface)).
- **An ES-8 or ES-3 fed by ADAT does not appear there.** It is not an audio device of its own: add the interface (or the ES-8) whose ADAT output feeds it, then add the module under Modules with Connected to that ADAT output.
- A module on a header cable (an ES-5, ES-6, ES-7 or an expander) is never listed either; it is added under Modules on the module it plugs into.

## Modules, devices and ports

- A **device** is a CoreAudio audio device: an ES-8 on USB, an audio interface such as a Clarett, or an aggregate device from Audio MIDI Setup. RackBridge finds it by its identity once it has seen it, and by its name until then.
- A **module** is a piece of hardware on a device:
  - an ES-8, ES-3, ES-9, ES-6 (with an ES-7) or NTX-8CV on the device's channels;
  - an ES-5 on an ES-8, ES-3 or ES-9;
  - an ESX-8GT or ESX-8CV on an ES-5 header;
  - an interface of your own ([below](#hardware-beyond-this-rack)).
- Every jack is a **port** named after its module's type: `es8.out1`, `es3.out4`, `es5.gate2`, `esx8cv.out3`, `generic.out1`. The editor shows them by the module's label ("ES-3 out 4"). Because the name follows the type, replacing a module by one of another type (an ES-8 by a generic interface) leaves the sets that use `es8.out1` showing that port as unresolved, in red, until you pick a port again in each of them. Removing a module says so first.
- A setup plays on **one device**: RackBridge plays on one interface at a time (several at once come in a later version).

## Edit setup

Rack › Edit setup shows the setup as a draft. Every edit is checked at once; a problem shows in red, and the Rack bar's **Apply setup** stays disabled until it is solved. **Apply setup** saves the setup and restarts RackBridge's audio; **Revert setup** drops the draft ([editor.md](editor.md#the-rack-bar)). An **i** button beside a section's or a field's title shows a short explanation under it (press it again or Escape to hide it).

### Audio interface

- The interface RackBridge plays on, with its status: "running · 48 kHz · 128", "connected · not applied yet", "not connected: plug it in, or choose another with Change…", or why it does not start.
- **Change…**: a menu of the other connected interfaces. The chosen one takes this one's place; its modules stay on it, and Live plays on stays where it was.
- **Remove interface**: removes the interface and every module on it, after a confirmation that lists the instances that would lose a port.
- Without an interface (a new install, or after removing it) the section reads "Choose the interface RackBridge plays on" and lists the connected devices with their Add buttons ([First setup](#first-setup)).
- While the setup's interface is not connected, or the setup has none, numbered steps above the section say what to do next.
- **Change…** to an interface that cannot hold the modules as they are mapped says so under it ("… has 2 outputs; the modules below use outputs up to 16: Apply setup waits until they fit."), with two ways on:
  - **Keep the modules**: you fix the channels yourself. Apply setup waits while outputs overrun the interface; inputs beyond it are accepted but do not arrive, and the sentence says so.
  - **Start this interface empty**: removes that interface's modules (**Remove these modules**), after listing the instances that would lose a port.
- A file with several interfaces (a later version plays them) shows each with its own row and its own Modules group, and the line "This version plays on one interface at a time."

### Live plays on

The interface chosen in Live's Settings › Audio. A plug-in is not told which one that is, so it is set here, in one menu. "The same interface" means Live plays on RackBridge's own interface.

### Modules

- The modules, each hosted module right under its host (an ES-5 under its ES-8, an expander under its ES-5). Each has one line of what it gives and where it sits: "8 outputs, 4 inputs · USB", "8 outputs, 4 inputs · ADAT, channels 11–18 / 13–16", "8 gates · on ES-8 (uses its output 7)". Channels are shown behind an interface and wherever they are not the module's usual ones.
- A module RackBridge has not been run with on hardware says "not yet tested on hardware". Some show a note on coupling or cabling ([below](#hardware-beyond-this-rack)).
- **Edit** opens the module's form (**Done** closes it). **Remove** first lists what goes with the module (what is wired to it), the instances that would lose a port, and how ports are named; then **Remove** or **Keep**.
- **Add a module** is one list of every module: ES-8, ES-9, ES-3, ES-5, ES-6, ES-7 (into an ES-6), ESX-8GT, ESX-8CV, NTX-8CV and "Its own jacks (DC-coupled)…". An entry is greyed until the setup has somewhere to connect it; its help says why (an ES-5 waits for an ES-8, ES-3 or ES-9 without one, an ESX for an ES-5 with a free header).
- A row whose fields are not their usual values shows a small mark naming them ("custom: timing trim, buffer", "custom: channels"). Pressing it opens the place where they are: Audio and timing, the module's Edit form, or Advanced.

### Connected to

**Connected to**, the first field of every module's form, is the module's wiring as the setup records it. It offers only what the hardware allows (Expert Sleepers' manuals) for that module in this setup:

- **ES-8**: "USB (its own audio device)" (outputs 1–8, inputs 1–4; the ES-8 becomes the setup's interface); "USB, inside …" (an aggregate device); "ADAT out of" an interface or of another ES-8 on USB (standalone mode, firmware 1.1 or later). Its four inputs come back on that ADAT port: they need a second optical cable from the ES-8's ADAT out back to that port's ADAT input.
- **ES-3**: "ADAT out of" an ES-8 on USB (one ES-3 or standalone ES-8 per ES-8 ADAT out), or of an interface that may have one.
- **ES-5**: "header of" an ES-8, ES-3 or ES-9 that has no ES-5 yet.
- **ES-6**: "header of" an ES-8 or ES-3 (one ES-6 each). Under it, **Lightpipe to**: an ES-8's ADAT input (one each) or an ADAT input of its interface.
- **ES-7**: plugs into an ES-6 (**An ES-7 is fitted** on the ES-6's form).
- **ESX-8GT, ESX-8CV**: "header of" an ES-5 with a free header, and the **Header** (2–6).
- **ES-9, NTX-8CV**: their USB device. An ES-9's optical ports are S/PDIF, so nothing ADAT is offered there.
- **An interface of your own**: its own jacks.

What happens around it:

- Where it names an interface's own ADAT port, a line says RackBridge cannot see whether the interface has one.
- Changing it records the new wiring and sets again what depends on it (the channels, the pair, the header). What sits on a module goes with it.
- Removing a module removes what is wired to it, after the confirmation, which says what could move first. The Rack bar names every module Apply setup would remove, also one a move took out.
- A move that would leave an ES-6's lightpipe nowhere to go (its ES-8's ADAT input taken, no other) is refused, and the reason shows under Connected to. A wiring the hardware cannot have (two ES-3s on one ES-8's ADAT out, two ES-6s on one header) is refused whenever it arises.
- Where RackBridge chose the wiring itself (an older setup read for the first time with more than one possibility, or a module moved with what it is wired to), the form says "RackBridge chose this wiring automatically: check it." Press **It is wired so** once it is right.

### Channels

ADAT channels are taken as whole banks of eight, each jack at its position:

- An ES-8's ADAT out is taken as its outputs 9–16, and its ADAT input as its inputs 5–12 (inferred from its 16 and 12 USB channels; Expert Sleepers do not number them).
- An interface's ADAT bank is the one it names ADAT in its channel names, else its first free eight.
- The form says these are a guess until you change them or press **Channels checked**. Neither that line nor "RackBridge chose this wiring automatically: check it." holds up **Apply setup**.
- A jack can be tested only once it is in the setup in use. So: check the proposed channels against your interface's manual, press **Apply setup**, test each jack (a test level on an output, a steady voltage on an input, which RackBridge Input shows), fix the channels if needed, then press **Channels checked** (and **It is wired so**) and **Apply setup** again.

The fields: **First output** and **First input** (every jack shifts) and **Per-jack channels**, for a module on the interface's channels.

### Adding a module

A module you add opens in its Edit form:

- Connected to, with the most likely connection chosen: an ES-5 or expander on the first host here that can take it, an ES-7 in the first ES-6 without one.
- The fields that depend on it.
- A sentence saying what it uses: "ES-3 on the ADAT out of ES-8, using its outputs 9–16.", "ES-5 on ES-3, using its output 7 (and 8 once an expander sits on header 4, 5 or 6)."
- Where channels are a guess, a line saying where to check them ("An ES-8's outputs 9–16 should be its ADAT out (after its own eight jacks). Check with a test level (Rack, the jack, Test level)."; on another interface, its next free channels).
- A problem the check finds with that module, in red under the sentence.

### An ES-5 and its pair

- An ES-5 on an ES-8 or ES-3 takes one stereo pair of its host's outputs, set with **Pair** ("outs 7/8", the default, or "outs 5/6", "outs 3/4", "outs 1/2"). Set it as the ES-5 is connected; on an ES-3 the ES-5's jumper picks the pair (factory: outputs 7 and 8).
- The pair's first output (out 7 on the default pair) carries the ES-5's data. The second (out 8) is taken too once an expander sits on header 4, 5 or 6.
- Such an output is **not a CV jack**: it is reserved as "ES-5 data", no instance can claim it, and it cannot be tested or trimmed.
- An instance that holds a jack the ES-5 now takes is listed in the Rack bar before Apply setup.
- On an ES-9 the ES-5 uses two dedicated channels instead, **Data channel** and **Second data channel** (7 and 8 on an ES-9 alone, moved up with it inside an aggregate device), so it takes none of the ES-9's outputs.
- An instance that holds a jack of an ES-5 (or of its expanders) moved onto a module of another interface is listed in the Rack bar too: an instance plays on one interface and no longer reaches it.

### Advanced

Closed by default, it holds **Live's output channel**: the channel of Live's main output on the interface Live plays on. RackBridge reads it only to line its timing up with Live's audio; it is greyed while Live plays on RackBridge's own interface. Advanced opens by itself when the page appears if Live's output channel is not 1.

Timing trims and buffers are in Rack › Audio and timing ([below](#live-on-another-interface), and [editor.md](editor.md#audio-and-timing)).

## When config.json cannot be used

- **Setup refused** in Rack › Edit setup ("config.json: setup refused: …"): RackBridge cannot use the setup in the file, and leaves the file as it is. Press **Start a new draft** (also on the overview): it starts from your settings from before 0.2.0 if they were kept, otherwise empty. Edit it and press **Apply setup**.
- "… cannot be read (Permission denied)": the file exists but RackBridge may not read it. It runs on an empty setup and does not write over the file. Fix the file's permissions and reopen Live, or build a new setup and apply it; the unreadable file is kept beside it.
- A `config.json` that is not a JSON file at all is set aside as `config.json.broken`, and RackBridge starts with an empty setup: do the [first setup](#first-setup) again. A broken file that mentions modules is not moved: it is kept and shown as **Setup refused**, as above.
- Settings saved by a first version that pointed at the ES-8 on USB with the Clarett's channels (11–18) do not start. Edit setup explains it and offers **Use the ES-8's USB channels (outs 1–8, ins 1–4)**.

What RackBridge keeps of each file, and under which names, is in [development.md](development.md#configjson-files).

## Older versions

- 0.3.0 reads a `config.json` from an older version and upgrades it: it fills in how each module is connected (where it had to choose, Edit setup asks you to check it) and writes config version 4 at its next save. It keeps no copy of a version 3 file. Settings from before 0.2.0 are kept once, as `config.v2.json`, which **Start a new draft** can use.
- **Going back to an older build is not supported.** Do not open a set with an older RackBridge after 0.3.0 has saved its `config.json`.

## Live on another interface

RackBridge can play on an interface that is not Live's, for example Live on the Clarett and the ES-8 on USB as RackBridge's interface. RackBridge then opens Live's interface a second time, only to read its timing (no audio goes there), and places what each instance plays on Live's timeline.

### The delay

Everything RackBridge plays sounds a fixed time after Live's own audio, the same for every module, so the modules stay in time with each other.

- Rack › Audio and timing (under Playing now) and Rack › Diagnostics show it: "Devices aligned 8.1 ms after Live's audio · … · up to 14 Live blocks held · ES-8 buffer 128 frames".
- Audio and timing lists a module whose own latency differs, as "Latency residual: …".
- The delay grows with the interfaces' buffer sizes: about 6 ms with the ES-8 at 64 frames, 17 ms at 256, at 48 kHz.

### The interface's timing trim

The drivers do not report every delay (the converters' own), so each interface has a **Timing trim** in Rack › Audio and timing › Part of the setup. A positive trim plays that interface later, a negative one earlier. It is added to the timing trim under Playing now. It has no effect, and the field is greyed, while Live plays on that same interface (the timing trim under Playing now still applies).

To measure it:

1. Send Live's click (a pulse at least 50 ms long on every beat, on Live's interface) and a RackBridge clock (Clock role, Rate 1/4, on an ES-8 output) to a two-channel scope.
2. Measure the average time from the click's rising edge to the clock's.
3. Set the trim to: the trim in force − (measured − the delay Audio and timing shows), and press **Apply setup**.

The rig in this repository does it with `scripts/hil/run.py --timing-live --measure-trim` (Live closed; see [docs/testing/hil-rig.md](testing/hil-rig.md)). On the machine measured in the [appendix](#appendix-timing-measured-on-one-machine) the ES-8 needed −0.45 ms at 48 kHz. The trim moves in 0.01 ms steps: type −0.45 or step to it. It is saved as `"deviceTrimMs": {"dev1": -0.45}`.

### Which buffer sizes start

RackBridge holds Live's blocks until its own interface plays them, at most 32 at a time. The number needed grows with RackBridge's interface buffer and shrinks with Live's buffer. Above 32 RackBridge does not start and says why ("ES-8 buffer too large for Live's block (256 frames against 64)").

With the ES-8 on USB and Live on the Clarett, at 44.1 or 48 kHz, as computed with typical driver latencies (Audio and timing shows your own count; the machine in the appendix showed the same):

| Live's buffer | ES-8 at 64 frames | ES-8 at 128 | ES-8 at 256 |
|---|---|---|---|
| 64 | 16 blocks | 22 | 38: does not start |
| 128 | 10 | 14 | 22 |
| 256 | 8 | 10 | 14 |
| 512 | 6 | 8 | 10 |

So with Live at 64 samples, set the ES-8's **Buffer** to 64 or 128 in Rack › Audio and timing › Part of the setup. Live at 44.1 kHz and 64 samples against an interface at 48 kHz and 256 frames does not start either. A positive trim adds to the count.

### When an interface breaks

- When Live's interface has a dropout, the instances hold (gates low, CVs where they were) until Live's timeline is back, about a second. They do the same for about a second after every Apply or restart.
- When RackBridge's own interface has a dropout, it cuts what the instances were playing at that moment: their gates go low, so the notes then playing stop (the next note plays normally). Rack › Diagnostics counts it ("cut 1×").

## Aggregate devices

An aggregate device (Audio MIDI Setup) can be the setup's interface; its channels are its sub-devices' in the order they are listed.

- macOS resamples a sub-device when its Drift Correction is on and it is not the aggregate's clock source. When the aggregate has a separate clock device, every sub-device but that one is resampled. An ES-5's (or an expander's) data must reach the ES-8 untouched. So with an ES-5 on an ES-8 inside an aggregate, either make the ES-8 the clock source, or turn its Drift Correction off and lock its clock to the others.
- Otherwise RackBridge does not start and says what to do: "ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source", or, when the aggregate has a clock device, "…: the aggregate's clock device resamples it: clear the clock device, or make ES-8 the clock".
- A multi-output device cannot carry ES-5 data at all ("…: a multi-output aggregate cannot carry encoded data").
- CV outputs on a drift-corrected sub-device play, resampled, and Audio and timing notes it.
- Changing the clock source or a sub-device's drift correction while RackBridge plays restarts its audio once; choosing what is already set restarts nothing.

## RackBridge Input on another interface

RackBridge Input picks any input port of the setup.

- When the port is on Live's interface, it applies the input's trim to the audio Live gives the track. Choosing the port picks the trim, not the audio: set the track's audio input to that input's channel (mono) in Live.
- When it is not (an ES-8 input while Live plays on the Clarett), it reads the port directly. It shows "direct from ES-8, ~N ms" and the clock correction's counts ("CV only: 0 skips, …": each correction moves an edge by one sample, fine for CV and gates, not for audio).
- Direct reading needs that interface at Live's sample rate (no resampling; otherwise it plays 0 V and says why), and works in real time only: it plays 0 V in a bounce or freeze.

## Hardware beyond this rack

RackBridge 0.2.0 was run on an ES-8 (on USB and behind a Clarett's ADAT), an ES-3 and an ES-5. Version 0.3.0 changed the editor and the setup file, not the way the modules are driven. RackBridge also describes:

- **NTX-8CV**: eight CV outputs on its own USB device. In Expert Sleepers' NTX configuration tool, tick "Enable audio channel" for each output RackBridge uses. Its CoreAudio name and channel order are not confirmed yet.
- **Your own interface** ("Its own jacks (DC-coupled)…" in Add a module, or "Add, using its own jacks (DC-coupled)…" on a new install): up to 32 outputs and 24 inputs on the device's channels.
  - Only a DC-coupled output can carry CV. Most interfaces' inputs are AC-coupled and cannot carry CV: leave **Inputs are DC-coupled** off and RackBridge will not use them for CV.
  - Enter its **Outputs' volts at full scale**: the voltage an output reaches at digital full scale. Not known? Enter 10 and apply, then on the output's jack page press **+5 V** under Test level (half of 10), measure the jack, enter twice what the meter reads, and apply again.
  - To check, send the positive test level again: the jack reads the level shown, which is half the volts entered but never more than 5 V (enter 12 and it still sends +5 V).
  - Use TRS-to-TS cables with the ring unconnected: a mono lead shorts a balanced output's ring. Outputs above ±10 V are not reached, and outputs that invert the signal are not supported.
- **Coupling notes**: the ES-9's inputs carry CV only with its DC-block filters off (per input pair, in its Configurator; the factory setting is not documented); an ES-6 mk3 ships with a DC-blocking jumper on each input pair (remove them to read CV); the ESX-8CV's wide range is about ±9.1–9.5 V (measure and trim).
- **Not yet tested on hardware** (Edit setup marks them so): ES-9, ES-6 and ES-7, ESX-8GT (until its bit order is confirmed), ESX-8CV, NTX-8CV and every interface of your own. If you run one, please open an issue with what worked and what did not (the interface, its firmware, the volts you measured).

## Appendix: timing measured on one machine

Ableton Live 12 on a Clarett 8Pre at 48 kHz, the ES-8 on USB at 128 frames, trim −0.45 ms:

- With Live's buffer at 256 and at 128 samples, RackBridge's clock against Live's click stayed within about 55 µs peak-to-peak (10 µs RMS), and its average was within 0.02 ms of the delay shown. Loops, scene launches and a buffer change kept it in time.
- With Live's buffer at 64, Live's own output on that machine broke about once a minute (a click split, doubled or late), with or without RackBridge processing, so the timing could not be confirmed there.
- On that Clarett, Live's interface also had an occasional dropout (between 0.06 and 0.3 a minute), each costing about a second of hold.

This is one machine's measurement (made with version 0.2.0), not a promise for other computers or interfaces.
