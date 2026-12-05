# Timing spike

A measurement tool for one question: do the HAL's output timestamps of two audio devices place the same host time at
the same instant on both devices' jacks, to within the converters' constant latency? RackBridge's multi-device timing
(`bridge/src/timing.cpp`) assumes so.

`timing_spike` opens two devices, installs one plain IOProc on each, and writes a 1 ms full-scale pulse at host times
`T_k = T_0 + k * P` on one output channel per device, each at the frame its own `inOutputTime` says `T_k` plays (the
rate scalar is actual host ticks per frame over nominal). It logs one CSV line per cycle and device. A scope sees both
jacks; `analyse.py` reads the scope's edges and the log and prints a decision. Two further modes (`--no-pulses`, with
`--overrun-pct`) need no scope and examine `inNow` and the IOProc's wake.

The tool opens audio devices and changes their nominal rate and buffer size. It prints what it changed and restores
nothing: set them back in Audio MIDI Setup (and your DAW's audio settings) afterwards.

## Terms

- **A**, **B**: the two devices (`--a`, `--b`); A's output goes to scope CH1, B's to CH2.
- **Pulse**: 1 ms at +1.0 on one channel, zeros elsewhere, once every period `P` (`--period-ms`).
- **d**: `edge_B - edge_A` for one pulse, the scope's rising edges at half each channel's swing.
- **L**: the jack-latency difference the devices report: `(latency + stream latency)_B / rate - (latency + stream latency)_A / rate`.
- **Run**: one configuration measured once, 200 pulses, one `.log` and one `.edges.csv`.

## What you need

- Two audio devices; every other audio app quit (the tool sets rate and buffer, which another app would undo).
- For the pulse runs: a Rigol DS1202Z-E scope, CH1 on A's output 1 and CH2 on B's output 1, both DC coupled. The capture
  triggers on CH1 rising through 1.0 V (change with `--trigger-level`), so the pulse must read at least 1.5 V there. It
  sets the scope's baseline itself (inversion off, DC coupling, 20 MHz limit) and then CH1 to 2 V/div and CH2 to 5 V/div
  at offset 0; it refuses to start when the scope does not accept the baseline, and treats a capture that reaches the
  screen's edge as unusable (raise `--scale-a` or `--scale-b`). The scope's USB must not be held by another program.
- `bash scripts/timing_spike/build.sh` once (compiles the tool and runs `test_spike_math`; no device).
  `analyse.py capture` needs a Python with the rigol-mcp package (`~/Development/tools/rigol-mcp/.venv/bin/python`);
  the other modes need only `python3`.
- Device names as Audio MIDI Setup shows them. An exact name wins, then a unique substring, then a UID; the tool lists
  the devices when nothing matches.
- A folder outside the repository for the logs: `mkdir -p ~/timing_spike_runs`. Neither tool overwrites a file.

## Pulse runs: do the timestamps agree?

Four configurations, two runs each (unplug and replug B's USB cable between the two runs so the second starts with a
fresh HAL clock model). A's buffer is 256 throughout.

| Config | Rate | B buffer | Log names |
| --- | --- | --- | --- |
| 1 | 44100 | 64 | `44k1-b64-1`, `44k1-b64-2` |
| 2 | 44100 | 256 | `44k1-b256-1`, `44k1-b256-2` |
| 3 | 48000 | 64 | `48k-b64-1`, `48k-b64-2` |
| 4 | 48000 | 256 | `48k-b256-1`, `48k-b256-2` |

One run, config 1 first run (devices `Clarett` and `ES-8` as an example):

1. Terminal 1, from the repository root:
   `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 44100 --buffer-a 256 --buffer-b 64 --period-ms 1000 --seconds 900 --log ~/timing_spike_runs/44k1-b64-1.log`
   It prints "opening A ... B ...", each rate and buffer change (or "(already set)"), and "rate and buffer stay as set;
   nothing is restored". If a setting does not take it stops without playing. Then one facts line per device ("A: rate
   44100 buffer 256 safety offset ... latency ... stream latency ... (frames)") and "T0 in 1 s; running 900 s (Ctrl-C
   stops early)". Every 5 s a progress line "pulses A n B n, cycles A n B n": both pulse counts rise together.
2. Terminal 2, once terminal 1 printed "T0 in 1 s" (`--period-ms` must match the tool's):
   `~/Development/tools/rigol-mcp/.venv/bin/python scripts/timing_spike/analyse.py capture --pulses 200 --period-ms 1000 --out ~/timing_spike_runs/44k1-b64-1.edges.csv`
   It prints "10 of 200 pulses", "20 of 200 pulses" and so on (several minutes: the scope reads one pulse per capture).
   An armed capture that yields no checked pair prints `UNUSABLE capture (reason): ...`, is recorded in the edges file
   and makes the run INCONCLUSIVE. Reasons: `arm_failed`, `no_trigger` (no pulse within 1.5 periods: the tool is not
   running, or `--period-ms` differs), `scope_error`, `unreadable`, `clipped` (raise `--scale-a`/`--scale-b`),
   `missing_a`, `missing_b`, `missing_both` (an edge outside the 24 ms window: try `--position 9e-3`, or check the
   patch). After 10 the capture stops: fix the cause and repeat the run.
3. When the capture prints "captured 200 of 200 pulses (0 unusable captures) into ...", press Ctrl-C in terminal 1. The
   edges file ends with `# status,complete,kept=200,bad=0,requested=200`; a capture that stopped short ends with
   `incomplete`, `failed` or `interrupted`, exits non-zero, and the report calls the run INCONCLUSIVE. The tool prints
   "A: ... cycles (0 invalid), ... pulses started (0 late, ... straddled), 0 records dropped", the same for B, and
   "log: ...". Invalid cycles, late pulses or dropped records above 0 make the run INCONCLUSIVE; repeat it
   ("straddled" is normal).
4. Optional, one run: `python3 scripts/timing_spike/analyse.py report ~/timing_spike_runs/44k1-b64-1.log` prints the
   run's line (pulses, mean(d), RMS, peak-to-peak, L, mean(d) - L), each device's timestamp jitter, a "log check" line
   per device, any `PROBLEM:` lines, then the decision and diagnostic lines.

After all eight runs: `python3 scripts/timing_spike/analyse.py report ~/timing_spike_runs/*.log` prints one block per
run, then two closing lines:

- `DECISION: KEEP the design as written (largest peak-to-peak ... ms <= 0.50 ms; spread of mean(d) - L ... ms <= 0.50 ms over 8 runs)`,
  or `DECISION: FALL BACK to the fallback design: ...`, or `DECISION: INCONCLUSIVE, repeat the affected runs (...)`;
- `DIAGNOSTIC: met (...)` or `DIAGNOSTIC: missed (...)`.

Exit code 0 KEEP, 1 FALL BACK, 3 INCONCLUSIVE, 2 bad input.

### The decision

- **Keep** when, in every run, d's peak-to-peak (ignoring the first second of the run's pulses) is at most 0.5 ms, and
  over all runs the spread of `mean(d) - L` (largest minus smallest) is at most 0.5 ms. Mean and RMS cover all of a
  run's pulses. The premise holds: the timestamps place a host time at the same instant on both jacks, up to a constant.
- **Fall back** otherwise: stamp commands on the render thread with the host time at `ProcessBlock` plus a fixed lead,
  without a frame lock or a timing tap.
- **Inconclusive**: any run with a problem (an unusable capture, a pulse frame that disagrees with the analysis, a short
  or late pulse, an invalid cycle, dropped records, missing cycle rows for either device, no completion summary).
  Nothing is decided from it: repeat those runs under new names, then report over all eight again.
- The **diagnostic** (RMS <= 25 us and peak-to-peak <= 50 us in every run) decides nothing. It says how tight the
  agreement is, for designs that need sample accuracy across devices.

## `--no-pulses`: inNow against the late anchors

Two questions about the HAL's "now" (`inNow`) and the IOProc's own wake: (a) how far the IOProc's entry wakes from the
smooth output line, a **standalone proxy** for the jitter of stamping with the host clock at `ProcessBlock` (this
tool's IOProc with no host application: it does not measure a DAW's scheduling, graph work or block splitting, and is
neither an upper nor a lower bound on a DAW's jitter); (b) whether `inNow`, which a frame lock uses as a cycle's start,
is shifted together with a device's late anchors, and whether the IOProc's wake follows it.

`timing_spike --no-pulses` writes zeros only (nothing scheduled, `--period-ms` ignored, `# run,pulses,0`) and logs per
cycle and device the output stamps plus `now_valid`, `now_host_time` (inNow's host time; 0 with `now_valid` 0 when
absent) and `entry_host_time` (`mach_absolute_time()` read first thing in the IOProc). The log ends with
`# end,A,records,N,dropped,M`, the same for B, and `# end,complete,1` when the run lasted `--seconds` (0 after Ctrl-C or
an error). No scope and no cables; about 30 minutes for two runs.

1. `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 48000 --buffer-a 256 --buffer-b 256 --seconds 900 --no-pulses --log ~/timing_spike_runs/innow-48k-1.log`
   Besides the usual lines it prints "--no-pulses: every buffer is zeros; --period-ms is ignored" and "--no-pulses:
   zeros only; running 900 s (Ctrl-C stops early)". Wait the full 900 s (Ctrl-C leaves the log marked not complete).
   900 s holds about 25 late anchor periods of a Clarett (one every 33 s on average).
2. Unplug and replug B's USB cable, repeat with `--log ~/timing_spike_runs/innow-48k-2.log`.
3. `python3 scripts/timing_spike/analyse.py timeline ~/timing_spike_runs/innow-48k-1.log ~/timing_spike_runs/innow-48k-2.log`
   prints per log and device an `INNOW A: entry jitter rms ... us, p-p ... us (standalone proxy); now residual rms ...;
   T_now ... us, T_q ... us; episodes N (Q qualified, S shifted, F of them followed); entry - now min ... us, negative
   in C cycles; end steps of inNow: ...` line, detail lines (residual percentiles outside and inside episodes; the lag
   of the now steps behind the output stamp's; end and onset steps; the largest step back anywhere; one line per late
   period; a "FrameLock risk" line per buffer size the largest end step exceeds), then the log's `INNOW OUTCOME` or
   `INNOW: NO EVIDENCE (...)`, and last a combined `INNOW OUTCOME: ...` line. Logs from the pulse runs have no inNow
   columns: `report` still reads them and `timeline` says `NO EVIDENCE (inNow not logged)`.

Exit status 0 for outcomes 1 and 2, 1 for outcome 3, 3 for NO EVIDENCE, 2 bad input.

### How the analysis works

- **Evidence first.** The footer says complete and each device has a well-formed `# end` line with `N` equal to its
  rows and `M` zero; each device has at least 95 % of the cycles `--seconds` implies (rate / buffer x seconds), zero
  dropped records and consecutive cycle numbers (sample-time breaks are listed, not failures); both devices have
  `now_valid` in at least 99 % of cycles. A log failing any prints `INNOW: NO EVIDENCE (<first failed check>)` and
  contributes nothing: repeat the run.
- **Episodes** come from the output stamps alone, against the smooth output line (segments split at sample-time breaks,
  a global line, 0.25 s medians, outliers beyond 25 us, a local line over the inliers within +-1 s refitted twice). An
  excursion is a run of cycles beyond 25 us; a late period (episode) is an excursion with a peak beyond 50 us. It
  qualifies with at least 80 % of its cycles (and at least 8) having a valid inNow. No qualifying episode on either
  device is `NO EVIDENCE (no late period with valid inNow)`.
- **Thresholds** come from the cycles outside the excursions (and 8 cycles around them): median and 6 x the scaled MAD of
  now's residual (floor 2 us) and of `entry - now` (floor 10 us). An episode is *shifted* when its median now residual
  leaves the outside median by more than T_now, and *followed* when its median `entry - now` stays within T_q of the
  outside median.
- **The headline entry jitter** covers every cycle with a smooth reference; the restricted outside set is used only for
  the thresholds and the outside/inside breakdowns.
- **The lag.** On a Clarett, inNow and the entry shift late one cycle after the output stamp and step back one cycle
  after it (lag +1). An episode's now and entry cycles are its output cycles moved by the device's lag: the commonest
  lag of the now steps beyond 50 us at the episodes' ends and onsets (0 when none stands out).
- **End and onset steps** are inNow's own steps: at an episode's end, the largest one-cycle step back of now's residual
  within -1..+2 cycles of the output stamp's own step back; at its onset, the largest step forward likewise; the same
  for the entry. A step is not measured when a cycle of that window has no valid inNow.
- **Outcomes**, in this precedence: 3 (now without entry) when any cycle with a valid inNow has `entry - now` below 0 or
  a shifted episode is not followed; 2 (now and entry together) when an episode is shifted and every shifted one is
  followed (a frame lock on raw inNow must absorb the late period's size); 1 (no shift) otherwise. Across logs the
  higher number counts; a log with no evidence contributes nothing. Never "SAFE". An end step above one buffer period
  prints as a FrameLock risk at that buffer size: at the run's own buffer and at 32, 64, 128, 256 and 512 frames at the
  log's rate.

## `--overrun-pct`: is inNow scheduled or actual?

`inNow` and the IOProc's own wake coincide unless an IOProc overruns its cycle, so the logs above cannot say whether
`inNow` is the cycle's **scheduled** start (on the HAL's grid) or the **actual** wake (late after an overrun). This mode
makes device A's IOProc overrun on purpose, rarely, and looks at the next cycle.

`timing_spike --no-pulses --overrun-pct p` (0 < p <= 300; `--overrun-every n`, default 400, at least 4): after a 5 s
warm-up, on every n-th cycle K with a valid inNow, A's IOProc does its normal work and then busy-waits (spinning on
`mach_absolute_time`) until host time `now_K + (1 + p/100) x P`, P the nominal buffer period (buffer / rate); the
deadline is capped at the IOProc's entry plus the same span. The log gets a last column `overrun` (1 on such a cycle,
else 0, always 0 for B), `# fact,A,overrun_pct|overrun_every|overrun_warmup_s|overrun_spin_ticks,...` and
`# summary,A,overruns,N`. `--b`, `--b-out` and `--buffer-b` may be left out (device A only; `timeline` then says NO
EVIDENCE for that log). An overrun is a dropout on A's outputs: keep monitors down. About 5 minutes, no scope.

1. `scripts/timing_spike/build/timing_spike --a Clarett --a-out 1 --b ES-8 --b-out 1 --rate 48000 --buffer-a 64 --buffer-b 256 --seconds 120 --no-pulses --overrun-pct 30 --log ~/timing_spike_runs/overrun-48k-b64.log`
   Besides the usual lines: "--overrun-pct 30: A's IOProc spins to inNow + 1.3 x the period on every 400-th cycle after
   a 5 s warm-up"; progress lines end with "overruns A n"; at the end "A: n overrun cycles". Device A only: drop
   `--b ES-8 --b-out 1 --buffer-b 256` (the first line then says "no B (device A only)").
2. The same at 256 frames, `--buffer-a 256` and `--log ~/timing_spike_runs/overrun-48k-b256.log`.
3. `python3 scripts/timing_spike/analyse.py overrun ~/timing_spike_runs/overrun-48k-b64.log`, then the same for the
   other log. It prints P, the spin target and the overrun count; how many overrun cycles were excluded (inside or within
   2 cycles of a late anchor episode, or with an invalid K, K+1 or K+2); one line per class with its count and medians;
   up to 10 SKIPPED or OTHER cycles; and last `INNOW IS: SCHEDULED (...)`, `ACTUAL (...)`, `SKIPS CYCLES (...)` or
   `MIXED/UNCLEAR (...)`. Exit 0 for the first three, 3 for MIXED/UNCLEAR or no evidence, 2 bad input.

Per overrun cycle K (with valid K+1 and K+2, none excluded), P the nominal period and p the fraction:

- **SKIPPED**: the sample time from K to K+1 is not exactly one buffer: the HAL dropped cycles. Checked first.
- **SCHEDULED**: `now_{K+1} - now_K` within 100 us of P (then `entry_{K+1} - now_{K+1}` is about p x P: the wake is late,
  inNow is not).
- **ACTUAL**: `now_{K+1}` within 100 us of `entry_{K+1}`, and `now_{K+1} - now_K` at least (1 + p) x P - 100 us.
- **OTHER**: anything else.

The verdict needs at least 10 classified cycles and one class holding at least 90 % of them (OTHER never wins);
otherwise `MIXED/UNCLEAR (counts)`. For a frame lock that takes a cycle's `inNow` as its window start:

- **SCHEDULED**: inNow stays on the grid, so a block that overruns past the next cycle's scheduled start sees that
  cycle's inNow already in the past and can be assigned to the wrong window: handle a block whose wake is later than
  the next cycle's scheduled start.
- **ACTUAL**: inNow is the late wake itself, so a late block's window starts where the block really starts; a frame
  lock on raw inNow stands.
- **SKIPS CYCLES**: the HAL drops the successor cycles instead; the frame lock sees a sample-time break, and where inNow
  lands says which of the two above applies after the break.
- **MIXED/UNCLEAR**: no answer; repeat with a longer `--seconds`.

## Files

- `timing_spike.mm`: the tool (CoreAudio and Foundation only). `--help` prints the options and touches no device.
  Options: `--a NAME|UID --a-out N --b NAME|UID --b-out N --rate HZ --buffer-a FRAMES --buffer-b FRAMES --seconds S --period-ms P --log PATH`,
  plus `--no-pulses`, `--overrun-pct`, `--overrun-every`. It sets rate and buffer first, then reads and validates each
  device's output streams, channels and format, and checks them again after the start, before T0.
- `spike_math.h`, `test_spike_math.cpp`: `frameAtHost` and `effectiveScalar`, and their no-device test (run by `build.sh`).
- `analyse.py`, `test_analyse.py`: the capture driver, the statistics, the decisions
  (`cd scripts/timing_spike && python3 -m unittest -q`).
- `build.sh`: compiles into `build/` (git-ignored).

### Log format

CSV with `#` lines first: `# fact,<A|B>,<key>,<value>` (name, uid, out_channel, rate, buffer, safety_offset, latency,
stream_latency, as the device reported them after the start) and `# run,<key>,<value>` (ticks_per_second, t0_host,
period_ticks, period_ms, pulse_frames, rate, seconds; floating-point values with 17 significant digits, host times as
integers); then one row per cycle and device:
`device,cycle,valid,sample_time,host_time,rate_scalar,scalar_valid,frames,started_k,started_frame,active_k,written,late`,
followed by `now_valid,now_host_time,entry_host_time` and a last column `overrun` (older logs without these columns
still parse). A cycle whose `inOutputTime` lacks a valid sample time or host time has `valid` 0, writes zeros and
schedules nothing. After the rows, a footer
`# summary,<A|B>,<cycles|rows|dropped|invalid_cycles|pulses_started|pulses_late|pulses_straddled>,<n>` and
`# summary,complete,1` (a log without it is inconclusive). The edges file is `edge_a_s,edge_b_s` per pulse in seconds,
`# bad,<reason>,...` lines for unusable captures, and a final
`# status,<complete|incomplete|failed|interrupted>,kept=N,bad=N,requested=N` line; a file without a `complete` status
is inconclusive. A hand-made CSV of the `edge_a_s,edge_b_s` shape replays the analysis with
`analyse.py report --replay LOG...`, which waives only the status line.
