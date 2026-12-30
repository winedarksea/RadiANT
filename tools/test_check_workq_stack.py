# SPDX-License-Identifier: Apache-2.0

"""scripts/check_workq_stack.py: frames, the deepest path, pointer calls, and
that the code of a closed library is never given to the disassembler.

Run: python tools/test_check_workq_stack.py
"""

import contextlib
import io
import struct
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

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


def make_elf(sections, symbols):
    """A little-endian ELF32 file. sections: (name, flags, address, bytes),
    symbols: (name, address, size, kind)."""
    strings = b"\0"
    table = bytes(16)
    for name, value, size, kind in symbols:
        table += struct.pack("<IIIBBH", len(strings), value, size, kind, 0, 1)
        strings += name.encode() + b"\0"
    parts = [(name, 1, flags, address, data, 0) for name, flags, address, data in sections]
    parts += [(".symtab", 2, 0, 0, table, len(parts) + 2), (".strtab", 3, 0, 0, strings, 0)]
    names = b"\0" + b"".join(p[0].encode() + b"\0" for p in parts) + b".shstrtab\0"
    parts.append((".shstrtab", 3, 0, 0, names, 0))
    body, headers = b"", bytes(40)
    for name, kind, flags, address, data, link in parts:
        headers += struct.pack("<10I", names.index(name.encode() + b"\0"), kind, flags,
                               address, 52 + len(body), len(data), link, 0, 4, 0)
        body += data
    return (b"\x7fELF\x01\x01" + bytes(26) + struct.pack("<I", 52 + len(body)) +
            bytes(10) + struct.pack("<HHH", 40, len(parts) + 1, len(parts)) + body + headers)


class ClosedCode(unittest.TestCase):
    """An image of 0x60 bytes of code at 0x100. own.c.obj has the first 0x20,
    a closed library the next 0x20 and the toolchain's libc the last."""

    MAP = """Archive member included to satisfy reference by file (symbol)

Linker script and memory map

LOAD app/libapp.a

text            0x00000100       0x60
 *(.text)
 .text.lst_fn   0x00000100       0x10 app/libapp.a(own.c.obj)
                0x00000100                lst_fn
 .text.work_queue_main
                0x00000110       0x10 app/libapp.a(own.c.obj)
 .text          0x00000120       0x20 SDK/lib/libclosed.a(own.c.obj)
                0x00000120                secret_name
 .text          0x00000140       0x1c TOOLS/lib\\space\\libc.a(memcpy.o)
 *fill*         0x0000015c        0x4

datas           0x20000000       0x20 load address 0x00000160
 .data.tick     0x20000000       0x10 app/libapp.a(own.c.obj)
 .data          0x20000010       0x10 SDK/lib/libclosed.a(own.c.obj)

.debug_info     0x00000000      0x200
 .debug_info    0x00000000      0x200 app/libapp.a(own.c.obj)
"""
    LISTING = """
00000100 <lst_fn>:
     100:\tpush\t{r4, lr}
     102:\tbl\t120 <TARGET>
     106:\tbl\t140 <memcpy>
     10a:\tb.w\t120 <TARGET>

00000110 <work_queue_main>:
     110:\tpush\t{r4, lr}

00000140 <memcpy>:
     140:\tpush\t{r4, lr}
"""
    CODE = b"\x11" * 0x20 + b"\xcc" * 0x20 + b"\x22" * 0x1c + b"\x33" * 4
    DATA = struct.pack("<8I", 0, 0x101, 0, 0, 0, 0x121, 0, 0)

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.build = self.root / "build"
        (self.build / "zephyr").mkdir(parents=True)
        (self.build / "app").mkdir()
        (self.build / "app" / "own.c.obj").write_bytes(b"")
        self.elf = self.build / "zephyr" / "zephyr.elf"
        self.elf.write_bytes(make_elf(
            [("text", 6, 0x100, self.CODE), ("datas", 3, 0x20000000, self.DATA)],
            [("lst_fn", 0x101, 16, 2), ("work_queue_main", 0x111, 16, 2),
             ("secret_name", 0x121, 32, 2), ("memcpy", 0x141, 28, 2),
             ("tick", 0x20000000, 16, 1), ("secret_work", 0x20000010, 16, 1)]))
        self.write_map(self.MAP)
        (self.build / "zephyr" / ".config").write_text(
            "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048\n")

    def write_map(self, text):
        text = text.replace("SDK", (self.root / "sdk").as_posix())
        text = text.replace("TOOLS", (self.root / "tools").as_posix())
        (self.build / "zephyr" / "zephyr.map").write_text(text)

    def run_check(self, listing=LISTING):
        """(exit code, output, what objdump was given or None)."""
        given = []

        def objdump(command, **_):
            self.assertNotIn(str(self.elf), command)
            given.append(Path(command[-1]).read_bytes())
            return types.SimpleNamespace(stdout=listing.replace("TARGET", "lst_fn+0x20"))

        out = io.StringIO()
        with mock.patch.object(cws.subprocess, "run", objdump), \
                contextlib.redirect_stdout(out):
            code = cws.main(["--elf", str(self.elf),
                             "--config", str(self.build / "zephyr" / ".config"),
                             "--objdump", str(self.root / "tools" / "bin" / "objdump")])
        return code, out.getvalue(), given[0] if given else None

    def code_given(self, data):
        elf = cws.Elf32(data)
        text = next(s for s in elf.sections if elf.section_name(s) == "text")
        return data[text[4]:text[4] + text[5]], {s[0] for s in elf.symbols}

    def test_the_disassembler_never_gets_closed_code(self):
        _, out, given = self.run_check()
        code, names = self.code_given(given)
        self.assertEqual(code, b"\x11" * 0x20 + bytes(0x20) + b"\x22" * 0x1c + bytes(4))
        self.assertIn("lst_fn", names)
        self.assertNotIn("secret_name", names)
        self.assertNotIn("secret", out)
        self.assertIn("1 ranges, 32 bytes of closed code not read: libclosed.a", out)

    def test_a_call_into_it_costs_the_allowance_once(self):
        code, out, _ = self.run_check()
        need = 8 + cws.CLOSED_STACK + 8 + 32 + 256
        self.assertIn(f"ok - needs {need} of 2048 bytes (1 handlers", out)
        self.assertEqual(code, 0)

    def test_the_stack_is_too_small_for_the_allowance(self):
        (self.build / "zephyr" / ".config").write_text(
            "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=1024\n")
        code, out, _ = self.run_check()
        self.assertEqual(code, 1)
        self.assertIn(f"lst_fn 8 > libclosed.a {cws.CLOSED_STACK}", out)

    def test_a_listing_of_closed_code_is_not_parsed(self):
        dump = self.LISTING + """
00000120 <secret_name>:
     120:\tsub\tsp, #2000
"""
        self.assertEqual(self.run_check(dump)[1], self.run_check()[1])

    def test_without_a_map_nothing_is_read(self):
        (self.build / "zephyr" / "zephyr.map").unlink()
        code, out, given = self.run_check()
        self.assertEqual((code, given), (1, None))
        self.assertIn("FAIL", out)

    def test_a_map_that_does_not_fit_fails(self):
        for text in ("", self.MAP.replace("0x00000100       0x60", "0x00000100       0x64"),
                     self.MAP.replace("0x00000110       0x10", "0x00000110      0x210")):
            self.write_map(text)
            code, _, given = self.run_check()
            self.assertEqual((code, given), (1, None))

    def test_a_closed_object_inside_an_archive_of_the_build_is_left_out(self):
        self.write_map(self.MAP.replace("SDK/lib/libclosed.a(own.c.obj)",
                                        "app/libapp.a(vendor.o)"))
        code, _ = self.code_given(self.run_check()[2])
        self.assertEqual(code[0x20:0x40], bytes(0x20))

    def test_a_closed_library_beside_libc_is_left_out(self):
        self.write_map(self.MAP.replace("SDK/lib/libclosed.a", "TOOLS/lib/libvendor.a"))
        code, _ = self.code_given(self.run_check()[2])
        self.assertEqual(code[0x20:0x40], bytes(0x20))

    def test_bytes_that_two_inputs_claim_are_left_out(self):
        self.write_map(self.MAP.replace("0x00000110       0x10", "0x00000110       0x20"))
        code, _ = self.code_given(self.run_check()[2])
        self.assertEqual(code[0x20:0x40], bytes(0x20))

    def test_an_image_without_closed_libraries_is_read_whole(self):
        self.write_map(self.MAP.replace("SDK/lib/libclosed.a", "app/libapp.a"))
        (self.build / "zephyr" / ".config").write_text(
            "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=1024\n")
        dump = self.LISTING.replace("<TARGET>", "<leaf>") + """
00000120 <leaf>:
     120:\tsub\tsp, #40
"""
        code, out, given = self.run_check(dump)
        self.assertEqual(self.code_given(given)[0][:0x5c], self.CODE[:0x5c])
        self.assertIn("no closed code in the image", out)
        self.assertIn(f"needs {8 + 40 + 8 + 32 + 256} of 1024", out)
        self.assertEqual(code, 0)


if __name__ == "__main__":
    unittest.main()
