# M7 timing spike

Two audio devices, one pulse each at the same host time, one scope. This tests the premise of M7's Phase D (Tasks 10-13): the HAL's output timestamps of two devices (`inOutputTime`'s sample time, host time and rate scalar) place a host time at the same instant on both jacks, to within the converters' constant latency. Design section 13 ("timing spike first"), Decision 59, review F1. Task 10 waits for the result.

The tool (`timing_spike`) opens two devices, installs one plain IOProc on each, and writes a 1 ms full-scale pulse at host times `T_k = T_0 + k * P` on one output channel per device, each at the frame its own `inOutputTime` says `T_k` plays (the convention of `bridge/src/timing.cpp`: the rate scalar is actual host ticks per frame over nominal). It logs one CSV line per cycle and device. The scope sees both jacks; `analyse.py` reads the scope's edges and the log and prints a decision.

Related documents:

- [docs/plans/2026-11-06-m7-module-chains.md](../../docs/plans/2026-11-06-m7-module-chains.md): Task 9b (this tool), the decision rule and the fallback design.
- [docs/testing/hil-rig.md](../../docs/testing/hil-rig.md): the rig and its scope layer (`scripts/hil/hil_scope.py`).
- [docs/testing/studio-todo.md](../../docs/testing/studio-todo.md): where the result is recorded.

## How to use this procedure

Work through the steps in order. Each step is one action, then "You should see" with what appears and where. Nothing here needs Live, and nothing is run by Claude: the tool opens audio devices and changes their nominal rate and buffer size. It prints what it changed and restores nothing, so set them back in Audio MIDI Setup (and Live's audio settings) afterwards if you want the old values.

## Words used here

- **A**: the Clarett 8Pre, output 1, through its line out to scope CH1. **B**: the ES-8 on USB, output 1, to scope CH2.
- **Pulse**: 1 ms at +1.0 (full scale) on one channel, zeros everywhere else, once every period `P`.
- **d**: `edge_B - edge_A` for one pulse, the scope's rising edges at half each channel's swing.
- **L**: the jack-latency difference the devices report: `(latency + stream latency)_B / rate - (latency + stream latency)_A / rate`.
- **Run**: one configuration measured once, 200 pulses, one `.log` and one `.edges.csv`.

## What you need

- **Devices**: the Clarett 8Pre on Thunderbolt, the ES-8 on USB. Live and every other audio app quit (the tool sets the rate and buffer, which another app using the device would undo).
- **Scope**: the Rigol DS1202Z-E, CH1 on Clarett out 1 (through its line out), CH2 on ES-8 out 1, both DC coupled; the Clarett's output level high enough that the pulse reads at least 1.5 V on CH1 (the capture triggers on CH1 rising through 1.0 V; lower it with `--trigger-level`). The capture sets the scope's baseline itself (inversion off, DC coupling, 20 MHz limit, as the HIL rig does) and then CH1 to 2 V/div and CH2 to 5 V/div at offset 0, so the ES-8's full-scale pulse (about +8.4 V) fits; it refuses to start when the scope does not accept the baseline, and treats a capture that reaches the screen's edge as unusable (raise `--scale-a` or `--scale-b`). The scope's USB is not held by the rigol MCP server (end it, or run from a session that has not used the rigol tools).
- **Software**: `bash scripts/timing_spike/build.sh` run once (it compiles and runs `test_spike_math`; no device). `analyse.py capture` needs the rigol-mcp virtualenv's python (`~/Development/tools/rigol-mcp/.venv/bin/python`); `analyse.py report` needs only `python3`.
- **Device names**: as Audio MIDI Setup shows them. `--a Clarett --b ES-8` works when each is a unique substring (an exact name wins, then a unique substring, then a UID; the tool lists the devices when nothing matches).
- **Scratch folder** outside the repository for the logs: `mkdir -p ~/timing_spike_runs`.

## The eight runs

Four configurations, each twice. The Clarett's buffer is 256 throughout.

| Config | Rate | ES-8 buffer | Log names |
| --- | --- | --- | --- |
| 1 | 44100 | 64 | `44k1-b64-1`, `44k1-b64-2` |
| 2 | 44100 | 256 | `44k1-b256-1`, `44k1-b256-2` |
| 3 | 48000 | 64 | `48k-b64-1`, `48k-b64-2` |
| 4 | 48000 | 256 | `48k-b256-1`, `48k-b256-2` |

Between the two runs of a configuration unplug the ES-8's USB cable and plug it back in, so the second run starts with a fresh HAL clock model. Every run uses the same steps.

## One run

Before you start:

- The patch and scope as above; no other audio app running; `~/timing_spike_runs/<name>.log` and `.edges.csv` do not exist yet (both tools refuse to overwrite).
- For the second run of a configuration: the ES-8 unplugged and replugged since the first.

1. Terminal 1, from the repository root: run the tool with the run's rate and buffer (the example is config 1, first run):
   `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 44100 --buffer-a 256 --buffer-b 64 --period-ms 1000 --seconds 900 --log ~/timing_spike_runs/44k1-b64-1.log`
   You should see: "opening A 'Clarett ...' (uid ...) out 1, B 'ES-8' (uid ...) out 1"; then, for each device, either "changed A '...': rate ... -> 44100 Hz" and "changed ...: buffer ... -> ... frames" or "... (already set)"; then "rate and buffer stay as set; nothing is restored". If a setting does not take, the tool says so and stops without playing anything.
2. Wait for the facts.
   You should see: one line per device, "A: rate 44100 buffer 256 safety offset ... latency ... stream latency ... (frames)" and the same for B, then "T0 in 1 s; running 900 s (Ctrl-C stops early)". Every 5 s a progress line, "pulses A n B n, cycles A n B n": both pulse counts rise by about 5 per line and stay equal (within one).
3. Terminal 2, as soon as terminal 1 has printed "T0 in 1 s" (a capture started earlier waits for pulses that are not there yet and counts them as unusable): capture the scope's edges (200 pulses; it takes several minutes, because the scope reads one pulse per capture). `--period-ms` must be the same as the tool's:
   `~/Development/tools/rigol-mcp/.venv/bin/python scripts/timing_spike/analyse.py capture --pulses 200 --period-ms 1000 --out ~/timing_spike_runs/44k1-b64-1.edges.csv`
   You should see: the scope's CH1 (2 V/div) and CH2 (5 V/div) show a pulse on each after every capture, CH2 about a millisecond or so after CH1 (the exact gap is what is being measured); the terminal prints "10 of 200 pulses", "20 of 200 pulses" and so on. The scope arms free-running, so a pulse that arrives while it is arming is still read, not discarded. A line "UNUSABLE capture (reason): ..." is never harmless: every capture that was armed and gave no checked pair is recorded in the edges file and makes the run INCONCLUSIVE, because dropping such captures could hide exactly the pulses that moved. Reasons: `arm_failed` (the scope did not arm or take the timebase), `no_trigger` (no pulse within 1.5 pulse periods: the tool is not running, stopped, or `--period-ms` differs), `scope_error` (a malformed reply or a USB fault), `unreadable`, `clipped` (raise `--scale-a` or `--scale-b`), `missing_a`, `missing_b`, `missing_both` (an edge outside the 24 ms window: try `--position 9e-3`, or check the patch). After 10 of them the capture stops. Fix the cause and repeat the run. Before arming, the capture applies the HIL baseline and sets CH1 to 2 V/div and CH2 to 5 V/div, reads both back, and stops with a message if the scope took something else.
4. When the capture prints "captured 200 of 200 pulses (0 unusable captures) into ...", press Ctrl-C in terminal 1. The edges file ends with `# status,complete,kept=200,bad=0,requested=200`; a capture that stopped short (timeout, too many unusable captures, Ctrl-C, a scope or configuration failure) ends with `incomplete`, `failed` or `interrupted` instead, exits non-zero, and the report calls the run INCONCLUSIVE. With unusable captures it says so: repeat the run.
   You should see: the tool stops both devices, and prints "A: ... cycles (0 invalid), ... pulses started (0 late, ... straddled), 0 records dropped", the same for B, and "log: ... Rate and buffer remain as set." Invalid cycles, late pulses or dropped records above 0 mean the run is not clean: the log's completion summary records them and the report will call the run INCONCLUSIVE; note them under Results and repeat the run. If the tool stops early with a message (a rate or buffer that did not take, a failed read of a latency, a changed output layout after the start), nothing was played and no log counts: fix that and repeat. "Straddled" is normal (a 1 ms pulse crosses a 64-frame buffer boundary often).
5. Optional, at any time: `python3 scripts/timing_spike/analyse.py report ~/timing_spike_runs/44k1-b64-1.log` for one run's statistics.
   You should see: the run's line (pulses, mean(d), RMS, peak-to-peak, L, mean(d) - L), the timestamp jitter of each device, a "log check" line per device with 0 frame mismatches and 0 short pulses, then any `PROBLEM:` lines, then the decision and diagnostic lines. Exit code 0 KEEP, 1 FALL BACK, 3 INCONCLUSIVE, 2 bad input.

Afterwards: for the next run, change the rate or buffer arguments (or unplug and replug the ES-8 for the second run of a configuration); nothing else to put back.

Record: the run's name; the unusable-capture count; anything odd on the scope.

## After the eight runs

1. `python3 scripts/timing_spike/analyse.py report ~/timing_spike_runs/*.log`
   You should see: one block per run (as in step 5 above), then exactly two closing lines:
   `DECISION: KEEP Tasks 10-13 as written (largest peak-to-peak ... ms <= 0.50 ms; spread of mean(d) - L ... ms <= 0.50 ms over 8 runs)`
   or `DECISION: FALL BACK to the fallback design: ...`, or `DECISION: INCONCLUSIVE, repeat the affected runs (...)` (a run named there has a `PROBLEM:` line saying what: an unusable capture, a pulse frame that disagrees with the analysis, a short or late pulse, an invalid cycle, dropped records, missing cycle rows for either device, no completion summary), and
   `DIAGNOSTIC: met (...)` or `DIAGNOSTIC: missed (...)`.
2. Copy the printout and the two lines into `docs/testing/studio-todo.md` under an M7 entry (Task 23 completes that entry), and tell the orchestrator.

## The decision

- **Keep Tasks 10-13 as written** when, in every run, d's peak-to-peak (ignoring the first second of the run's pulses) is at most 0.5 ms, and over the eight runs the spread of `mean(d) - L` (largest minus smallest) is at most 0.5 ms (design section 13: "if the disagreement is not constant to about 0.5 ms"). Mean and RMS are over all of a run's pulses.
- Otherwise **fall back**: the plan's writer revises Tasks 10-13 and 15a to the fallback design (commands stamped on the render thread with the host time at `ProcessBlock` plus a fixed lead; no `FrameLock`, no timing tap) before any of them runs. The plan's Task 9b section describes it.
- **Inconclusive**: any run with a problem. Nothing is decided from it, whatever the other runs say: repeat those runs (the log and edges names must be new), then run the report over all eight again.
- The **diagnostic line** (RMS <= 25 us and peak-to-peak <= 50 us in every run, the plus-or-minus one sample figures) decides nothing in M7. It says whether Gate D's diagnostic tier is reachable at all and is the first input to M8's several-device design.

## Files

- `timing_spike.mm`: the tool (CoreAudio and Foundation only; nothing from `engine/` or `bridge/`). `--help` prints the options and touches no device. Options: `--a NAME|UID --a-out N --b NAME|UID --b-out N --rate HZ --buffer-a FRAMES --buffer-b FRAMES --seconds S --period-ms P --log PATH`. It sets rate and buffer first, then reads and validates each device's output streams, channels and format, and checks them again after the start, before T0.
- `spike_math.h`, `test_spike_math.cpp`: `frameAtHost` and `effectiveScalar`, and their no-device test (run by `build.sh`).
- `analyse.py`, `test_analyse.py`: the capture driver, the statistics, the decision (`cd scripts/timing_spike && python3 -m pytest -q`).
- `build.sh`: compiles into `build/` (git-ignored).

The log is CSV with `#` lines first: `# fact,<A|B>,<key>,<value>` (name, uid, out_channel, rate, buffer, safety_offset, latency, stream_latency, as the device reported them after the start) and `# run,<key>,<value>` (ticks_per_second, t0_host, period_ticks, period_ms, pulse_frames, rate, seconds; floating-point values with 17 significant digits, host times as integers); then one row per cycle and device: `device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late`. A cycle whose `inOutputTime` lacks a valid sample time or host time has `valid` 0, writes zeros and schedules nothing. After the rows, a footer `# summary,<A|B>,<cycles|rows|dropped|invalid_cycles|pulses_started|pulses_late|pulses_straddled>,<n>` and `# summary,complete,1` (a log without it, from a tool that did not stop cleanly, is inconclusive). The edges file is `edge_a_s,edge_b_s` per pulse in seconds, `# bad,<reason>,...` lines for unusable captures, and the final `# status,<complete|incomplete|failed|interrupted>,kept=N,bad=N,requested=N` line; a file without a `complete` status is inconclusive. A hand-made CSV of the `edge_a_s,edge_b_s` shape replays the analysis with `analyse.py report --replay LOG...`, which waives only the status line.

## Results

(Filled in by the owner: the printout of step 1 of "After the eight runs", the decision, the diagnostic, and what was odd.)
