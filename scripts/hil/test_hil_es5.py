"""ES-5 mapping and gate coverage with synthetic voltages and fake hosts only."""
import contextlib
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
import hil_scope
import run
from test_hil_run import FakeScope, FakeHost, FakeDev, fake_sc, Clock, script_for, args, OWNER_LIKE, READY, DELTA0
from test_hil_verified import calibrated, reading
import test_hil_cases


def map_checks(jack):
    return [k for k in hc.es5_map_cases(jack)[1]['checks'] if k['kind'] == 'capture']


def map_wave(check, observed, extra=False, delay=0):
    spec = check['eval'][0]['es5_map']
    intervals = []
    if spec['slot'] in observed:
        for i in range(spec['slot']):
            start = 0.15 + i * spec['period'] + delay
            intervals.append((start, start + spec['pulse_width']))
        if extra:
            start = 0.15 + (spec['slot'] - 1) * spec['period'] + 0.07 + delay
            intervals.append((start, start + 0.02))
    dt = hm.dt_of(check['timebase'], check.get('points', hm.POINTS))
    times = [-0.1 + i * dt for i in range(check.get('points', hm.POINTS))]
    volts = [9.0 if any(a <= t < b for a, b in intervals) else 0.0 for t in times]
    return {'waveforms': {'CHAN1': {'times_s': times, 'voltages_v': volts, 'invalid': None}}}


def map_results(jack, observed, extra=False, delay=0):
    return [dict(hm.evaluate(check, map_wave(check, observed, extra, delay),
                             {'rate': 44100, 'render_order': 'after-host'}), kind='capture', id=check['id'])
            for check in map_checks(jack)]


class Map(unittest.TestCase):
    def test_generation_for_all_jacks(self):
        for jack in range(1, 9):
            cases = hc.es5_map_cases(jack)
            self.assertEqual([c['name'] for c in cases], ['es5-sanity', 'es5-map'])
            self.assertTrue(cases[0]['fatal'])
            self.assertFalse(cases[1]['fatal'])
            self.assertEqual(hc.validate(cases, False)[0], [])
            for c in cases:
                self.assertEqual(c['config'], {})   # M7 Task 22: neither removeModules nor output trims
                envs = [c['envelope']] + [e['state'] for e in c['timeline'] if 'state' in e]
                self.assertTrue(all(p.startswith('es5.gate') for env in envs for p in hc.payload_ports(env)))
            checks = map_checks(jack)
            self.assertEqual(len(checks), 8)
            self.assertEqual(sum(1 for e in cases[1]['timeline'] if e.get('midi', [0])[0] == 0x90), 36)
            for gate, check in enumerate(checks, 1):
                spec = check['eval'][0]['es5_map']
                self.assertEqual((spec['jack'], spec['slot']), (jack, gate))
                self.assertGreaterEqual(spec['pulse_width'] / hm.dt_of(check['timebase']), 5)
                self.assertTrue(check['force_trigger'])
                pulse_ms = [(e['t_ms'], e['midi']) for e in cases[1]['timeline'] if 'midi' in e
                            and spec['first_ms'] <= e['t_ms'] <= spec['last_ms']]
                self.assertEqual(sum(m[0] == 0x90 for _, m in pulse_ms), gate)
                marks = {e['mark']: e['t_ms'] for e in cases[1]['timeline'] if 'mark' in e}
                self.assertFalse(any(marks[check['arm']] <= e['t_ms'] <= marks[check['read']]
                                     for e in cases[1]['timeline'] if 'state' in e))

    def test_correct_counts_and_widths(self):
        for jack in range(1, 9):
            results = map_results(jack, {jack}, delay=0.003)
            self.assertTrue(all(r['pass'] for r in results), results)
            measured = [r['parts'][0]['measured'] for r in results]
            self.assertEqual([m['count'] for m in measured], [n if n == jack else 0 for n in range(1, 9)])
            widths = measured[jack - 1]['widths']
            self.assertEqual(len(widths), jack)
            self.assertLessEqual(abs(measured[jack - 1]['widthError']), results[jack - 1]['parts'][0]['tol'])

    def test_swapped_jack_and_extra_pulse(self):
        for observed, extra, expected_count in (({4}, False, 4), ({3}, True, 4)):
            results = map_results(3, observed, extra)
            self.assertFalse(all(r['pass'] for r in results), results)
            actual = next(iter(observed))
            r = results[actual - 1]
            self.assertEqual(r['parts'][0]['measured']['count'], expected_count)
            self.assertIn('slot %d: %d pulses' % (actual, expected_count), r['note'])

    def test_silent_capture_must_cover_stimulus(self):
        check = map_checks(3)[0]
        data = map_wave(check, set())
        data.update(force_start_ns=1000000000, force_end_ns=1100000000, stimulusWindow=[1200000000, 1900000000])
        self.assertTrue(hm.evaluate(check, data, {'render_order': 'after-host'})['pass'])
        data['stimulusWindow'][-1] = 2200000000
        self.assertIsNone(hm.evaluate(check, data, {'render_order': 'after-host'})['pass'])
        self.assertIn('not fully on screen', hm.evaluate(check, data, {'render_order': 'after-host'})['note'])

    def test_wrong_width_or_incomplete_pulse_fails(self):
        check = map_checks(1)[0]
        data = map_wave(check, {1})
        wf = data['waveforms']['CHAN1']
        wf['voltages_v'] = [9 if 0.15 <= t < 0.22 else 0 for t in wf['times_s']]
        self.assertFalse(hm.evaluate(check, data, {'render_order': 'after-host'})['pass'])
        wf['voltages_v'][-1] = 9
        self.assertIn('incomplete pulse', hm.evaluate(check, data, {'render_order': 'after-host'})['note'])

    def test_forced_capture_command_and_full_runner(self):
        dev, clock = FakeDev(['WAIT']), Clock()
        scope = hil_scope.Scope(sc=fake_sc(dev), sleep=clock.sleep, clock=clock)
        scope.dev = dev
        scope.force_trigger()
        self.assertEqual(dev.writes, [':TFOR'])
        cases = hc.es5_map_cases(3)
        checks = map_checks(3)

        class MapScope(FakeScope):
            clock_ns, slot = 0, 0

            def force_trigger(self):
                self.slot += 1
                self.clock_ns += 20000000
                self.log.append(('force', self.slot))

            def waveform(self, ch, tb=None, points=hm.POINTS):
                return map_wave(checks[self.slot - 1], {3})['waveforms']['CHAN1']

        class MapHost(FakeHost):
            def _pop(self):
                ev = super()._pop()
                if ev:
                    self.scope.clock_ns = ev['t_ns']
                return ev

        events = [dict(READY)]
        for slot, check in enumerate(checks, 1):
            spec, epoch = check['eval'][0]['es5_map'], slot * 2000000000
            events.append(dict(ev='mark', label=check['arm'], wait=True, t_ns=epoch))
            for e in cases[1]['timeline']:
                if 'midi' in e and spec['first_ms'] <= e['t_ms'] <= spec['last_ms']:
                    events.append(dict(ev='midi', t_ms=e['t_ms'], bytes=e['midi'],
                                       t_ns=epoch + 150000000 + (e['t_ms'] - spec['first_ms']) * 1000000))
            events.append(dict(ev='mark', label=check['read'], wait=True, t_ns=epoch + 1000000000))
        events.append(dict(ev='done', t_ns=18000000000, skips=0, delta=DELTA0, final={}))
        with tempfile.TemporaryDirectory() as tmp, patch.object(run, 'preflight'), \
                patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE), \
                contextlib.redirect_stdout(io.StringIO()):
            log = []
            scope = MapScope(log, {'high': 9, 'low': 0.002})
            scripts = iter([script_for(cases[0]), events])
            factory = lambda: MapHost(log, next(scripts), scope)
            with patch.object(run, 'make_runner', side_effect=lambda s, h, a, o, f: run.CaseRunner(
                    s, h, a, o, foreign=f, now_ns=lambda: s.clock_ns)):
                self.assertEqual(run.real_run(args(es5_map=3), cases, tmp, scope=scope, host_factory=factory), 0)
            with open(os.path.join(tmp, 'es5-map.json')) as f:
                row = json.load(f)
            self.assertEqual(row['slotCounts'], [0, 0, 3, 0, 0, 0, 0, 0])
            self.assertEqual(row['mapped'], 3)
            for slot in range(1, 9):
                self.assertLess(log.index(('force', slot)), log.index(('resume', 'arm%d' % slot)))
            with open(os.path.join(tmp, 'es5-map', 'captures.json')) as f:
                data = json.load(f)
            self.assertTrue(all('stimulusWindow' in cap for cap in data.values()))

    def test_sanity_threshold_and_low(self):
        checks = hc.es5_map_cases(3)[0]['checks']
        hi = next(k for k in checks if k.get('es5_high'))
        lo = next(k for k in checks if k['id'] == 'low')
        self.assertTrue(hm.evaluate(hi, reading(9.0, 5, 0))['pass'])
        self.assertFalse(hm.evaluate(hi, reading(1.9, 5, 0))['pass'])
        self.assertTrue(hm.evaluate(lo, reading(0.002, 0.05, 0))['pass'])
        self.assertFalse(hm.evaluate(lo, reading(0.1, 0.05, 0))['pass'])

    def test_no_signal_is_fatal_before_map(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(run, 'preflight'), \
                patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE):
            log, cases = [], hc.es5_map_cases(3)
            scope = FakeScope(log, {'high': 0, 'low': 0})
            code = run.real_run(args(es5_map=3), cases, tmp, scope=scope,
                                host_factory=lambda: FakeHost(log, script_for(cases[0]), scope))
            self.assertEqual(code, 4)
            with open(os.path.join(tmp, 'es5-map.json')) as f:
                report = json.load(f)
            self.assertIn('jack 3', report['abort'])
            self.assertNotIn(('start', 'es5-map'), log)


class Gates(unittest.TestCase):
    def test_seed_preserves_es5_and_output7(self):
        owner = dict(OWNER_LIKE, es8OutScale=[0.97] * 8, es8OutOffset=[0.01] * 8)
        with tempfile.TemporaryDirectory() as tmp:
            for jack in range(1, 9):
                for case in hc.es5_map_cases(jack) + hc.es5_gate_cases(jack):
                    cfg = hil_host.seed_config(case, tmp, owner=owner)
                    # M7 Task 22: the owner's migrated studio as it is: the ES-5 module on out 7/8, every trim by name.
                    self.assertEqual(cfg, dict(hil_host.v3_config(owner), trimMs=0.0))
                    self.assertEqual([m['id'] for m in cfg['modules']], ['es8', 'es5'])
                    self.assertEqual(cfg['modules'][0]['outs'], owner['es8OutDeviceChannels'])
                    self.assertEqual(cfg['outputTrims']['es8.out7'], {'scale': 0.97, 'offset': 0.01})

    def test_retargeting_and_capture_relative_policy(self):
        wanted = ['es5-sanity', 'gate-level', 'gate-width', 'retrigger', 'legato', 'poly-gates',
                  'clock-rate', 'clock-run', 'clock-reset']
        for jack in range(1, 9):
            cases = hc.es5_gate_cases(jack)
            self.assertEqual([c['name'] for c in cases], wanted)
            self.assertEqual(hc.validate(cases, False)[0], [])
            for c in cases:
                self.assertEqual(c['timing_policy'], 'capture-relative; mark-relative latency informational')
                ports = hc.payload_ports(c['envelope'])
                self.assertIn('es5.gate%d' % jack, ports)
                self.assertTrue(all(p.startswith('es5.gate') for p in ports))
                for check in c['checks']:
                    if check['kind'] == 'capture':
                        self.assertEqual((check['scale'], check['offset']), (2.0, -5.0))
                        self.assertFalse(any('order' in ev or 'mark_time' in ev for ev in check['eval']))
            poly = next(c for c in cases if c['name'] == 'poly-gates')
            self.assertEqual(len(set(hc.payload_ports(poly['envelope']))), 2)
            legato = next(c for c in cases if c['name'] == 'legato')
            self.assertEqual(legato['checks'][0]['eval'][0]['above'], hm.GATE_LEVEL)


class CliAndReports(unittest.TestCase):
    def test_refusals(self):
        for mode in ('--es5-map', '--es5-gates'):
            for args_ in ([mode, '0'], [mode, '9'], [mode, '3', '--ch2'], [mode, '3', '--case', 'gate'],
                          [mode, '3', '--survey', '2'], ['--es5-map', '3', '--es5-gates', '1']):
                with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    run.parse_args(args_)
        self.assertEqual(run.parse_args(['--es5-map', '3', '--survey-table', '/tmp/es5']).es5_map, 3)

    def test_enabled_precondition_and_dry_runs(self):
        for mode in ('--es5-map', '--es5-gates'):
            # M7 Task 22: the owner's studio has no ES-5 module (a v2 file with es5Enabled false, or a v3 studio without).
            topo = test_hil_cases.topology_a()
            no_es5 = dict(topo, modules=[m for m in topo['modules'] if m['id'] != 'es5'])
            for owner in ({'es5Enabled': False}, no_es5):
                with tempfile.TemporaryDirectory() as tmp, patch.object(hil_host, 'read_owner_config', return_value=owner), \
                        contextlib.redirect_stderr(io.StringIO()) as err:
                    self.assertEqual(run.main([mode, '3', '--dry-run', '--out', tmp]), 2)
                    self.assertIn('no es5 module', err.getvalue())
            with tempfile.TemporaryDirectory() as tmp, patch.object(hil_host, 'read_owner_config', return_value=OWNER_LIKE), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(run.main([mode, '3', '--dry-run', '--out', tmp, '--rb-hil', '/missing']), 0)
                with open(os.path.join(tmp, 'hil-report.json')) as f:
                    report = json.load(f)
                self.assertEqual(report['transfers'], {})
                self.assertEqual(report['es5']['es8Transfer'], 'omitted')
                self.assertFalse(report['es5']['markRelativeLatencyVerdict'])
                self.assertFalse(any(c['name'] in ('probe', 'transfer') for c in report['cases']))
                with open(os.path.join(tmp, 'hil-report.md')) as f:
                    self.assertIn('ES-8 probe and transfer omitted', f.read())
                self.assertTrue(os.path.isfile(os.path.join(tmp, mode[2:] + '.json')))

    def test_map_report_and_table_preserve_es8_rows(self):
        results = map_results(3, {3})
        cases = [{'name': 'es5-sanity', 'checks': [dict(id='high', measured=9.0), dict(id='low', measured=0.002)]},
                 {'name': 'es5-map', 'checks': results}]
        report = {'options': {'es5Map': 3}, 'verdict': 'PASS', 'started': 'now', 'cases': cases}
        with tempfile.TemporaryDirectory() as tmp:
            table = os.path.join(tmp, 'table')
            tr = calibrated()
            es8 = dict(tr, output=1, mode='survey', suggestedTrim=hr.suggest_trim(tr))
            hr.merge_survey_table(table, es8)
            row = hr.write_es5(tmp, report, table)
            self.assertEqual(row['mapped'], 3)
            self.assertEqual(row['highV'], 9.0)
            self.assertEqual(row['lowV'], 0.002)
            hr.merge_survey_table(table, es8)
            with open(table + '.json') as f:
                saved = json.load(f)
            self.assertEqual(len(saved['outputs']), 1)
            self.assertEqual(len(saved['es5']), 1)
            self.assertEqual(saved['es5'][0]['jack'], 3)
            with open(table + '.md') as f:
                self.assertIn('ES-5', f.read())
            report['options']['dryRun'] = True
            hr.write_es5(tmp, report, table)
            with open(table + '.json') as f:
                self.assertEqual(json.load(f)['es5'][0], row)

    def test_table_replaces_same_jack_mode_and_keeps_gate_rows(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = os.path.join(tmp, 'table.json')
            row = dict(jack=3, mode='es5-map', mapped=3, highV=9, lowV=0.002, widthError=0.0001,
                       slotCounts=[0, 0, 3, 0, 0, 0, 0, 0], verdict='PASS')
            for entry in (row, dict(row, jack=4), dict(row, mode='es5-gates'), dict(row, mapped=4, verdict='FAIL')):
                hr.merge_survey_table(table, entry)
            with open(table) as f:
                rows = json.load(f)['es5']
            self.assertEqual(len(rows), 3)
            self.assertEqual(next(r for r in rows if (r['jack'], r['mode']) == (3, 'es5-map'))['mapped'], 4)


if __name__ == '__main__':
    unittest.main()
