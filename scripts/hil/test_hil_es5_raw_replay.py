"""Replay the 50968e8 RAW pulse failures and reproduce malformed-reply/evidence-loss paths without hardware."""
import copy
import gzip
import json
import os
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_host
import hil_measure as hm
import hil_scope
import run
from test_hil_run import Clock, FakeDev, FakeHost, FakeScope, OWNER_LIKE, args, fake_sc, script_for

CTX = {'rate': 44100, 'render_order': 'after-host', 'buffer': 512}


def fixture():
    with gzip.open(os.path.join(os.path.dirname(__file__), 'fixtures', 'es5b-raw.json.gz'), 'rt') as f:
        return json.load(f)


def capture(row):
    wf = copy.deepcopy(row['waveform'])
    pre = wf['preamble']
    wf['times_s'] = [pre[5] + (i - pre[6]) * pre[4] for i in range(len(wf['voltages_v']))]
    return {'invalid': None, 'waveforms': {'CHAN1': wf}}


class RawPulseReplay(unittest.TestCase):
    def test_saved_widths_pass_and_keep_the_fine_tolerance(self):
        for row in fixture()['pulses']:
            with self.subTest(case=row['case'], check=row['check']['id']):
                c, data = row['check'], capture(row)
                wf = data['waveforms']['CHAN1']
                edge = hm.edges(wf['times_s'], wf['voltages_v'], c['edge_level'], c['hysteresis'])[0][0]
                dt = wf['times_s'][1] - wf['times_s'][0]
                self.assertLess(edge, -2 * dt)  # Reproduce the old pulse-selection rejection.
                r = hm.evaluate(c, data, CTX)
                self.assertTrue(r['pass'], r)
                self.assertLess(r['parts'][0]['tol'], 0.0005)
                self.assertIsNotNone(r['parts'][0]['measured'])

    def test_saved_widths_truncated_by_1_ms_still_fail(self):
        for row in fixture()['pulses']:
            with self.subTest(check=row['check']['id']):
                c, data = row['check'], capture(row)
                wf = data['waveforms']['CHAN1']
                volts, dt = wf['voltages_v'], wf['preamble'][4]
                fall = next(i for i in range(1, len(volts)) if volts[i - 1] >= c['edge_level'] > volts[i])
                n = round(0.001 / dt)
                wf['voltages_v'] = volts[:fall - n] + volts[fall:] + volts[-n:]
                r = hm.evaluate(c, data, CTX)
                self.assertFalse(r['pass'], r)
                self.assertIsNotNone(r['parts'][0]['measured'], 'must fail width, not pulse selection')

    def test_unrelated_earlier_pulse_is_not_associated_with_trigger(self):
        row = fixture()['pulses'][0]
        c, data = row['check'], capture(row)
        wf = data['waveforms']['CHAN1']
        wf['times_s'] = [t - 0.01 for t in wf['times_s']]
        self.assertFalse(hm.evaluate(c, data, CTX)['pass'])


class ReplyDev(FakeDev):
    def __init__(self, replies):
        super().__init__(['WAIT'])
        self.replies = {q: list(values) for q, values in replies.items()}
        self.calls = []

    def query(self, q):
        self.calls.append(q)
        if q in self.replies:
            values = self.replies[q]
            return values.pop(0) if len(values) > 1 else values[0]
        if q == ':ACQ:MDEP?':
            return '12000'
        if q == ':WAV:PRE?':
            return '2,2,12000,1,0.0001,-0.1,0,0.02,0,0'
        if q == ':WAV:DATA?':
            return ','.join(['2.8'] * 12000)
        return super().query(q)


def scope_for(dev):
    clock, sc = Clock(), fake_sc(dev)
    sc.get_driver = lambda d: types.SimpleNamespace(read_waveform_data=lambda d: d.query(':WAV:DATA?'))
    scope = hil_scope.Scope(sc=sc, sleep=clock.sleep, clock=clock)
    scope.dev = dev
    return scope


class MalformedReplies(unittest.TestCase):
    def test_saved_clock_fault_was_during_fourth_raw_read_without_saved_captures(self):
        saved = fixture()['clockFault']
        self.assertIn("could not convert string to float: ''", saved['reason'])
        self.assertEqual(saved['lastMark']['label'], 'wr-r24')
        self.assertFalse(saved['capturesSaved'])

    def test_bad_raw_reply_is_retried_once_then_names_the_query(self):
        for query, bad in ((':WAV:PRE?', ''), (':WAV:PRE?', '2,2'), (':WAV:PRE?', '1,2,3,nope'),
                           (':WAV:DATA?', ''), (':WAV:DATA?', '2.8,'), (':WAV:DATA?', 'nan,inf')):
            with self.subTest(query=query, bad=bad):
                dev = ReplyDev({query: [bad]})
                with self.assertRaisesRegex(RuntimeError, query.replace('?', r'\?')):
                    scope_for(dev).waveform(1, 0.1, points=12000)
                self.assertEqual(dev.calls.count(query), 2)

    def test_one_bad_reply_then_valid_recovers_without_rearming(self):
        for query in (':WAV:PRE?', ':WAV:DATA?', ':ACQ:MDEP?', ':TIM:OFFS?', ':TIM:SCAL?'):
            with self.subTest(query=query):
                dev = ReplyDev({})
                good = {':WAV:PRE?': dev.query(':WAV:PRE?'), ':WAV:DATA?': dev.query(':WAV:DATA?'),
                        ':ACQ:MDEP?': '12000', ':TIM:OFFS?': '0.5', ':TIM:SCAL?': '0.1'}[query]
                dev.calls.clear()
                dev.replies[query] = ['', good]
                scope = scope_for(dev)
                self.assertEqual(scope.arm(0.1, 0.5, 'CHAN1', 'POS', 1.4, points=12000)['state'], 'armed')
                self.assertIsNone(scope.waveform(1, 0.1, points=12000)['invalid'])
                self.assertEqual(dev.calls.count(query), 2)
                self.assertEqual(dev.writes.count(':SING'), 1)

    def test_malformed_waveform_block_from_reader_is_retried_once_and_named(self):
        for recover in (False, True):
            with self.subTest(recover=recover):
                dev = ReplyDev({})
                scope = scope_for(dev)
                calls = []

                def read(d):
                    calls.append(':WAV:DATA?')
                    if not recover or len(calls) == 1:
                        raise ValueError('malformed TMC block header')
                    return ','.join(['2.8'] * 12000)

                scope.sc.get_driver = lambda d: types.SimpleNamespace(read_waveform_data=read)
                if recover:
                    self.assertIsNone(scope.waveform(1, 0.1, points=12000)['invalid'])
                else:
                    with self.assertRaisesRegex(RuntimeError, r':WAV:DATA\?'):
                        scope.waveform(1, 0.1, points=12000)
                self.assertEqual(len(calls), 2)

    def test_bad_numeric_readback_or_status_is_retried_and_named(self):
        for query in (':ACQ:MDEP?', ':TIM:OFFS?', ':TIM:SCAL?', ':TRIG:STAT?'):
            with self.subTest(query=query):
                dev = ReplyDev({query: ['']})
                with self.assertRaisesRegex(RuntimeError, query.replace('?', r'\?')):
                    scope_for(dev).arm(0.1, 0.5, 'CHAN1', 'POS', 1.4, points=12000)
                self.assertEqual(dev.calls.count(query), 2)

    def test_normal_waveform_queries_get_the_same_reply_validation(self):
        good_pre = '2,0,1200,1,0.001,-0.1,0,0.02,0,0'
        good_data = ','.join(['2.8'] * 1200)
        for query in (':WAV:PRE?', ':WAV:DATA?'):
            with self.subTest(query=query):
                replies = {':WAV:PRE?': [good_pre], ':WAV:DATA?': [good_data]}
                replies[query] = ['', replies[query][0]]
                dev = ReplyDev(replies)
                scope = scope_for(dev)
                scope.sc.send_raw = lambda d, cmd: d.write(cmd)
                wf = scope.waveform(1, 0.1)
                self.assertIsNone(wf['invalid'])
                self.assertEqual(len(wf['voltages_v']), 1200)
                self.assertEqual(dev.calls.count(query), 2)

    def test_earlier_waveforms_and_current_error_survive_the_clock_rate_exception(self):
        saved = fixture()
        case = saved['clockCase']

        class BrokenFourthRead(FakeScope):
            reads = 0

            def waveform(self, ch, tb=None, points=1200):
                self.reads += 1
                if self.reads == 4:
                    raise RuntimeError('malformed scope reply to :WAV:DATA? after 2 attempts: empty reply')
                return super().waveform(ch, tb, points)

        with tempfile.TemporaryDirectory() as tmp, patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE):
            log = []
            scope = BrokenFourthRead(log)
            runner = run.CaseRunner(scope, lambda: FakeHost(log, script_for(case), scope), args(), tmp)
            runner.es5_levels = case['es5_levels']
            result = runner.run(case)
            self.assertEqual(result['status'], 'error')
            self.assertIn(':WAV:DATA?', result['reason'])
            path = os.path.join(tmp, 'clock-rate', 'captures.json')
            self.assertTrue(os.path.isfile(path), 'scope faults must preserve already-read waveform samples')
            with open(path) as f:
                captures = json.load(f)
            self.assertEqual(list(captures), ['period-r16', 'width-r16', 'period-r24', 'width-r24'])
            for key in ('period-r16', 'width-r16', 'period-r24'):
                self.assertEqual(len(captures[key]['waveforms']['CHAN1']['voltages_v']), 12000)
            self.assertIn(':WAV:DATA?', captures['width-r24']['invalid'])
            self.assertIn('arm_ns', captures['width-r24'])
