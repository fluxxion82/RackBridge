"""Scope layer for the hardware test rig (docs/plans/2026-10-28-hil-rig.md, Task 6). Stub until Task 6."""


class ScopeBusy(Exception):
    pass


class ScopeMissing(Exception):
    pass


class Scope:
    def open(self):
        raise ScopeMissing("the scope layer is not implemented yet (Task 6)")
