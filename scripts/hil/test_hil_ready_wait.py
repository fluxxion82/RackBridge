"""run.py's readiness wait respects a pending microphone prompt (snapshot inputs.asking), with a fake clock."""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run
from test_hil_run import READY


class ClockHost:
    """next_event(timeout) over [(dt_s, event)]: advances the fake clock; None when the event is later than timeout."""

    def __init__(self, clock, script):
        self.clock, self.script = clock, list(script)

    def next_event(self, timeout):
        if not self.script:
            self.clock[0] += timeout
            return None
        dt, ev = self.script[0]
        if dt > timeout:
            self.script[0] = (dt - timeout, ev)
            self.clock[0] += timeout
            return None
        self.script.pop(0)
        self.clock[0] += dt
        return ev


def snap(asking):
    return {"ev": "snapshot", "inputs": {"asking": asking}}


class ReadyWait(unittest.TestCase):
    def wait(self, script):
        clock = [0.0]
        host = ClockHost(clock, script)
        return run.wait_ready(host, lambda: clock[0]), clock[0]

    def test_allow_at_25s_passes(self):
        ev, _ = self.wait([(1, snap(True)), (24, snap(False)), (1, READY)])
        self.assertEqual(ev["ev"], "ready")

    def test_no_prompt_times_out_at_20s(self):
        ev, t = self.wait([(30, READY)])
        self.assertIsNone(ev)
        self.assertLess(t, 21)

    def test_prompt_cleared_then_20s_again(self):
        ev, _ = self.wait([(1, snap(True)), (100, snap(False)), (19, READY)])
        self.assertEqual(ev["ev"], "ready")
        ev, _ = self.wait([(1, snap(True)), (100, snap(False)), (21, READY)])
        self.assertIsNone(ev)

    def test_prompt_forever_hits_upper_bound(self):
        ev, t = self.wait([(1, snap(True)), (100000, READY)])
        self.assertIsNone(ev)
        self.assertLessEqual(t, run.READY_WAIT_MAX_S + 1)

    def test_error_returned(self):
        ev, _ = self.wait([(1, {"ev": "error", "message": "x"})])
        self.assertEqual(ev["ev"], "error")


if __name__ == "__main__":
    unittest.main()
