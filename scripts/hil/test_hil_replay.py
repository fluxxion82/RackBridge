"""Replay every original run6 check, preserving its actual scope settings and waveform samples.

Run6 predates the new consistency references and narrow swing captures. For the purpose of checking the tighter
formulas, the original V/div settings are assumed verified here, never in production. This is not evidence that the new physical reference
settings passed. The originals remain available in the owner's run6 scratch directory.
"""
import gzip
import json
import os
import sys
import types
import unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import hil_measure as hm
import run


class Replay(unittest.TestCase):
    def test_run6_all_original_checks(self):
        with gzip.open(os.path.join(os.path.dirname(__file__), 'fixtures', 'run6.json.gz'), 'rt') as f:
            fixture = json.load(f)
        refs = next(c['readings'] for c in fixture['cases'] if c['case']['name'] == 'transfer')
        by_label = {r['label']: r for r in refs}
        tr = hm.transfer(by_label['minus5'], by_label['plus5'], by_label['zero'])
        tr['verified'] = True  # Replay assumptions only; physical consistency checks are tested separately.
        tr['verified_scales'] = sorted({k['scale'] for c in fixture['cases'] for k in c['case']['checks']
                                        if k['kind'] in ('dc', 'dc_rel', 'fit')})
        h = fixture['host']
        ctx = {'rate': h['rate'], 'buffer': h['bufferFrames'], 'render_order': h['renderOrder'], 'transfers': {'1': tr}}
        runner = run.CaseRunner(None, None, types.SimpleNamespace(), '/unused')
        for c in fixture['cases']:
            runner.readings.update({tuple(r['key']): r for r in c['readings']})
        total = 0
        for c in fixture['cases']:
            case = c['case']
            use_ctx = dict(ctx, transfers={}) if case['name'] in ('probe', 'transfer') else ctx
            checks = runner.evaluate(case, {'captures': c['captures'], 'skips': c['skips'], 'done': c['done']},
                                     c['exit'], use_ctx)
            for check in checks:
                self.assertIs(check['pass'], True, '%s/%s: %s' % (case['name'], check['id'], check))
            total += len(checks)
        self.assertEqual(len(fixture['cases']), 26)
        self.assertEqual(total, 148)


if __name__ == '__main__':
    unittest.main()
