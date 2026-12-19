# SPDX-License-Identifier: Apache-2.0
"""Class of each mismatch, settled after reading the spec text (see the report).

A: my own bug (none left: every one found was fixed).
B: the spec does not settle it; the trace's choice is one reading.
C: the trace contradicts clear spec text (the trace is not changed here).
"""

RULES = [
    ("RELEASE with a reserved release kind", "B",
     "A 15.3 row 0x03 admits reason 11 (not supported, a value) and 29 (invalid parameter); "
     "A 14.4 page 35 byte 1 answers a reserved action with 29; A 24.3 is silent. Trace: 11"),
    ("reason of a terminal group state", "B",
     "A 12.10 gives the group's state but not its reason/basis byte. Trace: 0 for Completed and Partial"),
    ("request present after a completed request (A 24.2/25.2", "B",
     "A 24.2/25.2 byte 4 bit 6 'request present' is never defined (FC 4.8 says 'since boot', "
     "SH 5.2 says 'outstanding'); trace clears it at completion, vector dropper.json keeps it set"),
    ("aero page 1 bit 6 request present", "C",
     "FC 4.8 page 1 byte 4 bit 6: 'a position has been requested since boot'; trace shows 0 after a completed move"),
    ("fan page 1: trace asserts 'requested'", "C",
     "FC 12.8 byte 2: requested speed is meaningful only when request present is 1; trace shows bit 6 = 0 "
     "yet checks requested = 33"),
]


def classify(where, what, exp, got):
    for key, cls, ref in RULES:
        if key in what:
            return cls, ref
    return "?", "unclassified"
