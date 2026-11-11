"""M7 Task 15a: the phase-D timing case without a scope or a device (Gate D's two tiers, Decision 36).

Run: cd scripts/hil && python3 -m unittest -q test_hil_timing (pytest collects the same TestCase classes).
"""

import copy
import gzip
import json
import math
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # run as a file too

import hil_cases
import hil_host
import hil_measure as hm
import run

HERE = os.path.dirname(os.path.abspath(__file__))
SAMPLE = os.path.join(HERE, "fixtures", "timing-live-sample.json.gz")


def load_sample():
    with gzip.open(SAMPLE, "rt") as f:
        return json.load(f)


def live_obs(doc):
    return hm.timing_observation_live(doc["snapshots"], doc["offsetsMs"], start_ns=doc["goNs"], config=doc["config"])


def trimmed(doc):
    """The sample after Gate D's trim step: the device trim moves every edge by commonDelay - measured mean."""
    d = copy.deepcopy(doc)
    mean = sum(d["offsetsMs"]) / len(d["offsetsMs"])
    step = hm.device_trim_after_measurement(0.0, mean, d["snapshots"][-1]["bridge"]["commonDelayMs"])
    d["offsetsMs"] = [x + step for x in d["offsetsMs"]]
    d["config"]["deviceTrimMs"] = step
    return d


def bump(doc, k_from, path, delta):
    """Adds delta to a cumulative counter (a key path into the snapshot event) from snapshot k_from on."""
    for snap in doc["snapshots"][k_from:]:
        node = snap
        for key in path[:-1]:
            node = node[key]
        node[path[-1]] += delta


def scope_given(doc, **over):
    """The --timing-scope path's options for the same run: what the Device page would show at its start and end."""
    first = [s for s in doc["snapshots"] if s["t_ns"] <= doc["goNs"] + 1e9][-1]
    last = doc["snapshots"][-1]
    b0, b1, t0, t1 = first["bridge"], last["bridge"], first["timeline"], last["timeline"]
    g = {"commonDelayMs": b1["commonDelayMs"],
         "late": b1["late"] - b0["late"], "dropped": b1["dropped"] - b0["dropped"],
         "pushFailures": b1["pushFailures"] - b0["pushFailures"], "cuts": b1["cuts"] - b0["cuts"],
         "cutFenced": b1["cutFenced"] - b0["cutFenced"],
         "locks": (t0["locks"], t1["locks"]), "losses": (t0["losses"], t1["losses"]),
         "lossesBy": tuple(t1["lossesBy"][r] - t0["lossesBy"][r] for r in hm.LOSS_REASONS),
         "liveBreaks": (t0["liveBreaks"], t1["liveBreaks"]), "liveGeneration": (t0["liveGeneration"], t1["liveGeneration"]),
         "maxBlocksPerCycle": t1["maxBlocksPerCycle"], "lockedAtEnd": (not t1["held"]) and t1["locks"] >= 1,
         "durationS": (last["t_ns"] - first["t_ns"]) / 1e9, "liveBuffer": doc["config"]["liveBuffer"],
         "filter": None}
    g.update(over)
    return g


def verdicts(res):
    return res["ship"]["verdict"], res["diagnostic"]["verdict"]


def has(res, tier, text):
    return any(text in r for r in res[tier]["reasons"])


class SampleReplay(unittest.TestCase):
    def test_sample_stats_and_the_untrimmed_residual(self):
        res = hm.evaluate_timing(live_obs(load_sample()))
        self.assertAlmostEqual(res["stats"]["meanMs"], 1.30, places=9)
        self.assertAlmostEqual(res["stats"]["rmsMs"], 0.010, places=9)
        self.assertAlmostEqual(res["stats"]["p2pMs"], 0.020, places=9)
        self.assertEqual(res["stats"]["n"], 200)
        self.assertAlmostEqual(res["residualMs"], 0.30, places=9)
        # Diagnostic jitter met; |offset - commonDelay| 0.30 ms fails both tiers until the trim.
        self.assertFalse(has(res, "diagnostic", "jitter"))
        self.assertEqual(verdicts(res), ("fail", "fail"))
        self.assertTrue(has(res, "ship", "residual +0.30 ms"))
        self.assertTrue(has(res, "diagnostic", "residual +0.30 ms"))
        self.assertEqual(len(res["ship"]["reasons"]), 1)

    def test_after_the_trim_both_tiers_pass(self):
        doc = trimmed(load_sample())
        self.assertAlmostEqual(doc["config"]["deviceTrimMs"], -0.30, places=9)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("pass", "pass"), res)
        self.assertAlmostEqual(res["residualMs"], 0.0, places=9)
        self.assertEqual(res["counters"]["maxBlocksPerCycle"], 1)
        self.assertEqual(res["genuineBreaks"], 0)

    def test_04_ms_peak_to_peak_passes_ship_and_misses_diagnostic(self):
        doc = trimmed(load_sample())
        doc["offsetsMs"] = [1.0 + (0.2 if i % 2 else -0.2) for i in range(200)]
        res = hm.evaluate_timing(live_obs(doc))
        self.assertAlmostEqual(res["stats"]["p2pMs"], 0.4, places=9)
        self.assertEqual(verdicts(res), ("pass", "fail"))
        self.assertTrue(has(res, "diagnostic", "jitter"))

    def test_jitter_beyond_half_a_millisecond_fails_ship(self):
        doc = trimmed(load_sample())
        doc["offsetsMs"] = [1.0 + (0.26 if i % 2 else -0.26) for i in range(200)]
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(res["ship"]["verdict"], "fail")
        self.assertTrue(has(res, "ship", "jitter 0.520 ms peak-to-peak"))

    def test_a_loss_and_relock_after_the_warm_up_fails_both_tiers_although_no_snapshot_is_held(self):
        doc = trimmed(load_sample())
        bump(doc, 60, ("timeline", "losses"), 1)
        bump(doc, 60, ("timeline", "locks"), 1)
        bump(doc, 60, ("timeline", "lossesBy", "dropout"), 1)
        self.assertFalse(any(s["timeline"]["held"] for s in doc["snapshots"][1:]))
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("fail", "fail"))
        self.assertTrue(has(res, "ship", "relocked"))
        self.assertTrue(has(res, "diagnostic", "relocked"))
        self.assertEqual(res["losses"][0]["reasons"], {"dropout": 1})
        self.assertEqual(res["losses"][0]["corroborated"], 0)

    def test_a_loss_inside_the_warm_up_is_the_baseline(self):
        doc = trimmed(load_sample())
        bump(doc, 1, ("timeline", "losses"), 1)   # moved by the first second's snapshot: the baseline
        bump(doc, 1, ("timeline", "locks"), 1)
        self.assertEqual(verdicts(hm.evaluate_timing(live_obs(doc))), ("pass", "pass"))

    def test_the_scope_path_on_the_same_edges_gives_the_same_verdicts(self):
        base = load_sample()
        variants = [base, trimmed(base)]
        wide = trimmed(base)
        wide["offsetsMs"] = [1.0 + (0.2 if i % 2 else -0.2) for i in range(200)]
        variants.append(wide)
        relock = trimmed(base)
        bump(relock, 60, ("timeline", "losses"), 1)
        bump(relock, 60, ("timeline", "locks"), 1)
        bump(relock, 60, ("timeline", "lossesBy", "dropout"), 1)
        variants.append(relock)
        for doc in variants:
            live = hm.evaluate_timing(live_obs(doc))
            scope = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc)))
            self.assertEqual(verdicts(live), verdicts(scope))
            self.assertEqual(live["stats"], scope["stats"])
        self.assertTrue(has(scope, "ship", "relocked"))


class Counters(unittest.TestCase):
    """Every counter the ship tier requires at 0 fails both tiers on any increment, on both paths (Codex item 95, v9.12)."""

    def run_both(self, mutate, **scope_over):
        doc = trimmed(load_sample())
        mutate(doc)
        live = hm.evaluate_timing(live_obs(doc))
        scope = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc, **scope_over)))
        return live, scope

    def test_push_failures_fail_both_tiers_on_both_paths(self):
        for res in self.run_both(lambda d: bump(d, 30, ("bridge", "pushFailures"), 1)):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "push failures: 1"))
            self.assertTrue(has(res, "diagnostic", "push failures: 1"))
            self.assertEqual(res["counters"]["pushFailures"], 1)

    def test_a_scope_run_without_push_failures_is_incomplete_never_a_pass(self):
        doc = trimmed(load_sample())
        res = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc, pushFailures=None)))
        self.assertEqual(verdicts(res), ("incomplete", "incomplete"))
        self.assertIn("incomplete: pushFailures not given", res["ship"]["reasons"])
        self.assertIsNone(res["counters"]["pushFailures"])
        for name in ("cuts", "cutFenced", "late", "dropped", "commonDelayMs", "lockedAtEnd", "lossesBy"):
            r = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc, **{name: None})))
            self.assertEqual(r["ship"]["verdict"], "incomplete", name)
            self.assertIn("incomplete: %s not given" % name, r["ship"]["reasons"])

    def test_a_snapshot_without_the_cut_counters_is_incomplete(self):
        doc = trimmed(load_sample())
        for s in doc["snapshots"]:
            del s["bridge"]["cuts"]
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(res["ship"]["verdict"], "incomplete")
        self.assertIn("incomplete: cuts not given", res["ship"]["reasons"])

    def test_a_cut_with_nothing_dropped_fails_both_tiers(self):
        for res in self.run_both(lambda d: bump(d, 40, ("bridge", "cuts"), 1)):
            self.assertEqual(res["counters"]["dropped"], 0)
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "cuts: 1"))
            self.assertFalse(has(res, "ship", "dropped"))

    def test_dropped_and_a_cut_fail_on_both_counts(self):
        def m(d):
            bump(d, 40, ("bridge", "cuts"), 1)
            bump(d, 40, ("bridge", "dropped"), 3)
        for res in self.run_both(m):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "dropped: 3"))
            self.assertTrue(has(res, "ship", "cuts: 1"))

    def test_cut_fenced_alone_fails(self):
        for res in self.run_both(lambda d: bump(d, 40, ("bridge", "cutFenced"), 2)):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "cutFenced: 2"))
            self.assertFalse(has(res, "ship", "cuts: "))

    def test_late_fails_both_tiers(self):
        for res in self.run_both(lambda d: bump(d, 40, ("bridge", "late"), 2)):
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertTrue(has(res, "ship", "late: 2"))

    def test_a_late_increment_beside_live_outliers_is_noted_for_examination(self):
        doc = trimmed(load_sample())
        bump(doc, 51, ("bridge", "late"), 1)   # the interval ending at snapshot 51 moved liveOutliers (51 = 3 x 17)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertTrue(any("late" in n and "liveOutliers" in n for n in res["notes"]), res["notes"])

    def test_counters_before_the_warm_up_ends_are_the_baseline(self):
        doc = trimmed(load_sample())
        bump(doc, 0, ("bridge", "pushFailures"), 4)   # since the engine started: the baseline holds them
        self.assertEqual(verdicts(hm.evaluate_timing(live_obs(doc))), ("pass", "pass"))


class Losses(unittest.TestCase):
    """Gate D's ship rule for genuine breaks of Live's device (v9.7, v9.12: previous, same or following interval)."""

    def loss(self, doc, k, reason="dropout"):
        bump(doc, k, ("timeline", "losses"), 1)
        bump(doc, k, ("timeline", "locks"), 1)
        bump(doc, k, ("timeline", "lossesBy", reason), 1)

    def test_a_dropout_corroborated_in_the_same_interval_passes(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        bump(doc, 60, ("timeline", "liveBreaks"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(res["genuineBreaks"], 1)
        self.assertEqual(res["losses"][0]["by"], ["liveBreaks (same interval)"])
        self.assertAlmostEqual(res["breakRatePerMin"], 0.5, places=9)   # 1 in 120 s
        self.assertEqual(res["clarettRatePerMin"], 0.059)

    def test_a_dropout_corroborated_only_in_the_following_interval_passes(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        bump(doc, 61, ("timeline", "liveBreaks"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(res["losses"][0]["by"], ["liveBreaks (following interval)"])

    def test_a_stale_loss_corroborated_in_the_previous_interval_passes(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60, "stale")
        bump(doc, 59, ("timeline", "liveBreaks"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertEqual(res["losses"][0]["reasons"], {"stale": 1})

    def test_a_break_two_intervals_away_does_not_corroborate(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        bump(doc, 62, ("timeline", "liveBreaks"), 1)
        self.assertTrue(has(hm.evaluate_timing(live_obs(doc)), "ship", "relocked"))

    def test_a_dropout_with_only_a_filter_reanchor_fails(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        bump(doc, 60, ("timeline", "filter", "liveReanchors"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("fail", "fail"))
        self.assertTrue(has(res, "ship", "relocked"))
        self.assertTrue(any("liveReanchors" in n for n in res["notes"]))

    def test_timestamp_gaps_never_corroborate(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        bump(doc, 60, ("timeline", "liveGaps"), 3)
        self.assertTrue(has(hm.evaluate_timing(live_obs(doc)), "ship", "relocked"))

    def test_corroboration_is_needed_at_least_as_often_as_the_losses(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        self.loss(doc, 60)
        bump(doc, 60, ("timeline", "liveBreaks"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertTrue(has(res, "ship", "relocked: 1"))
        self.assertEqual(res["genuineBreaks"], 1)

    def test_one_break_corroborates_one_loss_only(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        self.loss(doc, 61)
        bump(doc, 60, ("timeline", "liveBreaks"), 1)   # in reach of both losses, but a single break
        self.assertTrue(has(hm.evaluate_timing(live_obs(doc)), "ship", "relocked: 1"))

    def test_a_rewind_or_a_mismatch_fails_even_when_corroborated(self):
        for reason in ("rewind", "mismatch"):
            doc = trimmed(load_sample())
            self.loss(doc, 60, reason)
            bump(doc, 60, ("timeline", "liveBreaks"), 1)
            res = hm.evaluate_timing(live_obs(doc))
            self.assertEqual(verdicts(res), ("fail", "fail"), reason)
            self.assertTrue(has(res, "ship", "%s: 1" % reason))

    def test_a_tap_restart_in_a_steady_run_fails(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60, "newTimeline")
        bump(doc, 60, ("timeline", "liveGeneration"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(res["genuineBreaks"], 1)   # the generation corroborates the loss ...
        self.assertTrue(has(res, "ship", "liveGeneration changed"))   # ... but a tap restart is a finding by itself
        self.assertEqual(res["ship"]["verdict"], "fail")

    def test_a_run_not_locked_at_its_end_fails(self):
        doc = trimmed(load_sample())
        doc["snapshots"][-1]["timeline"]["held"] = True
        doc["snapshots"][-1]["timeline"]["reason"] = "stale"
        res = hm.evaluate_timing(live_obs(doc))
        self.assertTrue(has(res, "ship", "not locked at the end"))
        self.assertTrue(has(res, "diagnostic", "not locked at the end"))

    def test_held_in_more_than_one_percent_of_the_snapshots_after_the_first_lock_fails(self):
        doc = trimmed(load_sample())
        doc["snapshots"][50]["timeline"]["held"] = True   # 1 of 120: under 1 %
        self.assertFalse(has(hm.evaluate_timing(live_obs(doc)), "ship", "held in"))
        doc["snapshots"][51]["timeline"]["held"] = True   # 2 of 120: 1.7 %
        res = hm.evaluate_timing(live_obs(doc))
        self.assertTrue(has(res, "ship", "held in 1.7% of the snapshots"))

    def test_a_count_at_the_review_threshold_passes_with_the_review_flag(self):
        doc = trimmed(load_sample())
        # A 15-minute run at Live buffer 256: the Clarett's 0.059 per minute gives a mean of 0.885; the threshold is 5.
        for k, snap in enumerate(doc["snapshots"]):
            snap["t_ns"] = doc["goNs"] + int(k * 7.5e9) if k else doc["goNs"]
        doc["snapshots"][1]["t_ns"] = doc["goNs"] + int(0.5e9)
        for k in (20, 40, 60, 80, 100):
            self.loss(doc, k)
            bump(doc, k, ("timeline", "liveBreaks"), 1)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(res["reviewThreshold"], 5)
        self.assertEqual(res["genuineBreaks"], 5)
        self.assertTrue(res["reviewFlag"])
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])
        self.assertTrue(any("review" in n for n in res["notes"]))
        for k in (100,):   # one fewer: below the threshold, no flag
            bump(doc, k, ("timeline", "losses"), -1)
            bump(doc, k, ("timeline", "locks"), -1)
            bump(doc, k, ("timeline", "lossesBy", "dropout"), -1)
            bump(doc, k, ("timeline", "liveBreaks"), -1)
        self.assertFalse(hm.evaluate_timing(live_obs(doc))["reviewFlag"])

    def test_a_deliberate_operation_excuses_the_loss_it_causes(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        obs = live_obs(doc)
        obs["operations"] = [{"t_s": 59.5, "what": "freeze"}]
        res = hm.evaluate_timing(obs)
        self.assertFalse(has(res, "ship", "relocked"), res["ship"]["reasons"])
        self.assertEqual(res["losses"][0]["by"], ["operation: freeze"])
        self.assertEqual(res["genuineBreaks"], 0)

    def test_the_scope_path_corroborates_over_the_whole_run(self):
        doc = trimmed(load_sample())
        self.loss(doc, 60)
        ok = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc, liveBreaks=(0, 1))))
        self.assertEqual(verdicts(ok), ("pass", "pass"), ok["ship"]["reasons"])
        bad = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc)))
        self.assertTrue(has(bad, "ship", "relocked"))


class Numbers(unittest.TestCase):
    def test_the_trim_function_on_test_alignment_cpp_s_procedure_vectors(self):
        self.assertAlmostEqual(hm.device_trim_after_measurement(0.0, 9.13, 8.83), -0.30, places=9)
        common = 8.83
        for u in (0.30, -0.25, 1.7):
            measure = lambda trim: common + trim + u   # noqa: E731
            t = hm.device_trim_after_measurement(0.0, measure(0.0), common)
            self.assertAlmostEqual(t, -u, places=9)
            self.assertAlmostEqual(measure(t), common, places=9)   # converges in one step
            self.assertAlmostEqual(hm.device_trim_after_measurement(0.4, measure(0.4), common), -u, places=9)
        self.assertEqual(hm.device_trim_after_measurement(0.0, 200.0, 8.83), -50.0)
        self.assertEqual(hm.device_trim_after_measurement(0.2, float("nan"), 8.83), 0.2)

    # Gate D's four configurations (ES-8 64 and 256 frames at 48 and 44.1 kHz, the host's buffer 256), commonDelay from
    # engine/src/alignment.cpp with test_alignment.cpp's latencies (Decision 33's table, computed at fa3bbd5). The plan's
    # Task 15a text (Codex item 84) still names 8.83, 20.83, 9.21 and 21.92 ms, from before v9.5/v9.12: the code's values
    # are used here; the rule (residuals, never raw offsets, compared across runs) is the same.
    GATE_D = ((64, 48000, 6.000), (256, 48000, 16.833), (64, 44100, 6.310), (256, 44100, 18.322))

    def gate_d_runs(self, residual_of=lambda i: 0.0):
        out = []
        for i, (_, _, cd) in enumerate(self.GATE_D):
            doc = trimmed(load_sample())
            for s in doc["snapshots"]:
                s["bridge"]["commonDelayMs"] = cd
            doc["offsetsMs"] = [cd + residual_of(i) + (0.01 if j % 2 else -0.01) for j in range(200)]
            out.append(hm.evaluate_timing(live_obs(doc)))
        return out

    def test_four_configurations_with_different_common_delays_and_zero_residual_pass_ship(self):
        runs = self.gate_d_runs()
        for r in runs:
            self.assertEqual(r["ship"]["verdict"], "pass")
        total = hm.evaluate_timing_runs(runs)
        self.assertEqual(total["ship"]["verdict"], "pass", total["ship"]["reasons"])
        self.assertAlmostEqual(total["residualSpreadMs"], 0.0, places=9)

    def test_one_run_s_residual_at_0_30_ms_fails_on_the_residual_spread(self):
        total = hm.evaluate_timing_runs(self.gate_d_runs(lambda i: 0.30 if i == 2 else 0.0))
        self.assertEqual(total["ship"]["verdict"], "fail")
        self.assertIn("residuals differ by 0.30 ms (more than 0.2 ms)", total["ship"]["reasons"])

    def test_residuals_within_0_2_ms_agree_although_raw_offsets_differ_by_12_ms(self):
        total = hm.evaluate_timing_runs(self.gate_d_runs(lambda i: 0.15 if i == 1 else -0.0))
        self.assertEqual(total["ship"]["verdict"], "pass", total["ship"]["reasons"])

    def test_the_poisson_review_threshold(self):
        self.assertEqual(hm.poisson_review_threshold(0.15 * 15), 7)    # 15 minutes at 64 frames
        self.assertEqual(hm.poisson_review_threshold(0.059 * 15), 5)   # 15 minutes at 256
        self.assertEqual(hm.clarett_break_rate(64), 0.15)
        self.assertEqual(hm.clarett_break_rate(128), 0.059)
        self.assertEqual(hm.clarett_break_rate(256), 0.059)
        lam = 2.25
        tail = lambda n: 1 - sum(math.exp(-lam) * lam ** k / math.factorial(k) for k in range(n))   # noqa: E731
        self.assertLess(tail(7), 0.01)
        self.assertGreaterEqual(tail(6), 0.01)

    def test_the_review_flag_over_the_runs_total_time(self):
        runs = self.gate_d_runs()
        for r in runs:   # four 2-minute runs at 256: a mean of 0.47 over 8 minutes, threshold 4
            r["genuineBreaks"] = 1
        total = hm.evaluate_timing_runs(runs)
        self.assertEqual(total["reviewThreshold"], hm.poisson_review_threshold(0.059 * 8.0))
        self.assertEqual(total["genuineBreaks"], 4)
        self.assertTrue(total["reviewFlag"])
        self.assertEqual(total["ship"]["verdict"], "pass")

    def test_the_late_anchor_margin_net_of_trims(self):
        # Decision 60 residual (2): max(B/F, 2.5 ms) plus the negative trims.
        self.assertAlmostEqual(hm.late_anchor_margin_ms(64, 48000, -0.5, 0.0), 2.0, places=9)
        self.assertAlmostEqual(hm.late_anchor_margin_ms(64, 48000, 0.4, 0.0), 2.5, places=9)   # a positive trim adds nothing
        self.assertAlmostEqual(hm.late_anchor_margin_ms(256, 48000, -0.3, -0.2), 256 / 48.0 - 0.5, places=9)
        doc = trimmed(load_sample())
        res = hm.evaluate_timing(live_obs(doc))
        self.assertAlmostEqual(res["lateAnchorMarginMs"], 256 / 48.0 - 0.30, places=9)
        self.assertTrue(any("net of trims" in n for n in res["notes"]), res["notes"])

    def test_max_blocks_per_cycle_is_recorded_and_more_than_two_is_noted(self):
        doc = trimmed(load_sample())
        doc["snapshots"][-1]["timeline"]["maxBlocksPerCycle"] = 3
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(res["counters"]["maxBlocksPerCycle"], 3)
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertTrue(any("maxBlocksPerCycle 3" in n for n in res["notes"]))

    def test_filter_counters_are_recorded_and_never_enter_a_verdict(self):
        doc = trimmed(load_sample())
        bump(doc, 30, ("timeline", "filter", "deviceReanchors"), 1)
        bump(doc, 30, ("timeline", "filter", "tapEarlyStarts"), 2)
        res = hm.evaluate_timing(live_obs(doc))
        self.assertEqual(verdicts(res), ("pass", "pass"))
        self.assertEqual(res["filter"]["liveOutliers"], 7 - 0)   # 120 // 17 - 1 // 17
        self.assertEqual(res["filter"]["deviceReanchors"], 1)
        self.assertEqual(res["filter"]["tapEarlyStarts"], 2)
        self.assertTrue(any("deviceReanchors" in n for n in res["notes"]))
        self.assertTrue(any("tapEarlyStarts" in n for n in res["notes"]))
        scope = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc)))
        self.assertEqual(scope["filter"], "not given")
        self.assertEqual(scope["ship"]["verdict"], "pass")
        given = hm.evaluate_timing(hm.timing_observation_scope(doc["offsetsMs"], scope_given(doc, filter=(0, 7, 1, 0))))
        self.assertEqual(given["filter"]["liveOutliers"], 7)

    def test_no_live_outliers_is_noted(self):
        doc = trimmed(load_sample())
        for s in doc["snapshots"]:
            s["timeline"]["filter"]["liveOutliers"] = 0
        res = hm.evaluate_timing(live_obs(doc))
        self.assertTrue(any("no liveOutliers" in n for n in res["notes"]))

    def test_no_edges_is_incomplete(self):
        doc = trimmed(load_sample())
        doc["offsetsMs"] = []
        self.assertEqual(hm.evaluate_timing(live_obs(doc))["ship"]["verdict"], "incomplete")


def pulse_wave(t0, t1, n, highs, level=5.0):
    """A waveform dict: 0 V with pulses [(start, width)] at `level`, linear one-sample edges."""
    dt = (t1 - t0) / (n - 1)
    times = [t0 + i * dt for i in range(n)]
    volts = [level if any(s <= t < s + w for s, w in highs) else 0.0 for t in times]
    return {"times_s": times, "voltages_v": volts}


class ClickVsEdge(unittest.TestCase):
    def test_per_edge_offsets(self):
        ch1 = pulse_wave(-0.002, 0.022, 6000, [(0.0, 0.001)], level=2.0)
        ch2 = pulse_wave(-0.002, 0.022, 6000, [(0.00683, 0.005)])
        offs = hm.click_vs_edge(ch1, ch2)
        self.assertEqual(len(offs), 1)
        self.assertAlmostEqual(offs[0], 0.00683, delta=6e-6)   # within the steps' sample quantisation (4 us samples)

    def test_each_click_pairs_with_its_nearest_edge(self):
        ch1 = pulse_wave(0.0, 1.2, 60000, [(0.1, 0.001), (0.6, 0.001)], level=2.0)
        ch2 = pulse_wave(0.0, 1.2, 60000, [(0.11, 0.005), (0.609, 0.005)])
        offs = hm.click_vs_edge(ch1, ch2)
        self.assertEqual(len(offs), 2)
        self.assertAlmostEqual(offs[0], 0.010, delta=3e-5)
        self.assertAlmostEqual(offs[1], 0.009, delta=3e-5)

    def test_a_click_without_an_edge_in_reach_gives_nothing(self):
        ch1 = pulse_wave(0.0, 0.5, 6000, [(0.1, 0.001)], level=2.0)
        ch2 = pulse_wave(0.0, 0.5, 6000, [(0.4, 0.005)])
        self.assertEqual(hm.click_vs_edge(ch1, ch2), [])
        self.assertEqual(hm.click_vs_edge(ch1, pulse_wave(0.0, 0.5, 6000, [])), [])

    def test_a_timebase_that_holds_the_click_and_its_edge(self):
        tb, pos = hm.timing_timebase(6.0)
        self.assertGreaterEqual(hm.DIVS_H * tb - tb, 6.0e-3 + 3e-3)
        self.assertEqual(tb, 0.001)
        self.assertEqual(hm.timing_timebase(18.322)[0], 0.002)
        self.assertEqual(hm.timing_timebase(40.0)[0], 0.005)
        self.assertAlmostEqual(pos, (hm.DIVS_H / 2.0 - 1) * tb, places=12)


class Case(unittest.TestCase):
    def test_the_timing_case(self):
        c = hil_cases.timing_live_case(-0.3)
        self.assertEqual(c["name"], "timing-live")
        self.assertEqual(c["envelope"]["role"], "clock")
        self.assertEqual(c["envelope"]["clock"]["clockPort"], "es8.out1")
        self.assertEqual(c["params"], {"0": 0, "1": 5})   # Clock: Rate index 0 = 1/4, 5 ms pulses
        self.assertEqual(c["transport"], {"playing": True, "tempo": 120, "ppq": 0})
        self.assertEqual(c["timeline"], [])
        self.assertEqual(c["config_file"], hil_cases.TOPOLOGY_A)
        self.assertEqual(c["config"], {"deviceTrimMs": {"dev1": -0.3}})

    def test_its_config_is_topology_a_with_the_trim_and_no_v2_device_keys(self):
        owner = {"version": 2, "deviceName": "Clarett", "es8OutDeviceChannels": [11, 12, 13, 14, 15, 16, 17, 18],
                 "es5Enabled": True, "trimMs": 0.4}
        with tempfile.TemporaryDirectory() as d:
            cfg = hil_host.seed_config(hil_cases.timing_live_case(-0.3), d, owner=owner, repo=hil_cases.REPO)
            with open(os.path.join(d, "config", "config.json")) as f:
                written = json.load(f)
        self.assertEqual(written, cfg)
        self.assertEqual(cfg["version"], 3)
        self.assertEqual(cfg["deviceTrimMs"], {"dev1": -0.3})
        self.assertEqual(cfg["trimMs"], 0.0)
        self.assertEqual(cfg["liveDevice"]["name"], "Clarett 8Pre")
        for v2 in ("deviceName", "es8OutDeviceChannels", "es5Enabled"):
            self.assertNotIn(v2, cfg)
        self.assertEqual([m["id"] for m in cfg["modules"]], ["es8", "es3", "es5"])


class Cli(unittest.TestCase):
    def test_timing_live_options(self):
        a = run.parse_args(["--timing-live", "--buffers", "64,256", "--rates", "44100,48000", "--device-trim-ms", "-0.3"])
        self.assertTrue(a.timing_live)
        self.assertEqual(run.timing_configurations(a), [(64, 44100.0), (64, 48000.0), (256, 44100.0), (256, 48000.0)])
        m = run.parse_args(["--timing-live", "--measure-trim"])
        self.assertEqual(run.timing_configurations(m), [(256, 48000.0)])

    def test_timing_scope_options(self):
        a = run.parse_args(["--timing-scope", "--common-delay-ms", "8.83", "--edges", "50", "--late", "0", "--dropped", "0",
                            "--push-failures", "0", "--cuts", "0", "--cut-fenced", "0", "--locks", "1,1", "--losses", "0,0",
                            "--losses-by", "0,0,0,0,0,0", "--live-breaks", "4,4", "--live-generation", "2,2",
                            "--max-blocks", "2", "--locked-at-end", "yes", "--filter-counters", "0,3,0,0"])
        g = run.scope_counters(a)
        self.assertEqual(g["locks"], (1, 1))
        self.assertEqual(g["lossesBy"], (0, 0, 0, 0, 0, 0))
        self.assertTrue(g["lockedAtEnd"])
        self.assertEqual(g["filter"], (0, 3, 0, 0))
        self.assertEqual(g["commonDelayMs"], 8.83)
        b = run.parse_args(["--timing-scope"])
        g = run.scope_counters(b)
        self.assertIsNone(g["pushFailures"])
        self.assertIsNone(g["lockedAtEnd"])

    def test_the_two_timing_modes_exclude_each_other_and_the_suites(self):
        for argv in (["--timing-live", "--timing-scope"], ["--timing-live", "--case", "pitch"], ["--timing-scope", "--ch2"],
                     ["--measure-trim"], ["--locks", "1,1"], ["--timing-scope", "--locks", "1"]):
            with self.assertRaises(SystemExit, msg=argv):
                with open(os.devnull, "w") as devnull:
                    old, sys.stderr = sys.stderr, devnull
                    try:
                        run.parse_args(argv)
                    finally:
                        sys.stderr = old


class SuitesStaySilent(unittest.TestCase):
    def test_the_suites_run_rb_hil_without_a_click(self):
        import test_hil_run as thr
        owner = dict(thr.OWNER_LIKE)
        case = hil_cases.all_cases(False, owner)[0]
        log = []
        scope = thr.FakeScope(log, {"zero": 0.0, "plus5": 5.02, "minus5": -4.98})
        host = thr.FakeHost(log, thr.script_for(case), scope)
        seen = []
        orig = host.start
        host.start = lambda path, env, args=(), case_dir=None: (seen.append(list(args)), orig(path, env, args, case_dir))
        saved = hil_host.read_owner_config
        hil_host.read_owner_config = lambda path=None: dict(owner)
        try:
            with tempfile.TemporaryDirectory() as d:
                run.CaseRunner(scope, lambda: host, thr.args(), d).run(case)
        finally:
            hil_host.read_owner_config = saved
        self.assertEqual(seen[0][-2:], ["--click-out", "0"])


class FakeTimingScope:
    """A scope whose every capture holds one click and its edge `offset_ms` later (CH1 click, CH2 clock edge)."""

    def __init__(self, offsets_ms):
        self.offsets = list(offsets_ms)
        self.k = 0
        self.calls = []

    def channel(self, ch, s, o):
        self.calls.append(("channel", ch, s, o))

    def hide(self, ch):
        self.calls.append(("hide", ch))

    def arm(self, timebase, position, source, slope, level, free_running=False, points=None):
        self.calls.append(("arm", timebase, position, source, slope, level, free_running, points))
        return {"state": "armed", "why": None}

    def wait_stop(self, timeout):
        return True

    def waveform(self, ch, timebase=None, points=None):
        off = self.offsets[self.k % len(self.offsets)] / 1000.0
        if ch == 2:
            self.k += 1
        t0 = -timebase
        if ch == 1:
            return dict(pulse_wave(t0, t0 + hm.DIVS_H * timebase, points, [(0.0, 0.001)], level=2.0), invalid=None)
        return dict(pulse_wave(t0, t0 + hm.DIVS_H * timebase, points, [(off, 0.005)]), invalid=None)


class FakeTimingHost:
    """rb_hil --hardware on the timing case: ready, then snapshot events once per (fake) second, done after stop."""

    def __init__(self, doc):
        self.doc = doc
        self.started = None
        self.events = []
        self.sent = []
        self.k = 0
        self.stopped = False

    def start(self, path, env, args=(), case_dir=None):
        self.started = list(args)
        snap = self.doc["snapshots"]
        self.queue = [{"ev": "hello", "t_ns": 1, "liveDevice": "Clarett 8Pre", "clickOut": 1},
                      {"ev": "ready", "t_ns": snap[0]["t_ns"], "generation": 3, "sampleRate": 48000.0, "bufferFrames": 256,
                       "renderOrder": "unknown", "foreign": True, "commonDelayMs": 1.0, "liveBlocksHeld": 14}]

    def next_event(self, timeout):
        if self.queue:
            ev = self.queue.pop(0)
            self.events.append(ev)
            return ev
        if self.stopped:
            raise hil_host.HostExited()
        if self.k < len(self.doc["snapshots"]):
            ev = self.doc["snapshots"][self.k]
            self.k += 1
            self.events.append(ev)
            return ev
        return None

    def go(self):
        self.sent.append("go")

    def stop(self):
        self.sent.append("stop")
        self.stopped = True
        self.queue.append({"ev": "done", "t_ns": 0, "blocks": 1})

    def finish(self, timeout=30.0):
        return 0


class Runners(unittest.TestCase):
    def test_the_scope_capture_loop_feeds_the_evaluator(self):
        doc = trimmed(load_sample())
        scope = FakeTimingScope(doc["offsetsMs"][:20])
        offs, invalid = run.capture_edges(scope, 20, common_delay_ms=1.0, sleep=lambda s: None)
        self.assertEqual(invalid, [])
        self.assertEqual(len(offs), 20)
        for got, want in zip(offs, doc["offsetsMs"][:20]):
            self.assertAlmostEqual(got, want, delta=0.005)
        arm = [c for c in scope.calls if c[0] == "arm"][0]
        self.assertEqual(arm[3:7], ("CHAN1", "POS", hm.CLICK_LEVEL, True))   # free running: the click never stops
        self.assertEqual(arm[7], hm.ES5_POINTS_DUAL)

    def test_timing_scope_from_saved_edges_without_a_scope(self):
        doc = trimmed(load_sample())
        with tempfile.TemporaryDirectory() as d:
            saved = os.path.join(d, "edges.json")
            with open(saved, "w") as f:
                json.dump({"offsetsMs": doc["offsetsMs"], "durationS": 120.0}, f)
            out = os.path.join(d, "out")
            argv = ["--timing-scope", "--edges-from", saved, "--out", out, "--common-delay-ms", "1.0", "--late", "0",
                    "--dropped", "0", "--push-failures", "1", "--cuts", "0", "--cut-fenced", "0", "--locks", "1,1",
                    "--losses", "0,0", "--losses-by", "0,0,0,0,0,0", "--live-breaks", "0,0", "--live-generation", "1,1",
                    "--max-blocks", "1", "--locked-at-end", "yes", "--live-buffer", "256"]
            with open(os.devnull, "w") as devnull:
                old, sys.stdout = sys.stdout, devnull
                try:
                    code = run.main(argv)
                finally:
                    sys.stdout = old
            self.assertEqual(code, run.EXIT_FAIL)
            with open(os.path.join(out, "timing-report.json")) as f:
                rep = json.load(f)
            self.assertEqual(rep["mode"], "timing-scope")
            res = rep["runs"][0]
            self.assertEqual(verdicts(res), ("fail", "fail"))
            self.assertIn("push failures: 1", res["ship"]["reasons"])
            self.assertEqual(res["counters"]["pushFailures"], 1)   # every counter recorded beside the figures
            self.assertTrue(os.path.exists(os.path.join(out, "timing-report.md")))

    def test_the_live_run_collects_snapshots_and_edges_and_evaluates(self):
        doc = trimmed(load_sample())
        host = FakeTimingHost(doc)
        scope = FakeTimingScope(doc["offsetsMs"][:30])
        args = run.parse_args(["--timing-live", "--edges", "30", "--device-trim-ms", "-0.3"])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, scope, lambda: host, d, 256, 48000.0, -0.3, sleep=lambda s: None,
                                      log=lambda *a: None)
        self.assertIn("--click-out", host.started)
        i = host.started.index("--engine-buffer")
        self.assertEqual(host.started[i:i + 2], ["--engine-buffer", "256"])
        self.assertEqual(host.started[host.started.index("--device-rate") + 1], "48000")
        self.assertEqual(host.started[host.started.index("--live-buffer") + 1], "256")
        self.assertEqual(host.sent[0], "go")
        self.assertIn("stop", host.sent)
        self.assertEqual(res["stats"]["n"], 30)
        self.assertEqual(res["config"], {"engineBuffer": 256, "rate": 48000.0, "liveBuffer": 256, "deviceTrimMs": -0.3,
                                         "trimMs": 0.0})
        self.assertEqual(verdicts(res), ("pass", "pass"), res["ship"]["reasons"])

    def test_the_live_run_refuses_a_configuration_that_did_not_apply(self):
        doc = trimmed(load_sample())
        host = FakeTimingHost(doc)
        args = run.parse_args(["--timing-live", "--edges", "5"])
        with tempfile.TemporaryDirectory() as d:
            res = run.timing_live_one(args, FakeTimingScope([1.0]), lambda: host, d, 64, 48000.0, 0.0,
                                      sleep=lambda s: None, log=lambda *a: None)
        self.assertEqual(res["ship"]["verdict"], "invalid")
        self.assertTrue(any("bufferFrames 256, not 64" in r for r in res["ship"]["reasons"]), res["ship"]["reasons"])


if __name__ == "__main__":
    unittest.main()
