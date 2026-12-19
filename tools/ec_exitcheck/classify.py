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
    ("declaration 4: no page 82", "C",
     "A 12.13: a mains component declares its power source in declaration 4; A 21 decl 4 byte 2 has 2 mains; "
     "trace (scenario 'declaration 4 says mains') sends 0xFF unknown"),
    ("aero decl 16 byte 4", "C",
     "FC 4.3 decl 16 byte 4: the number of positions (discrete); the trace's decl 19 has 2 entries, decl 16 says 5"),
    ("tire page 1: target set is 1", "C",
     "FC 2.3 rule 4 and FC 5.10 page 1 bytes 4-5: with target set = 1 the target is a value; trace sends 0xFFFF"),
    ("shifting page 2 byte 7", "C",
     "SH 5.2 page 2 byte 7: source of the current gear; gear 11 was reached by a lever tap (1), trace has 0 none"),
    ("strength page 1 byte 6", "C",
     "ST 3.6: one counted attempt with a valid MCV is eligible, loss = 0 %; page 1 byte 6 0xFE is only "
     "'no eligible attempt yet, or no set' (ST 4.2, ST 11 item 3)"),
]


def classify(where, what, exp, got):
    for key, cls, ref in RULES:
        if key in what:
            return cls, ref
    return "?", "unclassified"
