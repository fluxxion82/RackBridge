"""Regression for es5c-gates1/clock-rate width-r24: stopped RAW memory reported zero points."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_cases as hc
import hil_measure as hm
import hil_scope
import run
from test_hil_es5_precision import CTX, wave
from test_hil_es5_raw_replay import ReplyDev, scope_for
from test_hil_run import FakeScope, args

# Exact :WAV:PRE? reply saved in the a89c4fb hardware run's captures.json.
EMPTY_RAW = '2,2,0,1,2.000000e-06,-2.000000e-03,0,2.056641e-02,-69,123'
FULL_RAW = EMPTY_RAW.replace('2,2,0,1,', '2,2,12000,1,')
# Gate D T2 (--timing-live): the preamble of a scope holding no record at all, spacing and origin zero too.
NO_RECORD = '2,2,0,1,0.000000,0.000000,0,0.000000,0,0'


class ClockCaptures(unittest.TestCase):
    def test_clock_rate_uses_norm_and_keeps_fine_width_checks(self):
        case = next(c for c in hc.es5_gate_cases(1) if c['name'] == 'clock-rate')
        case = hc.es5_with_levels(case, hm.es5_levels(2.83, -0.002))
        for c in case['checks']:
            if c['kind'] != 'capture':
                continue
            self.assertEqual(c['points'], 1200)
            if c['id'].startswith('period-'):
                self.assertFalse(c.get('es5_timing'))
                period = c['eval'][0]['period']
                a = c['position'] - 6 * c['timebase']
                pulses = [(a + 0.01 + n * period, a + 0.015 + n * period) for n in range(150)]
                self.assertTrue(hm.evaluate(c, wave(c, pulses), CTX)['pass'])
                wrong = [(a + 0.01 + n * period * 1.05, a + 0.015 + n * period * 1.05) for n in range(150)]
                self.assertFalse(hm.evaluate(c, wave(c, wrong), CTX)['pass'])
            else:
                self.assertTrue(c.get('es5_timing'))
                good = hm.evaluate(c, wave(c, [(0, 0.005)]), CTX)
                self.assertTrue(good['pass'], good)
                self.assertLess(good['parts'][0]['tol'], 0.0001)
                self.assertFalse(hm.evaluate(c, wave(c, [(0, 0.004)]), CTX)['pass'])

    def test_raw_read_waits_for_stop_even_if_captured_during_arm(self):
        case = next(c for c in hc.es5_gate_cases(1) if c['name'] == 'clock-reset')
        check = case['checks'][0]
        log = []
        scope = FakeScope(log)
        runner = run.CaseRunner(scope, None, args(), '/unused')
        st = {'arms': {check['id']: {'state': 'captured', 't_ns': 1}}, 'captures': {}}
        runner._capture(check, {'t_ns': 2}, st)
        self.assertIn(('wait_stop',), log)
        self.assertTrue(st['captures'][check['id']]['stopVerifiedAtRead'])


class RawReadiness(unittest.TestCase):
    def test_exact_zero_point_preamble_waits_then_recovers(self):
        dev = ReplyDev({':WAV:PRE?': [EMPTY_RAW, FULL_RAW], ':TRIG:STAT?': ['RUN', 'TD', 'STOP']})
        scope = scope_for(dev)
        wf = scope.waveform(1, 0.002, points=12000)
        self.assertIsNone(wf['invalid'])
        self.assertEqual(wf['rawReadyRetries'], 1)
        self.assertEqual(wf['initialEmptyPreamble'][2], 0)
        self.assertEqual(dev.calls.count(':WAV:PRE?'), 2)
        self.assertEqual(dev.calls.count(':TRIG:STAT?'), 3)
        self.assertEqual(wf['points'], 12000)
        self.assertFalse(any(cmd in dev.writes for cmd in (':RUN', ':SING', ':STOP')))

    def test_a_preamble_with_no_record_at_all_waits_for_stop_like_a_zero_point_one(self):
        dev = ReplyDev({':WAV:PRE?': [NO_RECORD, FULL_RAW], ':TRIG:STAT?': ['STOP']})
        wf = scope_for(dev).waveform(1, 0.002, points=12000)
        self.assertIsNone(wf['invalid'])
        self.assertEqual(wf['rawReadyRetries'], 1)
        self.assertEqual(dev.calls.count(':WAV:PRE?'), 2)

    def test_a_record_that_stays_absent_raises_the_scope_reply_error_after_one_wait(self):
        dev = ReplyDev({':WAV:PRE?': [NO_RECORD], ':TRIG:STAT?': ['STOP']})
        with self.assertRaisesRegex(hil_scope.ScopeReplyError, r':WAV:PRE\?.*0 points.*after'):
            scope_for(dev).waveform(1, 0.002, points=12000)
        self.assertEqual(dev.calls.count(':WAV:PRE?'), 2)
        self.assertNotIn(':WAV:DATA?', dev.calls)

    def test_zero_points_after_wait_report_raw_unavailable_and_never_read_data(self):
        dev = ReplyDev({':WAV:PRE?': [EMPTY_RAW], ':TRIG:STAT?': ['STOP']})
        with self.assertRaisesRegex(hil_scope.ScopeReplyError, r':WAV:PRE\?.*0 points.*after'):
            scope_for(dev).waveform(1, 0.002, points=12000)
        self.assertEqual(dev.calls.count(':WAV:PRE?'), 2)
        self.assertNotIn(':WAV:DATA?', dev.calls)

    def test_running_acquisition_is_not_read_when_zero_points(self):
        dev = ReplyDev({':WAV:PRE?': [EMPTY_RAW], ':TRIG:STAT?': ['RUN']})
        with self.assertRaisesRegex(hil_scope.ScopeReplyError, r':TRIG:STAT\?.*STOP'):
            scope_for(dev).waveform(1, 0.002, points=12000)
        self.assertNotIn(':WAV:DATA?', dev.calls)
