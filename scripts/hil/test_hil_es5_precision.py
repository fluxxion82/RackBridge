"""ES-5 timing budgets and level-aware acquisition. Synthetic signals only."""
import contextlib
import copy
import io
import json
import os
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_cases as hc
import hil_host
import hil_measure as hm
import hil_scope
import run
from test_hil_run import FakeScope, FakeHost, FakeDev, fake_sc, Clock, script_for, args, OWNER_LIKE

CTX = {'rate': 44100, 'render_order': 'after-host', 'buffer': 512}


def gate_case(name):
    return next(c for c in hc.es5_gate_cases(1) if c['name'] == name)


def wave(check, intervals, high=2.8, low=0):
    n = check.get('points', hm.POINTS)
    dt = hm.DIVS_H * check['timebase'] / n
    start = check['position'] - hm.DIVS_H * check['timebase'] / 2
    times = [start + i * dt for i in range(n)]
    volts = [high if any(a <= t < b for a, b in intervals) else low for t in times]
    return {'waveforms': {'CHAN1': {'times_s': times, 'voltages_v': volts, 'invalid': None}}}


class Precision(unittest.TestCase):
    def test_49_ms_map_pulse_fails(self):
        check = hc.es5_map_cases(1)[1]['checks'][0]
        r = hm.evaluate(check, wave(check, [(0.15, 0.199)]), CTX)
        self.assertFalse(r['pass'], r)
        self.assertLess(r['parts'][0]['tol'], 0.0005)

    def test_499_ms_gate_pulse_fails(self):
        check = next(c for c in gate_case('gate-width')['checks'] if c['id'] == 'w500')
        r = hm.evaluate(check, wave(check, [(0, 0.499)]), CTX)
        self.assertFalse(r['pass'], r)
        self.assertLess(r['parts'][0]['tol'], 0.0005)

    def test_all_widths_use_raw_points_and_budget_cannot_widen_past_1_ms(self):
        for case in hc.es5_map_cases(1) + hc.es5_gate_cases(1):
            for c in case['checks']:
                if c['kind'] == 'capture':
                    clock = case['name'] == 'clock-rate'
                    self.assertEqual(c.get('points'), 1200 if clock else 12000)
                    self.assertEqual(c.get('es5_timing'), not clock or c['id'].startswith('width-'))
        c = hc.es5_map_cases(1)[1]['checks'][0]
        r = hm.evaluate(c, wave(c, [(0.15, 0.199)]), dict(CTX, tol_scale=100))
        self.assertIsNot(r['pass'], True)

    def calibrated(self, name):
        self.assertTrue(hasattr(hm, 'es5_levels'), 'derive ES-5 levels from measured sanity high/low')
        self.assertTrue(hasattr(hc, 'es5_with_levels'), 'apply measured levels to the capture and its verdict')
        levels = hm.es5_levels(2.8, -0.002)
        return hc.es5_with_levels(gate_case(name), levels), levels

    def test_midpoint_threshold_trigger_and_hysteresis_with_2_8_volt_high(self):
        case, levels = self.calibrated('gate-width')
        self.assertAlmostEqual(levels['threshold'], 1.399)
        self.assertAlmostEqual(levels['hysteresis'], 0.2802)
        for c in case['checks']:
            if c['kind'] != 'capture':
                continue
            self.assertEqual(c['trigger']['level'], levels['threshold'])
            self.assertEqual(c['hysteresis'], levels['hysteresis'])
            width = c['eval'][0]['pulse_width']
            self.assertTrue(hm.evaluate(c, wave(c, [(0, width)], low=-0.002), CTX)['pass'])

    def test_missing_and_2_ms_retrigger_dip_fail_with_forced_capture(self):
        case, _ = self.calibrated('retrigger')
        c = case['checks'][0]
        self.assertTrue(c.get('force_trigger'), 'do not wait for an edge that may be absent')
        self.assertIn('stimulus', c)
        for intervals, ok in (([(0.15, 2)], False), ([(0.15, 0.45), (0.452, 2)], False),
                              ([(0.15, 0.45), (0.451, 2)], True)):
            r = hm.evaluate(c, wave(c, intervals, low=-0.002), CTX)
            self.assertEqual(r['pass'], ok, r)
            if not ok and len(intervals) == 1:
                self.assertIn('dip absent', r['note'])

    def test_legato_catches_1_ms_dip(self):
        case, _ = self.calibrated('legato')
        c = case['checks'][0]
        self.assertTrue(hm.evaluate(c, wave(c, [(0, 2)]), CTX)['pass'])
        self.assertFalse(hm.evaluate(c, wave(c, [(0, 0.2), (0.201, 2)]), CTX)['pass'])

    def test_retrigger_outside_forced_window_is_invalid_not_a_missing_dip_finding(self):
        case, _ = self.calibrated('retrigger')
        c = case['checks'][0]
        data = wave(c, [(0.15, 2)])
        data.update(force_start_ns=1000000000, force_end_ns=1020000000, stimulusWindow=[1150000000, 1800000000])
        self.assertIsNone(hm.evaluate(c, data, CTX)['pass'])
        self.assertIn('not fully on screen', hm.evaluate(c, data, CTX)['note'])

    def test_before_host_or_coarse_waveform_cannot_pass_widths(self):
        c = hc.es5_map_cases(1)[1]['checks'][0]
        data = wave(c, [(0.15, 0.20)])
        self.assertIsNone(hm.evaluate(c, data, dict(CTX, render_order='before-host'))['pass'])
        coarse = copy.deepcopy(c)
        coarse['points'] = 1200
        self.assertIsNone(hm.evaluate(c, wave(coarse, [(0.15, 0.20)]), CTX)['pass'])

    def test_minimum_and_measured_thresholds_reported_by_runner(self):
        case = hc.es5_map_cases(1)[0]
        with tempfile.TemporaryDirectory() as tmp, patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()), patch.object(run, 'preflight'):
            for high, code in ((1.9, 4), (2.1, 0), (2.8, 0)):
                scope = FakeScope([], {'high': high, 'low': -0.002})
                self.assertEqual(run.real_run(args(es5_map=1), [case], tmp, scope=scope,
                                             host_factory=lambda: FakeHost([], script_for(case), scope)), code)
                with open(os.path.join(tmp, 'hil-report.json')) as f:
                    report = json.load(f)
                if code == 0:
                    self.assertIn('levels', report['es5'])
                    self.assertAlmostEqual(report['es5']['levels']['threshold'], (high - 0.002) / 2)

    def test_runner_saves_missing_dip_as_fail_with_a_waveform(self):
        case = gate_case('retrigger')
        check = case['checks'][0]

        class DipScope(FakeScope):
            def force_trigger(self):
                self.log.append(('force',))

            def waveform(self, ch, tb=None, points=1200):
                return wave(check, [(0.15, 1)])['waveforms']['CHAN1']

        events = script_for(case)
        # Real rb_hil supplies the MIDI stamps too. Include both notes so the coverage guard is exercised.
        arm = next(e for e in events if e.get('label') == 'arm')
        read = next(e for e in events if e.get('label') == 'read')
        arm['t_ns'], read['t_ns'] = 1000000000, 1400000000
        at = events.index(read)
        events[at:at] = [dict(ev='midi', t_ms=200, t_ns=1150000000, bytes=[144, 60, 100]),
                         dict(ev='midi', t_ms=400, t_ns=1350000000, bytes=[144, 64, 100])]
        with tempfile.TemporaryDirectory() as tmp, patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE):
            log = []
            scope = DipScope(log)
            runner = run.CaseRunner(scope, lambda: FakeHost(log, events, scope), args(), tmp, now_ns=lambda: 1000000000)
            runner.es5_levels = hm.es5_levels(2.8, -0.002)
            result = runner.run(case)
            self.assertEqual(result['status'], 'fail', result)
            self.assertIn('dip absent', result['checks'][0]['note'])
            with open(os.path.join(tmp, 'retrigger', 'captures.json')) as f:
                capture = json.load(f)['retrig']
            self.assertIsNone(capture['invalid'])
            self.assertEqual(len(capture['waveforms']['CHAN1']['times_s']), 12000)


class FirstRunEvidence(unittest.TestCase):
    def test_midpoint_removes_saved_map_edge_bias_but_retrigger_has_no_samples(self):
        with open(os.path.join(os.path.dirname(__file__), 'fixtures', 'es5-first-run.json')) as f:
            saved = json.load(f)
        wf = saved['mapPulse']
        old = hm.widths(hm.edges(wf['times_s'], wf['voltages_v']))[0]
        lev = hm.es5_levels(saved['high'], saved['low'])
        mid = hm.widths(hm.edges(wf['times_s'], wf['voltages_v'], lev['threshold'], lev['hysteresis']))[0]
        self.assertAlmostEqual(old, 0.04927969221406911)
        self.assertLess(abs(mid - 0.05), 0.00005)
        self.assertEqual(saved['retrigger']['waveforms'], {})
        self.assertEqual(saved['retrigger']['invalid'], 'no trigger before the read mark')


class RawAcquisition(unittest.TestCase):
    def test_wrong_memory_depth_cannot_be_used_for_tight_tolerance(self):
        class DepthDev(FakeDev):
            def query(self, q):
                return '6000' if q == ':ACQ:MDEP?' else super().query(q)
        dev, clock = DepthDev(['WAIT']), Clock()
        scope = hil_scope.Scope(sc=fake_sc(dev), sleep=clock.sleep, clock=clock)
        scope.dev = dev
        with self.assertRaisesRegex(RuntimeError, 'memory depth not accepted'):
            scope.arm(0.1, 0.5, 'CHAN1', 'POS', 1.4, points=12000)

    def test_memory_readback_and_raw_data(self):
        class RawDev(FakeDev):
            def query(self, q):
                if q == ':ACQ:MDEP?':
                    return '12000'
                if q == ':WAV:PRE?':
                    return '2,2,12000,1,0.0001,-0.1,0,0.02,0,0'
                return super().query(q)
        dev, clock = RawDev(['WAIT']), Clock()
        sc = fake_sc(dev)
        sc.get_driver = lambda d: type('Driver', (), {'read_waveform_data': lambda self, d: ','.join(['2.8'] * 12000)})()
        scope = hil_scope.Scope(sc=sc, sleep=clock.sleep, clock=clock)
        scope.dev = dev
        # New optional arguments apply only to ES-5; the existing ES-8 API is unchanged.
        self.assertIn('points', __import__('inspect').signature(scope.arm).parameters)
        self.assertEqual(scope.arm(0.1, 0.5, 'CHAN1', 'POS', 1.4, points=12000)['state'], 'armed')
        wf = scope.waveform(1, 0.1, points=12000)
        self.assertIsNone(wf['invalid'])
        self.assertEqual(len(wf['voltages_v']), 12000)
        self.assertAlmostEqual(wf['times_s'][1] - wf['times_s'][0], 0.0001)
        self.assertIn(':ACQ:MDEP 12000', dev.writes)
        self.assertLess(dev.writes.index(':RUN'), dev.writes.index(':ACQ:MDEP 12000'))
        self.assertIn(':WAV:MODE RAW', dev.writes)
        self.assertIn(':WAV:STOP 12000', dev.writes)
        self.assertEqual(wf['voltages_v'][0], 2.8)
