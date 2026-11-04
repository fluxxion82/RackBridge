"""ES-5 modes with a second probe (--ch2-es5): CH2 on another gate jack, evaluated from the same acquisitions."""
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
import hil_report as hr
import run
from test_hil_es5 import map_wave
from test_hil_es5_raw_replay import CTX, capture, fixture
import hil_scope
from test_hil_run import FakeScope, FakeHost, FakeDev, fake_sc, Clock, script_for, args, OWNER_LIKE, READY, DELTA0

LEVELS = hm.es5_levels(9.0, 0.002)


def captures(case):
    return [k for k in case['checks'] if k['kind'] == 'capture']


def decimate(data):
    """Every other RAW sample: the 6000-point record the scope keeps per channel with CH1 and CH2 on."""
    wf = data['waveforms']['CHAN1']
    for key in ('times_s', 'voltages_v'):
        wf[key] = wf[key][::2]
    wf['preamble'] = list(wf['preamble'])
    wf['preamble'][4] *= 2
    return data


class Cli(unittest.TestCase):
    def test_accepts_and_refuses(self):
        self.assertEqual(run.parse_args(['--es5-map', '3', '--ch2-es5', '7']).ch2_es5, 7)
        self.assertEqual(run.parse_args(['--es5-gates', '8', '--ch2-es5', '1']).ch2_es5, 1)
        for bad in (['--es5-map', '3', '--ch2-es5', '3'], ['--es5-gates', '3', '--ch2-es5', '5'],
                    ['--ch2-es5', '2'], ['--survey', '1', '--ch2-es5', '2'], ['--es5-map', '3', '--ch2-es5', '9'],
                    ['--es5-map', '3', '--ch2-es5', '4', '--ch2']):
            with self.subTest(argv=bad), contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                run.parse_args(bad)

    def test_dry_runs_show_both_jacks(self):
        for argv, mode in ((['--es5-map', '3', '--ch2-es5', '5'], 'es5-map'),
                           (['--es5-gates', '3', '--ch2-es5', '4'], 'es5-gates')):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as tmp, \
                    patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE), \
                    contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(run.main(argv + ['--dry-run', '--out', tmp, '--rb-hil', '/missing']), 0)
                text = out.getvalue()
                jack2 = int(argv[-1])
                self.assertIn('CH1 on ES-5 gate jack 3, CH2 on ES-5 gate jack %d' % jack2, text)
                self.assertIn('CH2 on ES-5 gate jack %d from' % jack2, text)
                with open(os.path.join(tmp, mode + '.json')) as f:
                    rows = json.load(f)
                self.assertEqual([(r['jack'], r['channel']) for r in rows], [(3, 1), (jack2, 2)])
                with open(os.path.join(tmp, 'hil-report.json')) as f:
                    report = json.load(f)
                self.assertEqual(report['options']['ch2Es5'], jack2)
                self.assertTrue(any(c.get('es5Jack2') == jack2 for c in report['cases']))


class Generation(unittest.TestCase):
    def test_one_probe_cases_are_unchanged(self):
        for jack in range(1, 9):
            self.assertEqual(hc.es5_map_cases(jack, None), hc.es5_map_cases(jack))
            self.assertEqual(hc.es5_gate_cases(jack, None), hc.es5_gate_cases(jack))
            self.assertFalse(any(c.get('es5_jack2') for c in hc.es5_map_cases(jack) + hc.es5_gate_cases(jack)))

    def test_map_shares_eight_acquisitions(self):
        for jack, jack2 in ((1, 2), (3, 5), (8, 1)):
            sanity, case = hc.es5_map_cases(jack, jack2)
            self.assertEqual(hc.validate([sanity, case], False)[0], [])
            caps = captures(case)
            parents = [k for k in caps if not k.get('capture_of')]
            sibs = [k for k in caps if k.get('capture_of')]
            self.assertEqual((len(parents), len(sibs)), (8, 8))
            for p, s in zip(parents, sibs):
                self.assertEqual((p['channels'], p['points'], p['probe_jack']), ([1, 2], hm.ES5_POINTS_DUAL, jack))
                self.assertEqual((s['ch'], s['capture_of'], s['probe_jack']), (2, p['id'], jack2))
                self.assertEqual((s['arm'], s['read'], s['timebase'], s['points']), (p['arm'], p['read'], p['timebase'], p['points']))
                self.assertEqual(s['eval'][0]['es5_map'], dict(p['eval'][0]['es5_map'], jack=jack2))
            ids = {k['id']: k for k in sanity['checks']}
            self.assertEqual((ids['high-ch2']['ch'], ids['high-ch2']['es5_sanity']), (2, jack2))
            self.assertEqual(ids['low-ch2']['ch'], 2)
            self.assertIn('es5.gate%d' % jack2, [p for e in sanity['timeline'] if 'state' in e for p in hc.payload_ports(e['state'])])

    def test_dual_spacing_meets_the_width_formula(self):
        # 6000 points at 100 ms/div: 200 us apart. Budget 1/44100 + 2 x 200 us + 10 us = 0.433 ms < 0.5 ms.
        k = captures(hc.es5_map_cases(3, 5)[1])[0]
        dt = hm.dt_of(k['timebase'], k['points'])
        self.assertAlmostEqual(dt, 0.0002)
        tol, why = hm._es5_width_tol(k, 'host', dt, CTX)
        self.assertAlmostEqual(tol, 1 / 44100 + 2 * dt + 10e-6)
        self.assertLess(tol, hm.ES5_MAX_WIDTH_TOL)
        # Not much headroom: --tol-scale 1.2 makes the dual map invalid rather than loose.
        self.assertIsNone(hm._es5_width_tol(k, 'host', dt, dict(CTX, tol_scale=1.2))[0])

    def test_gates_share_only_poly_gates(self):
        for jack in range(1, 9):
            jack2 = jack % 8 + 1
            cases = hc.es5_gate_cases(jack, jack2)
            single = {c['name']: c for c in hc.es5_gate_cases(jack)}
            self.assertEqual(hc.validate(cases, False)[0], [])
            for c in cases:
                if c['name'] in ('es5-sanity', 'poly-gates'):
                    self.assertEqual(c['es5_jack2'], jack2)
                    continue
                self.assertEqual(c, single[c['name']], 'CH1-only cases keep full RAW depth and settings')
            poly = next(c for c in cases if c['name'] == 'poly-gates')
            p, s = captures(poly)
            self.assertEqual((p['timebase'], p['points'], p['channels']), (0.1, hm.ES5_POINTS_DUAL, [1, 2]))
            self.assertGreaterEqual(hm.dt_of(0.1, hm.ES5_POINTS_DUAL), 0)
            self.assertLess(hm.dt_of(0.1, hm.ES5_POINTS_DUAL), 0.00025)
            self.assertEqual((s['ch'], s['probe_jack'], s['eval']), (2, jack2, p['eval']))
            # The screen holds every note: 50 ms before the trigger to 1.15 s after, last release at 1.05 s.
            start = -(hm.DIVS_H / 2 * 0.1 - p['position'])
            self.assertAlmostEqual(start, -0.05)
            self.assertGreater(start + hm.DIVS_H * 0.1, 1.05 + 0.05)

    def test_levels_apply_per_channel(self):
        lev2 = hm.es5_levels(4.0, 0.0)
        poly = hc.es5_with_levels(next(c for c in hc.es5_gate_cases(3, 4) if c['name'] == 'poly-gates'), LEVELS, lev2)
        p, s = captures(poly)
        self.assertEqual(p['ch_settings'], {'1': [LEVELS['scale'], LEVELS['offset']], '2': [lev2['scale'], lev2['offset']]})
        self.assertEqual((p['edge_level'], s['edge_level'], s['hysteresis']), (LEVELS['threshold'], lev2['threshold'], lev2['hysteresis']))
        self.assertEqual(s['trigger']['level'], LEVELS['triggerLevel'])
        self.assertEqual(poly['scope']['ch2'], {'scale': lev2['scale'], 'offset': lev2['offset']})
        with self.assertRaisesRegex(ValueError, 'CH2 on ES-5 gate jack 4'):
            hc.es5_with_levels(poly, LEVELS)


class RawReplay(unittest.TestCase):
    def test_saved_widths_decimated_to_dual_depth_still_pass_within_budget(self):
        for row in fixture()['pulses']:
            with self.subTest(check=row['check']['id']):
                c = dict(row['check'], points=hm.ES5_POINTS_DUAL)
                r = hm.evaluate(c, decimate(capture(row)), CTX)
                if row['check']['timebase'] > 0.05:
                    # 500 ms at 100 ms/div is the map's timebase: 200 us spacing.
                    self.assertTrue(r['pass'], r)
                    self.assertAlmostEqual(r['parts'][0]['tol'], 1 / 44100 + 2 * 0.0002 + 10e-6)
                self.assertIsNotNone(r['parts'][0]['measured'], r)
                if r['parts'][0]['tol'] is not None:
                    self.assertTrue(r['pass'], r)
                    self.assertLess(r['parts'][0]['tol'], hm.ES5_MAX_WIDTH_TOL)

    def test_decimated_widths_truncated_by_1_ms_still_fail(self):
        for row in fixture()['pulses']:
            with self.subTest(check=row['check']['id']):
                c, data = dict(row['check'], points=hm.ES5_POINTS_DUAL), decimate(capture(row))
                wf = data['waveforms']['CHAN1']
                volts, dt = wf['voltages_v'], wf['preamble'][4]
                fall = next(i for i in range(1, len(volts)) if volts[i - 1] >= c['edge_level'] > volts[i])
                n = round(0.001 / dt)
                wf['voltages_v'] = volts[:fall - n] + volts[fall:] + volts[-n:]
                self.assertFalse(hm.evaluate(c, data, CTX)['pass'])

    def test_one_saved_acquisition_serves_both_jacks(self):
        # The saved 100 ms/div gate on CH1 and the same samples on CH2 at their own levels.
        row = next(r for r in fixture()['pulses'] if r['check']['timebase'] == 0.1)
        data = decimate(capture(row))
        data['waveforms']['CHAN2'] = copy.deepcopy(data['waveforms']['CHAN1'])
        c1 = dict(row['check'], points=hm.ES5_POINTS_DUAL, channels=[1, 2])
        c2 = dict(c1, id=c1['id'] + '-ch2', ch=2, channels=[2], capture_of=c1['id'])
        self.assertTrue(hm.evaluate(c1, data, CTX)['pass'])
        self.assertTrue(hm.evaluate(c2, data, CTX)['pass'])
        data['waveforms']['CHAN2']['voltages_v'] = [0.0] * len(data['waveforms']['CHAN2']['voltages_v'])
        self.assertTrue(hm.evaluate(c1, data, CTX)['pass'])
        self.assertFalse(hm.evaluate(c2, data, CTX)['pass'])


class MapScope(FakeScope):
    """Forced map captures: CH1 sees jack 3's pulses, CH2 jack 5's."""
    observed = {1: {3}, 2: {5}}

    def __init__(self, log, levels, checks):
        super().__init__(log, levels)
        self.checks, self.clock_ns, self.slot = checks, 0, 0
        self.arms = []

    def arm(self, tb, pos, src, slope, level, free_running=False, points=1200):
        self.arms.append(points)
        return super().arm(tb, pos, src, slope, level, free_running, points)

    def force_trigger(self):
        self.slot += 1
        self.clock_ns += 20000000
        self.log.append(('force', self.slot))

    def waveform(self, ch, tb=None, points=hm.POINTS):
        self.log.append(('waveform', ch, points))
        return map_wave(self.checks[self.slot - 1], self.observed[ch])['waveforms']['CHAN1']


class MapHost(FakeHost):
    def _pop(self):
        ev = super()._pop()
        if ev:
            self.scope.clock_ns = ev['t_ns']
        return ev


def map_events(case):
    events = [dict(READY)]
    for slot, check in enumerate([k for k in captures(case) if not k.get('capture_of')], 1):
        spec, epoch = check['eval'][0]['es5_map'], slot * 2000000000
        events.append(dict(ev='mark', label=check['arm'], wait=True, t_ns=epoch))
        for e in case['timeline']:
            if 'midi' in e and spec['first_ms'] <= e['t_ms'] <= spec['last_ms']:
                events.append(dict(ev='midi', t_ms=e['t_ms'], bytes=e['midi'],
                                   t_ns=epoch + 150000000 + (e['t_ms'] - spec['first_ms']) * 1000000))
        events.append(dict(ev='mark', label=check['read'], wait=True, t_ns=epoch + 1000000000))
    events.append(dict(ev='done', t_ns=18000000000, skips=0, delta=DELTA0, final={}))
    return events


class Runner(unittest.TestCase):
    def run_map(self, tmp, table=None, observed=None):
        cases = hc.es5_map_cases(3, 5)
        parents = [k for k in captures(cases[1]) if not k.get('capture_of')]
        log = []
        scope = MapScope(log, {'high': 9, 'low': 0.002, 'high-ch2': 8, 'low-ch2': 0.001}, parents)
        if observed:
            scope.observed = observed
        scripts = iter([script_for(cases[0]), map_events(cases[1])])
        factory = lambda: MapHost(log, next(scripts), scope)
        a = args(es5_map=3, ch2_es5=5, survey_table=table)
        with patch.object(run, 'preflight'), patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE), \
                contextlib.redirect_stdout(io.StringIO()), \
                patch.object(run, 'make_runner', side_effect=lambda s, h, a_, o, f: run.CaseRunner(
                    s, h, a_, o, foreign=f, now_ns=lambda: s.clock_ns)):
            code = run.real_run(a, cases, tmp, scope=scope, host_factory=factory)
        return code, log, scope

    def test_map_reads_both_channels_from_eight_arms(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = os.path.join(tmp, 'table')
            code, log, scope = self.run_map(tmp, table)
            self.assertEqual(code, 0)
            self.assertEqual(scope.arms, [hm.ES5_POINTS_DUAL] * 8)
            self.assertEqual(sum(1 for e in log if e[0] == 'force'), 8)
            self.assertEqual([e[1] for e in log if e[0] == 'waveform'], [1, 2] * 8)
            self.assertNotIn(('hide', 2), log)
            self.assertIn(('baseline', (1, 2)), log)
            with open(os.path.join(tmp, 'es5-map.json')) as f:
                rows = json.load(f)
            self.assertEqual([(r['jack'], r['channel'], r['mapped'], r['verdict']) for r in rows],
                             [(3, 1, 3, 'PASS'), (5, 2, 5, 'PASS')])
            self.assertEqual(rows[0]['slotCounts'], [0, 0, 3, 0, 0, 0, 0, 0])
            self.assertEqual(rows[1]['slotCounts'], [0, 0, 0, 0, 5, 0, 0, 0])
            self.assertEqual((rows[0]['highV'], rows[1]['highV']), (9, 8))
            self.assertEqual(rows[1]['levels'], hm.es5_levels(8, 0.001))
            with open(os.path.join(tmp, 'hil-report.json')) as f:
                report = json.load(f)
            self.assertEqual(report['es5']['levelsCh2'], hm.es5_levels(8, 0.001))
            with open(table + '.json') as f:
                saved = json.load(f)['es5']
            self.assertEqual([(r['jack'], r['mode'], r['mapped']) for r in saved], [(3, 'es5-map', 3), (5, 'es5-map', 5)])
            with open(os.path.join(tmp, 'es5-map.md')) as f:
                md = f.read()
            self.assertIn('## CH1 on gate jack 3', md)
            self.assertIn('## CH2 on gate jack 5', md)
            with open(os.path.join(tmp, 'es5-map', 'captures.json')) as f:
                caps = json.load(f)
            self.assertEqual(sorted(caps['slot1']['waveforms']), ['CHAN1', 'CHAN2'])
            self.assertNotIn('slot1-ch2', caps)

    def test_wrong_ch2_jack_fails_only_that_row(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, _, _ = self.run_map(tmp, observed={1: {3}, 2: {6}})
            self.assertEqual(code, 1)
            with open(os.path.join(tmp, 'es5-map.json')) as f:
                rows = json.load(f)
            self.assertEqual([(r['verdict'], r['mapped']) for r in rows], [('PASS', 3), ('FAIL', 6)])

    def test_ch2_without_signal_is_fatal_and_names_its_jack(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(run, 'preflight'), \
                patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            log, cases = [], hc.es5_map_cases(3, 5)
            scope = FakeScope(log, {'high': 9, 'low': 0, 'high-ch2': 0.1, 'low-ch2': 0})
            code = run.real_run(args(es5_map=3, ch2_es5=5), cases, tmp, scope=scope,
                                host_factory=lambda: FakeHost(log, script_for(cases[0]), scope))
            self.assertEqual(code, 4)
            with open(os.path.join(tmp, 'es5-map.json')) as f:
                rows = json.load(f)
            self.assertIn('jack 5', rows[1]['abort'])
            self.assertEqual([r['verdict'] for r in rows], ['ABORTED', 'ABORTED'])
            self.assertNotIn(('start', 'es5-map'), log)

    def test_gate_group_hides_ch2_for_full_depth_captures(self):
        cases = {c['name']: c for c in hc.es5_gate_cases(3, 4)}
        with tempfile.TemporaryDirectory() as tmp:
            for name, hides in (('gate-width', True), ('poly-gates', False)):
                log = []
                scope = FakeScope(log)
                runner = run.CaseRunner(scope, lambda: FakeHost(log, script_for(cases[name]), scope),
                                        args(es5_gates=3, ch2_es5=4), tmp)
                runner.es5_levels, runner.es5_levels_ch2 = LEVELS, hm.es5_levels(4.0, 0.0)
                runner.run(cases[name])
                arm = log.index(next(e for e in log if e[0] == 'arm'))
                self.assertEqual(('hide', 2) in log[:arm], hides, name)
                if not hides:
                    self.assertIn(('channel', 2, 1.0, -2.0), log[:arm])
                    self.assertEqual([e[1] for e in log if e[0] == 'waveform'], [1, 2])


class SharedInvalidation(unittest.TestCase):
    def evaluate(self, skips=(), midi=True):
        case = hc.es5_with_levels(hc.es5_map_cases(3, 5)[1], LEVELS, LEVELS)
        p = captures(case)[0]
        spec = p['eval'][0]['es5_map']
        data = dict(map_wave(p, {3}), invalid=None, arm_ns=0, read_ns=1000000000, end_ns=1000000000,
                    force_start_ns=100000000, force_end_ns=110000000)
        data['waveforms']['CHAN2'] = map_wave(p, {5})['waveforms']['CHAN1']
        st = {'captures': {p['id']: data}, 'skips': [dict(ev='skip', t_ns=t) for t in skips],
              'midi': [dict(t_ms=spec['first_ms'], t_ns=260000000), dict(t_ms=spec['last_ms'], t_ns=310000000)] if midi else []}
        runner = run.CaseRunner(None, None, args(es5_map=3, ch2_es5=5), None)
        ctx = dict(CTX, tol_scale=1.0)
        return {e['id']: e for e in runner.evaluate(dict(case, checks=[p, captures(case)[1]]), st, 0, ctx)}

    def test_sibling_shares_the_parents_validity(self):
        ok = self.evaluate()
        self.assertEqual((ok['slot1']['pass'], ok['slot1-ch2']['pass']), (True, True))
        self.assertEqual(ok['slot1-ch2']['jack'], 5)
        skipped = self.evaluate(skips=(500000000,))
        for cid in ('slot1', 'slot1-ch2'):
            self.assertIsNone(skipped[cid]['pass'])
            self.assertIn('skip', skipped[cid]['note'])
        unbounded = self.evaluate(midi=False)
        for cid in ('slot1', 'slot1-ch2'):
            self.assertIsNone(unbounded[cid]['pass'])
            self.assertIn('stimulus timing', unbounded[cid]['note'])


class ScopeChannelState(unittest.TestCase):
    def test_hidden_ch2_is_displayed_again_with_the_same_settings(self):
        class ChanDev(FakeDev):
            def query(self, q):
                if q.startswith(':CHAN') and q.endswith(('SCAL?', 'OFFS?')):
                    return '1.0'
                return super().query(q)
        dev, clock = ChanDev(['WAIT']), Clock()
        sc = fake_sc(dev)
        shown = []
        sc.set_channel = lambda d, ch, **kw: shown.append((ch, kw['display']))
        scope = hil_scope.Scope(sc=sc, sleep=clock.sleep, clock=clock)
        scope.dev = dev
        scope.channel(2, 1.0, 1.0)
        scope.channel(2, 1.0, 1.0)   # cached: no second write
        scope.hide(2)
        scope.channel(2, 1.0, 1.0)   # after hide the cache is gone: CH2 is switched on again
        self.assertEqual(shown, [('CHAN2', True), ('CHAN2', True)])
        self.assertIn(':CHAN2:DISP OFF', dev.writes)


class PolyEvaluation(unittest.TestCase):
    def test_both_alternating_jacks_are_checked_directly(self):
        poly = hc.es5_with_levels(next(c for c in hc.es5_gate_cases(3, 4) if c['name'] == 'poly-gates'), LEVELS, LEVELS)
        p, s = captures(poly)
        dt = hm.dt_of(p['timebase'], p['points'])
        times = [-0.05 + i * dt for i in range(p['points'])]

        def wave(starts):
            return {'times_s': times, 'voltages_v': [9.0 if any(a <= t < a + 0.15 for a in starts) else 0.0 for t in times]}
        data = {'invalid': None, 'waveforms': {'CHAN1': wave((0.0, 0.6)), 'CHAN2': wave((0.3, 0.9))}}
        ctx = dict(CTX)
        self.assertTrue(hm.evaluate(p, data, ctx)['pass'])
        self.assertTrue(hm.evaluate(s, data, ctx)['pass'])
        data['waveforms']['CHAN2'] = wave((0.3,))   # note 4 missing on jack N+1
        self.assertTrue(hm.evaluate(p, data, ctx)['pass'])
        self.assertFalse(hm.evaluate(s, data, ctx)['pass'])

    def test_gate_rows_have_their_own_verdicts(self):
        cases = [{'name': 'es5-sanity', 'status': 'pass', 'es5Jack2': 4,
                  'checks': [dict(id='high', ch=1, measured=9.0, pass_=True), dict(id='low', ch=1, measured=0.0),
                             dict(id='high-ch2', ch=2, measured=8.0), dict(id='low-ch2', ch=2, measured=0.001)]},
                 {'name': 'gate-width', 'status': 'pass', 'checks': [dict(id='w100', kind='capture', ch=1, parts=[])]},
                 {'name': 'poly-gates', 'status': 'fail', 'es5Jack2': 4,
                  'checks': [dict(id='gates', kind='capture', ch=1, parts=[]),
                             dict(id='gates-ch2', kind='capture', ch=2, parts=[], **{'pass': False}),
                             dict(id='summary', kind='summary', ch=1)]}]
        for case in cases:
            for c in case['checks']:
                c.pop('pass_', None)
                c.setdefault('pass', True)
        report = {'options': {'es5Gates': 3, 'ch2Es5': 4}, 'verdict': 'FAIL', 'started': 'now', 'cases': cases}
        with tempfile.TemporaryDirectory() as tmp:
            table = os.path.join(tmp, 'table')
            rows = hr.write_es5(tmp, report, table)
            self.assertEqual([(r['jack'], r['verdict'], r['highV'], r['lowV']) for r in rows],
                             [(3, 'PASS', 9.0, 0.0), (4, 'FAIL', 8.0, 0.001)])
            with open(table + '.json') as f:
                self.assertEqual([(r['jack'], r['verdict']) for r in json.load(f)['es5']], [(3, 'PASS'), (4, 'FAIL')])
            with open(os.path.join(tmp, 'es5-gates.md')) as f:
                md = f.read()
            ch2_part = md.split('## CH2 on gate jack 4')[1]
            self.assertIn('| poly-gates | fail |', ch2_part)
            self.assertNotIn('gate-width', ch2_part)


if __name__ == '__main__':
    unittest.main()
