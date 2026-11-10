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
- `analyse.py`, `test_analyse.py`: the capture driver, the statistics, the decision (`cd scripts/timing_spike && python3 -m unittest -q`).
- `build.sh`: compiles into `build/` (git-ignored).
- Task 9d: `--no-pulses`, the inNow and entry columns and the `# end` footer in `timing_spike.mm`; `analyse.py timeline` (see "Task 9d: inNow").
- The overrun experiment: `--overrun-pct`, `--overrun-every` and the `overrun` column in `timing_spike.mm`; `analyse.py overrun` (see "Overrun: is inNow scheduled or actual?").

The log is CSV with `#` lines first: `# fact,<A|B>,<key>,<value>` (name, uid, out_channel, rate, buffer, safety_offset, latency, stream_latency, as the device reported them after the start) and `# run,<key>,<value>` (ticks_per_second, t0_host, period_ticks, period_ms, pulse_frames, rate, seconds; floating-point values with 17 significant digits, host times as integers); then one row per cycle and device: `device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late` (since Task 9d also `now_valid,now_host_time,entry_host_time`, and since the overrun experiment a last column `overrun`, 1 on a cycle device A spun past on purpose, else 0; older logs without these columns still parse). A cycle whose `inOutputTime` lacks a valid sample time or host time has `valid` 0, writes zeros and schedules nothing. After the rows, a footer `# summary,<A|B>,<cycles|rows|dropped|invalid_cycles|pulses_started|pulses_late|pulses_straddled>,<n>` and `# summary,complete,1` (a log without it, from a tool that did not stop cleanly, is inconclusive). The edges file is `edge_a_s,edge_b_s` per pulse in seconds, `# bad,<reason>,...` lines for unusable captures, and the final `# status,<complete|incomplete|failed|interrupted>,kept=N,bad=N,requested=N` line; a file without a `complete` status is inconclusive. A hand-made CSV of the `edge_a_s,edge_b_s` shape replays the analysis with `analyse.py report --replay LOG...`, which waives only the status line.

## Task 9d: inNow

Two questions only a log of the HAL's "now" (`inNow`) and of the IOProc's own wake can answer, before Tasks 10-12 are built (plan Task 9d, Decision 60): (a) how far the IOProc's own entry wakes from the smooth output line, a **standalone proxy** for the fallback design's jitter (the fallback stamps with the host clock at `ProcessBlock`): it is this tool's own IOProc with Live closed, so it does not measure Live's scheduling, the graph work before `ProcessBlock` or block splitting. It is neither an upper nor a lower bound on Live's `ProcessBlock` jitter; the real number needs a measurement inside Live; (b) whether `inNow`, which FrameLock (Task 10) uses as a cycle's start, is shifted together with the Clarett's late anchors, and whether the IOProc's wake follows it. The run is evidence, not a safety verdict: Gate D's `timeline.losses` on real Live decides.

`timing_spike --no-pulses` writes zeros only (nothing scheduled, `--period-ms` ignored, `# run,pulses,0`) and logs, per cycle and device, the output stamps as before plus `now_valid`, `now_host_time` (inNow's host time, 0 with `now_valid` 0 when inNow is absent) and `entry_host_time` (`mach_absolute_time()` read first thing in the IOProc). The log ends with `# end,A,records,N,dropped,M`, the same for B, and `# end,complete,1` when the run lasted `--seconds` (0 after Ctrl-C or an error). `analyse.py timeline` needs no scope and no edges.

What you need: the devices as above, **no scope and no patch cables are needed**; Live and every other audio app quit; about 30 minutes (two runs of 15 minutes). Task 9b's eight logs have no inNow columns: `analyse.py report` still reads them unchanged and `timeline` says `NO EVIDENCE (inNow not logged)` for them.

Before you start: `bash scripts/timing_spike/build.sh` run once; `~/timing_spike_runs/innow-48k-1.log` and `innow-48k-2.log` do not exist yet.

1. Terminal: run the tool for 900 s with no pulses:
   `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 48000 --buffer-a 256 --buffer-b 256 --seconds 900 --no-pulses --log ~/timing_spike_runs/innow-48k-1.log`
   You should see: "opening A ... B ...", the rate and buffer lines, "rate and buffer stay as set; nothing is restored", "--no-pulses: every buffer is zeros; --period-ms is ignored", the facts line per device, then "--no-pulses: zeros only; running 900 s (Ctrl-C stops early)". No pulse is played. Every 5 s a progress line with both devices' cycle counts rising (about 940 cycles per 5 s at 48 kHz and 256 frames) and pulses 0.
2. Wait the 900 s without pressing Ctrl-C (Ctrl-C stops cleanly, but the log is then marked not complete and `timeline` says NO EVIDENCE).
   You should see: the final lines "A: ... cycles (0 invalid), 0 pulses started ..., 0 records dropped", the same for B, "log: ...". 900 s holds about 25 late anchor periods of the Clarett (Task 9b: one every 33 s on average).
3. Unplug the ES-8's USB cable and plug it back in; repeat step 1 with `--log ~/timing_spike_runs/innow-48k-2.log`.
   You should see: the same as steps 1 and 2.
4. `python3 scripts/timing_spike/analyse.py timeline ~/timing_spike_runs/innow-48k-1.log ~/timing_spike_runs/innow-48k-2.log`
   You should see: per log, a line per device "INNOW A: entry jitter rms ... us, p-p ... us (standalone proxy); now residual rms ...; T_now ... us, T_q ... us; episodes N (Q qualified, S shifted, F of them followed); entry - now min ... us, negative in C cycles; end steps of inNow: max ... us, median ... us against buffer 5333.3 us (K above, U not measured)", a line under each saying the entry jitter is a standalone proxy (neither an upper nor a lower bound on Live's ProcessBlock jitter; the real number needs a measurement inside Live), the detail lines under it (residual percentiles outside and inside episodes; the lag of the now steps behind the output stamp's; the end and onset steps of inNow and of the entry as max, p90, median, min; the largest step back of inNow and of the entry anywhere in the run; one line per late period with its end steps; a "FrameLock risk" line per Live buffer size the largest end step exceeds), then the log's `INNOW OUTCOME` or `INNOW: NO EVIDENCE (...)`, and last the combined `INNOW OUTCOME: ...` line. Exit status 0 for outcomes 1 and 2, 1 for outcome 3, 3 for NO EVIDENCE.

Afterwards: nothing to put back but the rate and buffer (Audio MIDI Setup, Live's audio settings). Copy the printout into `docs/testing/studio-todo.md` under the M7 entry, beside Task 9b's, and tell the orchestrator.

Record: the outcome line, any `NO EVIDENCE` reason, any "FrameLock risk" line, the sample-time breaks the printout lists.

### What the analysis does

- **Evidence first.** Per log: the footer says complete and each device has a well-formed `# end,<A|B>,records,N,dropped,M` line with `N` equal to its rows and `M` zero (a missing or mangled device footer is `NO EVIDENCE`); each device has at least 95 % of the cycles `--seconds` implies (rate / buffer x seconds), zero dropped records, consecutive cycle numbers (sample-time breaks of the HAL are listed, not failures); both devices have `now_valid` in at least 99 % of their cycles. A log failing any of these prints `INNOW: NO EVIDENCE (<the first failed check>)` and the others after "also:", and contributes nothing: repeat the run.
- **Episodes** are found from the output stamps alone, against the smooth output line (the evidence document's method: segments split at sample-time breaks, a global line, 0.25 s medians, outliers beyond 25 us, a local line over the inliers within +-1 s refitted twice). An excursion is a run of cycles beyond 25 us; a late period (episode) is an excursion with a peak beyond 50 us. An episode qualifies with at least 80 % of its cycles (and at least 8) having a valid inNow. No qualifying episode on either device is `NO EVIDENCE (no late period with valid inNow)`, with "run 900 s, or repeat" when there was no late period at all.
- **Thresholds** come from the cycles outside the excursions (and 8 cycles around them) only: median and 6 x the scaled MAD of now's residual (floor 2 us) and of `entry - now` (floor 10 us). An episode is *shifted* when its median now residual leaves the outside median by more than T_now, and *followed* when its median `entry - now` stays within T_q of the outside median.
- **The headline entry jitter** (rms and peak-to-peak in the `INNOW` line) covers every cycle with a smooth reference, including the cycles around an excursion and excursions that never qualify as episodes; the restricted outside set is used for the thresholds and the outside/inside breakdowns only.
- **The lag.** On the Clarett, inNow and the IOProc's entry shift late one cycle *after* the output stamp and step back one cycle after it (lag +1). An episode's now and entry cycles (for its shift, `dq`, coverage and the inside residuals) are its output cycles moved by the device's lag: the commonest lag of the now steps beyond 50 us at the episodes' ends and onsets (0 when none stands out).
- **End and onset steps** are inNow's own steps: at each episode's end, the largest one-cycle step back of now's residual between consecutive cycles within -1..+2 cycles of the output stamp's own step back; at its onset, the largest step forward likewise; the same for the entry. A step is not measured when a cycle of that window has no valid inNow (the step could sit there). Before 2026-11-10 the tool took the drop from the episode's last output-late cycle to the next, which with the lag is two late cycles of inNow (about 0, "at most 27.5 us"): an artefact; the real step back is the period's size D. Stacked late periods inside one episode step back in the middle too: the run-wide largest step back covers those.
- **Outcomes**, in this precedence: 3 (now without entry) when any cycle with a valid inNow (every one, including cycles with no smooth reference such as a short segment) has `entry - now` below 0 or a shifted episode is not followed (a plan revision of Tasks 10 and 11, reviewed as usual, before Task 10); 2 (now and entry together) when an episode is shifted and every shifted one is followed (FrameLock's windows stay on raw inNow; Task 13's one-buffer margin must absorb the late period's size D: a follow-up adds that allowance to commonDelay); 1 (no shift) otherwise. Across logs the higher number counts; a log with no evidence contributes nothing. Never "SAFE". An end step of inNow or the entry (stepping back at a late period's end) above one buffer period prints as a FrameLock risk at that buffer size, for Gate D's runs: at the run's own buffer and at each Live buffer of 32, 64, 128, 256 and 512 frames at the log's rate.

## Overrun: is inNow scheduled or actual?

FrameLock (Task 10) takes a cycle's `inNow` as the start of its window. `inNow` and the IOProc's own wake coincide unless an IOProc overruns its cycle, so the logs so far cannot say which of the two `inNow` is: the cycle's **scheduled** start (on the HAL's grid, whatever the IOProc did) or the **actual** wake (late after an overrun). This run makes device A's IOProc overrun on purpose, rarely, and looks at the next cycle.

`timing_spike --no-pulses --overrun-pct p` (0 < p <= 300; `--overrun-every n`, default 400, at least 4): after a 5 s warm-up, on every n-th cycle K with a valid inNow, device A's IOProc does its normal work and then busy-waits (spinning on `mach_absolute_time`, no sleep, no syscall) until host time `now_K + (1 + p/100) x P`, P the nominal buffer period (buffer / rate); the deadline is capped at the IOProc's entry + the same span, so a bogus inNow cannot hold the thread longer. The log gets a last column `overrun` (1 on such a cycle, 0 otherwise and always 0 for B), `# fact,A,overrun_pct|overrun_every|overrun_warmup_s|overrun_spin_ticks,...` and `# summary,A,overruns,N`. `--b`, `--b-out` and `--buffer-b` may be left out in this mode (device A only; `timeline` then says NO EVIDENCE for that log, which is expected). Overrunning on purpose is a dropout on A's outputs (zeros, nothing patched): harmless with nothing listening, but keep the monitors down.

What you need: the Clarett (and the ES-8 if you keep B); Live and every other audio app quit; no scope, no patch cables; about 5 minutes.

Before you start: `bash scripts/timing_spike/build.sh` run once; `~/timing_spike_runs/overrun-48k-b64.log` and `overrun-48k-b256.log` do not exist yet.

1. Terminal: the 64-frame run (120 s, about 215 overrun cycles at 30 %):
   `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 48000 --buffer-a 64 --buffer-b 256 --seconds 120 --no-pulses --overrun-pct 30 --log ~/timing_spike_runs/overrun-48k-b64.log`
   You should see: as in Task 9d's step 1, plus "--overrun-pct 30: A's IOProc spins to inNow + 1.3 x the period on every 400-th cycle after a 5 s warm-up"; the progress lines end with "overruns A n", rising by about 9 per 5 s at 64 frames (about 2 per 5 s at 256) after the first 5 s; at the end "A: n overrun cycles". (Device A only: drop `--b ES-8 --b-out 1 --buffer-b 256`; the first line then says "no B (device A only)".)
2. The same at 256 frames:
   `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 48000 --buffer-a 256 --buffer-b 256 --seconds 120 --no-pulses --overrun-pct 30 --log ~/timing_spike_runs/overrun-48k-b256.log`
   You should see: the same, with about 2 overruns per 5 s (about 50 in all after the warm-up).
3. `python3 scripts/timing_spike/analyse.py overrun ~/timing_spike_runs/overrun-48k-b64.log`, then the same for `overrun-48k-b256.log`.
   You should see: a line with P, the spin target and the overrun count, how many overrun cycles were excluded (inside or within 2 cycles of a late anchor episode of the output stamp, the `timeline` detection; how many of those start an episode themselves; how many for an invalid K, K+1 or K+2); one line per class with its count and medians (spin end - now_K, entry_{K+1} - now_K, now_{K+1} - now_K, entry_{K+1} - now_{K+1}, now_{K+2} - now_{K+1}, the sample-time steps K->K+1 and K+1->K+2); up to 10 SKIPPED or OTHER cycles; and last `INNOW IS: SCHEDULED (...)`, `ACTUAL (...)`, `SKIPS CYCLES (...)` or `MIXED/UNCLEAR (...)`. Exit 0 for the first three, 3 for MIXED/UNCLEAR or a log that is no evidence, 2 bad input.

Afterwards: the rate and buffer as after Task 9d. Copy both printouts into `docs/testing/studio-todo.md` under the M7 entry and tell the orchestrator.

### Classes and verdicts

Per overrun cycle K (with valid K+1 and K+2, none of them excluded), P the nominal period and p the fraction:

- **SKIPPED**: the sample time from K to K+1 is not exactly one buffer: the HAL dropped cycles. Reported: the frames skipped and where `now_{K+1}` landed against the P grid from `now_K`. Checked first.
- **SCHEDULED**: `now_{K+1} - now_K` within 100 us of P (then `entry_{K+1} - now_{K+1}` is about p x P: the wake is late, inNow is not).
- **ACTUAL**: `now_{K+1}` within 100 us of `entry_{K+1}`, and `now_{K+1} - now_K` at least (1 + p) x P - 100 us.
- **OTHER**: anything else.

The verdict needs at least 10 classified cycles and one class holding at least 90 % of them (OTHER never wins); otherwise `MIXED/UNCLEAR (counts)`.

What each verdict means for FrameLock:

- **SCHEDULED**: inNow stays on the grid. A block that overruns into the next cycle's scheduled start runs with that next cycle's inNow already in the past, so a FrameLock window taken from inNow can assign it to the wrong window: Task 10 must handle a block whose wake is later than the next cycle's scheduled start (a plan revision before Task 10).
- **ACTUAL**: inNow is the late wake itself, so a late block's window starts where the block really starts: it cannot be assigned to the wrong window; FrameLock on raw inNow stands.
- **SKIPS CYCLES**: the HAL drops the overrun cycle's successor(s) instead; FrameLock sees a sample-time break (Task 10's break handling decides), and where inNow lands (on the grid or not) says which of the two above applies to the cycle after the break.
- **MIXED/UNCLEAR**: no answer; repeat with more cycles (longer `--seconds`) or look at the per-class lines.

## Results

(Filled in by the owner: the printout of step 1 of "After the eight runs", the decision, the diagnostic, and what was odd.)
