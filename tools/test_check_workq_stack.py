# SPDX-License-Identifier: Apache-2.0

"""scripts/check_workq_stack.py: frames, the deepest path and pointer calls.

Run: python tools/test_check_workq_stack.py
"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))

import check_workq_stack as cws  # noqa: E402

DUMP = """
00000100 <lst_fn>:
     100:\tpush\t{r4, r5, r6, lr}
     102:\tsub\tsp, #40\t@ 0x28
     104:\tbl\t200 <radiant_ant_channel_close>
     108:\tbeq.n\t104 <lst_fn+0x4>
     10a:\tbl\t400 <leaf>

00000200 <radiant_ant_channel_close>:
     200:\tstmdb\tsp!, {r4, r5, r6, r7, r8, r9, sl, fp, lr}
     204:\tsub.w\tsp, sp, #512\t@ 0x200
     208:\tb.w\t300 <notify_done.isra.0>

00000300 <notify_done.isra.0>:
     300:\tstr.w\tlr, [sp, #-4]!
     304:\tblx\tr3
     306:\tbl\t200 <radiant_ant_channel_close>

00000400 <leaf>:
     400:\tvpush\t{d8-d9}
     404:\tbx\tlr

00000500 <api_sched_done>:
     500:\tpush\t{r4, lr}
     502:\tbx\tlr
"""


class WorkqStack(unittest.TestCase):
    def setUp(self):
        self.fns = cws.parse_disassembly(DUMP)

    def test_frames(self):
        self.assertEqual({n: f.size for n, f in self.fns.items()}, {
            "lst_fn": 56, "radiant_ant_channel_close": 548,
            "notify_done.isra.0": 4, "leaf": 16, "api_sched_done": 8})
        self.assertTrue(self.fns["notify_done.isra.0"].pointer)
        self.assertFalse(self.fns["leaf"].pointer, "a return is no call")

    def test_deepest_path_with_a_tail_call_and_a_loop(self):
        depth, path = cws.deepest(self.fns, "lst_fn", {})
        self.assertEqual(depth, 56 + 548 + 4)
        self.assertEqual(len(path), 3)

    def test_a_callback_counts(self):
        cws.add_callbacks(self.fns)
        self.assertEqual(cws.deepest(self.fns, "lst_fn", {})[0],
                         56 + 548 + 4 + 8)


if __name__ == "__main__":
    unittest.main()
