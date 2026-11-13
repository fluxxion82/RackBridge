# Studios (version 0.2.0)

Version 0.2.0 replaces the fixed setup of the first version (one interface, eight ES-8 outputs on its channels 11–18, four ES-8 inputs, an ES-5 on ES-8 out 7) with a **studio** you describe: the audio device RackBridge plays on, the Expert Sleepers modules on it, and the device Live plays on. A Live set and the settings made with the first version keep working without any change: the first time 0.2.0 starts, it reads your old settings as a studio with the same jacks.

## Modules, devices and ports

- A **device** is a CoreAudio audio device (the ES-8 on USB, a Clarett, an aggregate device from Audio MIDI Setup). RackBridge finds it by its identity once it has seen it, and by its name until then.
- A **module** is a piece of hardware on a device: an ES-8, ES-3, ES-9, ES-6 (with an ES-7) or NTX-8CV on the device's channels, an ES-5 on an ES-8, ES-3 or ES-9, an ESX-8GT or ESX-8CV on an ES-5 header, or an interface of your own (below).
- Every jack is a **port** named after its module's type: `es8.out1`, `es3.out4`, `es5.gate2`, `esx8cv.out3`, `generic.out1`. The editor shows them by the module's label ("ES-3 out 4"). Because the name follows the type, replacing a module by one of another type (an ES-8 by a generic interface) leaves the sets that use `es8.out1` showing that port as unresolved, in red, until you pick a port again in each of them. The Hardware page says so before you remove a module.
- In 0.2.0 a studio has **one device**: RackBridge plays on one device at a time (several at once come in a later version).

## The Hardware page

The editor's **Hardware** page (beside Device) shows the studio as a draft you edit and then apply:

- **Setup**: the draft's check, **Revert** and **Apply**.
- **Audio interface**: the interface RackBridge plays on, with its status ("running · 48 kHz · 128", "not connected: plug it in, or choose another with Change…", or why it does not start), **Change…** (a menu of the other connected interfaces: the chosen one takes its place, its modules stay on it), **Remove**, its **Trim** and its **Buffer** (the buffer size RackBridge sets on it inside Live; "Own" leaves the interface's). Without an interface (after removing it, or a fresh setup) the section reads "Choose the interface RackBridge plays on" and lists the connected interfaces, each with **Add** or a suggestion ("add an ES-8 here"), and **add an interface here** for an interface of your own. A file with several interfaces (a later version plays them) shows each with its own row and its own Modules group, and the line "This version plays on one interface at a time."
- **Live plays on**: the interface chosen in Live's Settings › Audio (a plug-in is not told which one that is), and the channel of Live's main output on it. "The same interface" means Live plays on RackBridge's own interface.
- **Modules**: the modules, each hosted one right under its host (an ES-5 under its ES-8, an expander under its ES-5), each with one line of what it gives and where it sits ("8 outputs, 4 inputs · USB", "8 outputs, 4 inputs · ADAT, channels 11–18 / 13–16", "8 gates · on ES-8 (uses its output 7)"; channels are shown behind an interface and wherever they are not the module's usual ones), **Edit** (label, channels, the ES-5's pair, an expander's header, the ESX-8CV's range, the ES-8's "Connected by") and **Remove**, which first lists the instances that would lose a port. **Add a module** offers the types that fit.
- The ES-8's **Connected by** moves it between USB ("USB": outputs 1–8, inputs 1–4, the ES-8 becomes the setup's interface) and ADAT behind an interface ("ADAT behind Clarett 8Pre": outputs 11–18, inputs 13–16 on a Clarett) in one step; Live plays on stays where it was.
- An **i** button beside a section's title opens a short explanation; Escape or a click outside closes it.
- Every edit is checked at once; a problem shows in red and **Apply** stays disabled until it is solved. **Apply** saves the studio and restarts RackBridge's audio; **Revert** drops the draft.
- If `config.json` holds a studio RackBridge cannot use, the page shows why and offers **Start from a fresh migrated studio**: a draft made from your first-version settings (the backup `config.v2.json`, else the defaults), to edit and apply.
- Settings saved by a first version that pointed at the ES-8 on USB with the Clarett's channels (11–18) do not start; the page explains it and offers **Use the ES-8's USB channels (outs 1–8, ins 1–4)**.

## Live on another device

RackBridge can play on a device that is not Live's, for example Live on the Clarett and the ES-8 on USB as RackBridge's device. RackBridge then opens Live's device a second time, only to read its timing (no audio goes there), and places what each instance plays on Live's timeline.

- **The delay.** Everything RackBridge plays sounds a fixed time after Live's own audio, the same for every module, so the modules stay in time with each other (the Device page lists a module whose own latency differs, as "Latency residual: …"). The Device page shows it: "Devices aligned 8.1 ms after Live's audio · … · up to 14 Live blocks held · ES-8 buffer 128 frames". It grows with the devices' buffer sizes (about 6 ms with the ES-8 at 64 frames, 17 ms at 256, at 48 kHz).
- **Device trim.** The drivers do not report every delay (the converters' own), so each device has a trim on the Hardware page: a positive trim plays that device later, a negative one earlier. To measure it, send Live's click (a pulse at least 50 ms long on every beat, on Live's device) and a RackBridge clock (Clock role, Rate 1/4, on an ES-8 output) to a two-channel scope, measure the average time from the click's rising edge to the clock's, and set the trim to: the trim in force − (measured − the delay the Device page shows). The rig in this repository does it with `scripts/hil/run.py --timing-live --measure-trim` (Live closed; see [docs/testing/hil-rig.md](testing/hil-rig.md)). On the measured machine below the ES-8 needed −0.45 ms at 48 kHz. The page's Trim moves in 0.1 ms steps; a finer value goes into `config.json`'s `deviceTrimMs` (for example `"deviceTrimMs": {"dev1": -0.45}`) with Live closed.
- **Which buffer sizes start.** RackBridge holds Live's blocks until its own device plays them, at most 32 at a time. The number needed grows with RackBridge's device buffer and shrinks with Live's buffer; above 32 RackBridge does not start and says why ("ES-8 buffer too large for Live's block (256 frames against 64)"). With the ES-8 on USB and Live on the Clarett, at 44.1 or 48 kHz, as computed with typical driver latencies (the Device page shows your own count; the measured machine below showed the same):

  | Live's buffer | ES-8 at 64 frames | ES-8 at 128 | ES-8 at 256 |
  |---|---|---|---|
  | 64 | 16 blocks | 22 | 38: does not start |
  | 128 | 10 | 14 | 22 |
  | 256 | 8 | 10 | 14 |
  | 512 | 6 | 8 | 10 |

  So with Live at 64 samples, set the ES-8's Buffer to 64 or 128 on the Hardware page. Live at 44.1 kHz and 64 samples against a device at 48 kHz and 256 frames does not start either. A positive trim adds to the count.
- **When a device breaks.** When Live's device has a dropout, the instances hold (gates low, CVs where they were) until Live's timeline is back, about a second; so do they for about a second after every Apply or restart. When RackBridge's own device has a dropout, it cuts what the instances were playing at that moment: their gates go low, so the notes then playing stop (the next note plays normally); the Device page counts it ("cut 1×").
- **Measured on one machine** (Ableton Live 12 on a Clarett 8Pre at 48 kHz, the ES-8 on USB at 128 frames, trim −0.45 ms): with Live's buffer at 256 and at 128 samples, RackBridge's clock against Live's click stayed within about 55 µs peak-to-peak (10 µs RMS), and its average was within 0.02 ms of the delay the Device page showed; loops, scene launches and a buffer change kept it in time. With Live's buffer at 64, Live's own output on that machine broke about once a minute (a click split, doubled or late), with or without RackBridge processing, so the timing could not be confirmed there. This is one machine's measurement, not a promise for other computers or interfaces; on that Clarett, Live's device also had an occasional dropout (between 0.06 and 0.3 a minute), each costing about a second of hold.

## Aggregate devices

An aggregate device (Audio MIDI Setup) can be the studio's device; its channels are its sub-devices' in the order they are listed. macOS resamples ("drift-corrects") every sub-device that is not the aggregate's clock source, and an ES-5's (or an expander's) data must reach the ES-8 untouched. So with an ES-5 on an ES-8 inside an aggregate, either make the ES-8 the clock source, or turn its Drift Correction off and lock its clock to the others. Otherwise RackBridge does not start and says what to do: "ES-5 data on ES-8: turn drift correction off and lock its clock, or make it the clock source", or, when the aggregate has a clock device, "…: the aggregate's clock device resamples it: clear the clock device, or make ES-8 the clock". A multi-output device cannot carry ES-5 data at all ("…: a multi-output aggregate cannot carry encoded data"). CV outputs on a drift-corrected sub-device play, resampled, and the Device page notes it. Changing the clock source or a sub-device's drift correction while RackBridge plays restarts its audio once; choosing what is already set restarts nothing.

## RackBridge Input on another device

RackBridge Input picks any input port of the studio. When the port is on Live's device, it applies the input's trim to the audio Live gives the track, as before. When it is not (an ES-8 input while Live plays on the Clarett), it reads the port directly, shows "direct from ES-8, ~N ms" and the clock correction's counts ("CV only: 0 skips, …": each correction moves an edge by one sample, fine for CV and gates, not for audio), and plays 0 V in a bounce or freeze (direct reading works in real time only).

## First version and 0.2.0 side by side

- **Do not run a first-version build and a 0.2.0 build on one machine.** A first-version build reading a 0.2.0 `config.json` accepts it but finds none of its own device settings in it, so it uses its defaults (the Clarett, outputs 11–18, inputs 13–16, the ES-5 on), and keeps the timing trim, the ES-8 input trims and the inputs switch. If it then saves, the file it writes has no studio, and 0.2.0 reads it as first-version settings again (your Hardware page edits are gone).
- **Going back to your first-version settings.** The first time 0.2.0 saves over first-version settings it keeps them once as `config.v2.json` beside `config.json` (in `~/Library/Application Support/RackBridge`). To restore them: quit Live, copy `config.v2.json` over `config.json`; the next start of 0.2.0 reads them as a studio again.

## Hardware beyond this rack

RackBridge 0.2.0 was run on an ES-8, ES-3 and ES-5. It also describes:

- **NTX-8CV**: eight CV outputs on its own USB device. In Expert Sleepers' NTX configuration tool, tick "Enable audio channel" for each output RackBridge uses. Its CoreAudio name and channel order are not confirmed yet.
- **Your own interface** ("Other interface (DC-coupled)…" in Add a module): up to 32 outputs and 24 inputs on the device's channels. Only a DC-coupled output can carry CV; most interfaces' inputs are AC-coupled and cannot carry CV (leave "Inputs are DC-coupled" off and RackBridge will not use them for CV). Enter its **volts at full scale**: the voltage an output reaches at digital full scale. Not known? Enter 10 and Apply, then on the Calibrate page's Output trim send the output's "+5 V" test level (Test menu; half of 10), measure the jack and enter twice what the meter reads, and Apply. To check, send the Test menu's positive level again: the jack reads the level the menu shows, which is half the volts entered but never more than 5 V (enter 12 and it still sends +5 V). Use TRS-to-TS cables with the ring unconnected: a mono lead shorts a balanced output's ring. Outputs above ±10 V are not reached, and outputs that invert the signal are not supported.
- **Coupling notes**: the ES-9's inputs carry CV only with its DC-block filters off (per input pair, in its Configurator; the factory setting is not documented); an ES-6 mk3 ships with a DC-blocking jumper on each input pair (remove them to read CV); the ESX-8CV's wide range is about ±9.1–9.5 V (measure and trim).
- **Not yet tested on hardware** (the Hardware page marks them so): ES-9, ES-6 and ES-7, ESX-8GT (until its bit order is confirmed), ESX-8CV, NTX-8CV and every interface of your own. If you run one, please open an issue with what worked and what did not (the interface, its firmware, the volts you measured).
