"""Per-V/div verification and absolute checks of the owner's trim."""
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest.mock import patch
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_cases as hc
import hil_measure as hm
import hil_report as hr
import hil_host
import run
from test_hil_verified import reading


def base():
    return hm.transfer(reading(-4.803, o=5), reading(4.747, o=-5), reading(-0.028, 0.05))


class Settings(unittest.TestCase):
    def test_repeatability_miss_falls_back_only_at_that_scale(self):
        tr = base()
        tr = hm.verify_transfer(tr, [(0.5, reading(0.4495 + 0.02, 0.05, -0.5)),
                                     (1.5, reading(1.4045, 0.2, -1.5))])
        self.assertFalse(hm.scale_verified(tr, 0.05))
        self.assertTrue(hm.scale_verified(tr, 0.2))
        self.assertFalse(hm.scale_verified(tr, 1))
        self.assertEqual(tr['consistency'][0]['mode'], 'datasheet')
        self.assertAlmostEqual(hm.tol_dc_abs_level(0.5, 0.05, -0.5, tr=tr),
                               hm.tol_dc_abs(0.05, -0.5) + hm.transfer_uncertainty(0.5, tr))
        self.assertLess(hm.tol_dc_abs_level(0.5, 0.2, -0.5, tr=tr), hm.tol_dc_abs(0.2, -0.5))
        with tempfile.TemporaryDirectory() as tmp:
            hr.write(tmp, {'cases': [], 'transfers': {'1': tr}})
            with open(os.path.join(tmp, 'hil-report.md')) as f:
                text = f.read()
            self.assertIn('CH1', text)
            self.assertIn('0.05', text)
            self.assertIn('datasheet', text)

    def test_consistency_allows_zero_and_reference_errors_together(self):
        # True chain g=0.955, b=-0.028 V. The fine zero reads 3 mV high, the 20 mV/div reference 10 mV low.
        zero = reading(-0.028 + 0.003, 0.05, 0)
        ref = reading(0.955 * 0.2 - 0.028 - 0.010, 0.02, -0.2)
        self.assertFalse(hm.clipped(zero['value'], zero['value'], zero['scale'], zero['offset']))
        self.assertFalse(hm.clipped(ref['value'], ref['value'], ref['scale'], ref['offset']))
        tr = hm.transfer(reading(-4.803, o=5), reading(4.747, o=-5), zero)
        result = hm.verify_transfer(tr, [(0.2, ref)])
        check = result['consistency'][0]
        self.assertAlmostEqual(check['residual'], -0.013)
        self.assertAlmostEqual(check['datasheetTol'], 0.0116)
        self.assertAlmostEqual(check['abortTol'], 0.0116 + hm.transfer_uncertainty(0.2, tr) + hm.tol_dc_abs(0.05, 0))
        self.assertEqual(check['mode'], 'datasheet')
        self.assertFalse(hm.scale_verified(result, 0.02))

    def test_consistency_abort_budget_is_fixed_and_includes_zero_datasheet(self):
        for k in (0.1, 1, 10):
            tr = hm.transfer(reading(-4.803, o=5), reading(4.747, o=-5), reading(-0.025, 0.05, 0), k=k)
            expected = 0.955 * 0.2 - 0.025
            budget = hm.tol_dc_abs(0.02, -0.2) + hm.transfer_uncertainty(0.2, tr) + hm.tol_dc_abs(0.05, 0)
            # This residual requires the zero reading's own datasheet allowance, beyond repeatability U(e).
            result = hm.verify_transfer(tr, [(0.2, reading(expected - 0.030, 0.02, -0.2))])
            self.assertEqual(result['consistency'][0]['mode'], 'datasheet')
            self.assertAlmostEqual(result['consistency'][0]['abortTol'], budget)
            bad = reading(expected - budget - 0.001, 0.02, -0.2)
            self.assertFalse(hm.clipped(bad['value'], bad['value'], bad['scale'], bad['offset']))
            with self.assertRaisesRegex(ValueError, 'abort budget'):
                hm.verify_transfer(tr, [(0.2, bad)])

    def test_outside_abort_budget_or_invalid_aborts(self):
        for r in (reading(0.4495 + 0.06, 0.05, -0.5), dict(reading(0.4495, 0.05, -0.5), invalid='clipped')):
            with self.assertRaisesRegex(ValueError, '0.05 V/div'):
                hm.verify_transfer(base(), [(0.5, r)])

    def test_references_follow_selected_cases_and_channels(self):
        for ch2 in (False, True):
            cases = hc.all_cases(ch2, {})
            transfer = next(c for c in cases if c['name'] == 'transfer')
            required = {}
            for c in cases:
                if 'ch2' in c['needs'] and not ch2:
                    continue
                for k in c['checks']:
                    if k['kind'] in ('dc', 'dc_rel', 'fit') and not k.get('consistency_reference'):
                        required.setdefault(k['ch'], set()).add(k['scale'])
            for ch, scales in required.items():
                refs = [k for k in transfer['checks'] if k.get('consistency_reference') and k['ch'] == ch]
                self.assertEqual({k['scale'] for k in refs}, scales)
                self.assertEqual(len(refs), len(scales))
                for k in refs:
                    self.assertTrue(hm.offset_in_range(k['scale'], k['offset']))
            selected = hc.prepare_transfers([c for c in cases if c['name'] in ('probe', 'transfer', 'swing', 'pitch-step')], ch2)
            refs = [k for c in selected if c['name'] == 'transfer' for k in c['checks'] if k.get('consistency_reference')]
            self.assertEqual({k['scale'] for k in refs if k['ch'] == 1}, {0.05, 0.5, 1.0, 5.0})

    def test_reference_collection_does_not_add_an_absolute_gain_guard(self):
        tr = hm.transfer(reading(-5.26), reading(5.44), reading(0.09, 0.05))
        r = reading(7.24, 5, -5)
        tr = hm.verify_transfer(tr, [(5, r)])
        self.assertFalse(hm.scale_verified(tr, 5))
        c = hc.dc('reference', 'at', 5, mode='fixed', scale=5, offset=-5, consistency_reference=True)
        # The fixed consistency guard accepts this datasheet-sized error. A nominal-level check must not veto it.
        for k in (0.1, 1, 10):
            self.assertTrue(hm.evaluate(c, r, {'tol_scale': k})['pass'])

    def test_fit_requires_every_point_scale(self):
        tr = hm.verify_transfer(base(), [(1.5, reading(1.4045, 0.2, -1.5))])
        c = hc.fit_check('fit', [('a', -1, -1), ('b', 0, 0), ('c', 1, 1)], 0.2, 0)
        data = {label: reading(0.955 * 1.025 * x - 0.028, 0.2, 0) for label, x, _ in c['points']}
        ctx = {'transfers': {'1': tr}}
        self.assertFalse(hm.evaluate(c, data, ctx)['pass'])
        data['a']['scale'] = 1.0
        self.assertTrue(hm.evaluate(c, data, ctx)['pass'])
        ctx['transfers'] = {'2': tr}  # CH1 has no demonstrated setting.
        self.assertTrue(hm.evaluate(c, data, ctx)['pass'])

    def test_swing_window_covers_ten_volts(self):
        tr = hm.transfer(reading(-5), reading(5), reading(0, 0.05))
        tr = hm.verify_transfer(tr, [(5, reading(5, 1, -5))])
        for e in (-10, 10):
            c = hc.dc('swing', 'at', e)
            self.assertEqual(c['scale'], 1)
            self.assertEqual(c['offset'], -8.5 if e > 0 else 8.5)
            self.assertFalse(hm.clipped(e, e, c['scale'], c['offset']))
            r = hm.evaluate(c, reading(e, c['scale'], c['offset']), {'transfers': {'1': tr}})
            self.assertTrue(r['pass'], r)
            self.assertGreaterEqual(r['bounds']['lower'], 7.19)


OWNER_TRIMS = {'es8.out%d' % n: {'scale': 1.047, 'offset': 0.003} for n in range(1, 9)}


class CheckTrim(unittest.TestCase):
    def test_check_trim_keeps_owner_values_and_uses_pm5(self):
        owner = {'es8OutScale': [1.047] * 8, 'es8OutOffset': [0.003] * 8, 'es5Enabled': True}
        for output in range(1, 9):
            cases = hc.survey_cases(output, check_trim=True)
            self.assertEqual([c['name'] for c in cases], ['probe', 'transfer', 'check-trim'])
            for c in cases:
                cfg = hil_host.effective_config(owner, c['config'])
                # M7 Task 22: the owner's trims by name, untouched; output 7 releases the ES-5 module (its data pair).
                self.assertEqual(cfg['outputTrims'], OWNER_TRIMS)
                self.assertEqual([m['id'] for m in cfg['modules']], ['es8'] if output == 7 else ['es8', 'es5'])
            case = cases[-1]
            self.assertEqual(case['envelope']['cv']['slots'][0]['range'], 'pm5')
            self.assertEqual([k['expect'] for k in case['checks'] if k['kind'] == 'dc'], [-5, 0, 5])
            self.assertEqual([e['param']['value'] for e in case['timeline'] if 'param' in e], [0, 50, 100])

    def test_trim_is_absolute_and_prints_error_and_tolerance(self):
        tr = hm.verify_transfer(base(), [(2.5, reading(2.3595, 0.5, -2.5)), (0.5, reading(0.4495, 0.05, -0.5))])
        c = next(k for k in hc.survey_cases(2, check_trim=True)[-1]['checks'] if k.get('expect') == 5)
        ctx = {'transfers': {'1': tr}}
        r = hm.evaluate(c, reading(4.747, c['scale'], c['offset']), ctx)
        self.assertFalse(r['pass'], r)  # Normalising by g,b would hide this missing trim.
        self.assertEqual(r['expected'], 5)
        self.assertAlmostEqual(r['tol'], 0.147)
        r = hm.evaluate(c, reading(5.01, c['scale'], c['offset']), ctx)
        self.assertTrue(r['pass'], r)
        self.assertIn('error', r['note'])
        self.assertIn('tolerance', r['note'])

    def test_calibrate_values_and_fit_from_typed_readings(self):
        trim = hr.suggest_trim(base())
        self.assertAlmostEqual(trim['vPlus'], 4.747)
        self.assertAlmostEqual(trim['vMinus'], -4.803)
        self.assertAlmostEqual(trim['scale'], 10 / (trim['vPlus'] - trim['vMinus']))
        self.assertAlmostEqual(trim['offset'], -(trim['vPlus'] + trim['vMinus']) / 2 * trim['scale'] / 10)

    def test_fit_display_uses_the_three_decimal_inputs(self):
        tr = dict(base(), g=0.955271, b=-0.010167)
        t = hr.suggest_trim(tr)
        vp, vm = float("%.3f" % (5 * tr['g'] + tr['b'])), float("%.3f" % (-5 * tr['g'] + tr['b']))
        self.assertEqual(t['vPlus'], vp)
        self.assertEqual(t['vMinus'], vm)
        self.assertAlmostEqual(t['scale'], 10 / (vp - vm))
        self.assertAlmostEqual(t['offsetMv'], -(vp + vm) / 2 * t['scale'] * 1000)

    def test_pipeline_reports_seeded_trim_and_does_not_normalise(self):
        from test_hil_run import FakeScope, FakeHost, script_for, args
        import json
        for value, expected_exit in ((5.01, 0), (4.747, 1)):
            with tempfile.TemporaryDirectory() as tmp:
                cases = hc.survey_cases(7, check_trim=True)
                owner = {'es8OutScale': [1.047] * 8, 'es8OutOffset': [0.003] * 8, 'es5Enabled': True}
                levels = {k['at']: k['expect'] for k in cases[1]['checks'] if k['kind'] == 'dc'}
                levels.update({'plus5': 5, 'trim-minus5': -5, 'trim-zero': 0, 'trim-plus5': value})
                log, scripts = [], iter(cases)
                scope = FakeScope(log, levels)
                with patch.object(run, 'preflight'), patch.object(hil_host, 'read_owner_config', return_value=owner), \
                        contextlib.redirect_stdout(io.StringIO()) as stdout:
                    code = run.real_run(args(survey=7, check_trim=True, survey_table=os.path.join(tmp, 'table')),
                                        cases, tmp, scope=scope,
                                        host_factory=lambda: FakeHost(log, script_for(next(scripts)), scope))
                self.assertEqual(code, expected_exit)
                self.assertIn('tolerance', stdout.getvalue())
                with open(os.path.join(tmp, 'survey.json')) as f:
                    row = json.load(f)
                self.assertEqual(row['mode'], 'check-trim')
                self.assertEqual(row['outputTrim']['scale'], 1.047)
                self.assertEqual(row['outputTrim']['offset'], 0.003)
                c = row['trimChecks'][-1]
                self.assertEqual(c['nominal'], 5)
                self.assertAlmostEqual(c['error'], value - 5)
                self.assertAlmostEqual(c['tolerance'], 0.147)
                with open(os.path.join(tmp, 'table.json')) as f:
                    self.assertEqual(json.load(f)['outputs'][0]['verdict'], row['verdict'])
                with open(os.path.join(tmp, 'check-trim', 'config', 'config.json')) as f:
                    cfg = json.load(f)
                self.assertEqual(cfg['version'], 4)
                self.assertEqual(cfg['outputTrims'], OWNER_TRIMS)
                self.assertEqual([m['id'] for m in cfg['modules']], ['es8'])

    def test_legacy_survey_table_migrates_without_losing_measurements(self):
        import json
        with tempfile.TemporaryDirectory() as tmp:
            old = dict(base(), output=2, clip_levels={'positive': 8.36, 'negative': -7.77},
                       started='old', suggestedTrim={'scale': 1 / 0.955})
            path = os.path.join(tmp, 'table')
            with open(path + '.json', 'w') as f:
                json.dump({'schema': 1, 'outputs': [old]}, f)
            report = {'transfers': {'1': base()}, 'options': {'survey': 2, 'checkTrim': True},
                      'verdict': 'FAIL', 'started': 'new', 'cases': [{'name': 'check-trim', 'checks': [
                          {'kind': 'dc', 'expected': 5, 'measured': 4.747, 'tol': 0.147, 'pass': False}]}]}
            hr.write_survey(tmp, report, path)
            with open(path + '.json') as f:
                rows = json.load(f)['outputs']
            survey = next(r for r in rows if r['mode'] == 'survey')
            self.assertEqual(survey['g'], old['g'])
            self.assertEqual(survey['clip_levels'], old['clip_levels'])
            self.assertAlmostEqual(survey['suggestedTrim']['vPlus'], 4.747)
            self.assertEqual(len(rows), 2)

    def test_check_trim_requires_survey(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            run.parse_args(['--check-trim'])

    def test_table_keeps_survey_and_trim_check_rows(self):
        with tempfile.TemporaryDirectory() as tmp:
            table = os.path.join(tmp, 'rows')
            report = {'transfers': {'1': base()}, 'options': {'survey': 2}, 'verdict': 'PASS', 'started': 'now'}
            hr.write_survey(tmp, report, table)
            report['options']['checkTrim'] = True
            report['cases'] = [{'name': 'check-trim', 'outputTrim': {'scale': 1.047, 'offset': 0.003}, 'checks': [
                {'kind': 'dc', 'expected': 5, 'measured': 5.01, 'tol': 0.147, 'pass': True, 'scope': {'scale': 0.5, 'offset': -5}}]}]
            row = hr.write_survey(tmp, report, table)
            self.assertEqual(row['mode'], 'check-trim')
            self.assertAlmostEqual(row['trimChecks'][0]['error'], 0.01)
            with open(table + '.json') as f:
                import json
                rows = json.load(f)['outputs']
            self.assertEqual({r['mode'] for r in rows}, {'survey', 'check-trim'})
            with open(os.path.join(tmp, 'survey.md')) as f:
                self.assertIn('tolerance', f.read())
            report['options']['checkTrim'] = False
            row = hr.write_survey(tmp, report, table)
            with open(os.path.join(tmp, 'survey.md')) as f:
                md = f.read()
            self.assertIn('V+ 4.747 V', md)
            self.assertIn('V- -4.803 V', md)
            self.assertIn('Fit', md)
            self.assertNotIn('Enter Scale', md)


if __name__ == '__main__':
    unittest.main()
