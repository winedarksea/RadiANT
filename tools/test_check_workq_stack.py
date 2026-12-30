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

00000600 <init>:
     600:\tldr\tr1, [pc, #16]\t@ (614 <init+0x14>)
     602:\tldr\tr0, [pc, #20]\t@ (618 <init+0x18>)
     604:\tbl\t700 <k_work_init_delayable>
     608:\tldr\tr0, [pc, #16]\t@ (61c <init+0x1c>)
     60a:\tbl\t700 <k_work_init_delayable>

00000700 <k_work_init_delayable>:
     700:\tbx\tlr

00000800 <tx_processor>:
     800:\tbx\tlr

00000900 <checks>:
     900:\tpush\t{r4, lr}
     902:\tbl\ta00 <assert_print>

00000a00 <assert_print>:
     a00:\tpush\t{r0, r1, r2, r3}
     a02:\tbl\t200 <radiant_ant_channel_close>
"""


class FakeElf:
    """Symbols and words of an image, without the file."""

    symbols = [("lst_fn", 0x101, 80, 2), ("leaf", 0x401, 8, 2),
               ("checks", 0x901, 8, 2), ("tx_processor", 0x801, 4, 2),
               ("weak", 0, 0, 2),
               ("tick", 0x2000, 48, 1), ("run_time_work", 0x2100, 16, 1),
               ("tx_work", 0x2200, 16, 1), ("a_struct", 0x2300, 48, 1)]
    words = {0x2004: 0x101, 0x200c: 0x100, 0x2204: 0x801, 0x2304: 0x901,
             0x614: 0x401}

    def word(self, address):
        return self.words.get(address, 0)

    def writable(self, address):
        return address >= 0x2000


class WorkqStack(unittest.TestCase):
    def setUp(self):
        self.fns = cws.parse_disassembly(DUMP)

    def test_frames(self):
        self.assertEqual({n: f.size for n, f in self.fns.items()}, {
            "lst_fn": 56, "radiant_ant_channel_close": 548,
            "notify_done.isra.0": 4, "leaf": 16, "api_sched_done": 8,
            "init": 0, "k_work_init_delayable": 0, "tx_processor": 0,
            "checks": 8, "assert_print": 16})
        self.assertTrue(self.fns["notify_done.isra.0"].pointer)
        self.assertFalse(self.fns["leaf"].pointer, "a return is no call")

    def test_deepest_path_with_a_tail_call_and_a_loop(self):
        depth, path = cws.Deepest(self.fns)("lst_fn")
        self.assertEqual(depth, 56 + 548 + 4)
        self.assertEqual(len(path), 3)

    def test_a_callback_counts(self):
        cws.add_callbacks(self.fns)
        self.assertEqual(cws.Deepest(self.fns)("lst_fn")[0],
                         56 + 548 + 4 + 8)

    def test_a_loop_gives_the_same_depth_whoever_asks_first(self):
        for first in self.fns:
            deepest = cws.Deepest(self.fns)
            deepest(first)
            self.assertEqual(deepest("notify_done.isra.0")[0], 4 + 548, first)
            self.assertEqual(deepest("lst_fn")[0], 56 + 548 + 4, first)

    def test_a_loop_with_too_many_paths_counts_every_frame(self):
        fns = {}
        for i in range(12):             # all call each other
            fns[f"f{i}"] = fn = cws.Fn()
            fn.size, fn.calls = 10, {f"f{j}" for j in range(12)}
        fns["f3"].calls.add("leaf")
        fns["leaf"] = cws.Fn()
        fns["leaf"].size = 7
        steps, cws.MAX_STEPS = cws.MAX_STEPS, 1000
        try:
            self.assertEqual(cws.Deepest(fns)("f0")[0], 12 * 10 + 7)
        finally:
            cws.MAX_STEPS = steps

    def test_a_failed_assertion_ends_the_path(self):
        cws.add_callbacks(self.fns)
        self.assertEqual(cws.Deepest(self.fns)("checks")[0], 8 + 16)

    def test_handlers(self):
        config = "CONFIG_BT_TX_PROCESSOR_THREAD=y\n"
        found, unknown, elsewhere = cws.work_handlers(FakeElf(), self.fns, config)
        # tick by its contents, leaf by the k_work_init_delayable() call; not
        # run_time_work (no handler yet) nor a_struct (its flags are no item's)
        self.assertEqual(found, {"lst_fn": "tick", "leaf": "init"})
        self.assertEqual(unknown, 1, "the second call's r1 is not known")
        self.assertEqual(elsewhere, 1)
        found, _, elsewhere = cws.work_handlers(FakeElf(), self.fns, "")
        self.assertIn("tx_processor", found, "on the system queue without its own")
        self.assertEqual(elsewhere, 0)


if __name__ == "__main__":
    unittest.main()
