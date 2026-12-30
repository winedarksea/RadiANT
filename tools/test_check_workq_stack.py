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


HCI_CORE = "zephyr/x/libsubsys__bluetooth__host.a(hci_core.c.obj)"


def fake_fn(size=0, calls=(), pointer=0):
    fn = cws.Fn()
    fn.size, fn.calls, fn.pointer = size, set(calls), pointer
    return fn


class WorkqStack(unittest.TestCase):
    def setUp(self):
        self.fns = cws.parse_disassembly(DUMP)

    def test_frames(self):
        self.assertEqual({n: f.size for n, f in self.fns.items()}, {
            "lst_fn": 56, "radiant_ant_channel_close": 548,
            "notify_done.isra.0": 4, "leaf": 16, "api_sched_done": 8,
            "init": 0, "k_work_init_delayable": 0, "tx_processor": 0,
            "checks": 8, "assert_print": 16})
        self.assertEqual(self.fns["notify_done.isra.0"].pointer, 1)
        self.assertEqual(self.fns["leaf"].pointer, 0, "a return is no call")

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

    def test_the_callbacks_of_settings_and_of_a_transfer(self):
        for caller, callee in (("settings_save_one", "settings_zms_save"),
                               ("zms_flash_write", "nrf_rram_write"),
                               ("nvs_flash_wrt_entry", "flash_nrf_write"),
                               ("z_impl_flash_erase", "flash_nrf_erase"),
                               ("finish", "api_xfer_done"),
                               ("release_block", "api_xfer_done"),
                               ("retry_packet", "api_xfer_retry_t_sync")):
            fns = {caller: fake_fn(8, pointer=1), callee: fake_fn(100)}
            cws.add_callbacks(fns)
            self.assertEqual(cws.Deepest(fns)(caller)[0], 108, caller)

    def test_pointer_calls_that_are_not_followed_are_left(self):
        fns = {"finish": fake_fn(pointer=1), "api_xfer_done": fake_fn(pointer=2),
               "release_block": fake_fn(), "other": fake_fn(pointer=4),
               "handler": fake_fn(calls={"finish", "gone"})}
        cws.add_callbacks(fns)
        near = cws.reachable(fns, {"handler"})
        self.assertEqual(near, {"handler", "finish", "api_xfer_done"})
        self.assertEqual(sum(fns[n].pointer for n in near), 2)
        fns = {"finish": fake_fn(pointer=1)}
        cws.add_callbacks(fns)
        self.assertEqual(fns["finish"].pointer, 1, "nothing in the image to follow")

    def test_a_function_that_loads_the_system_queue_can_put_work_on_it(self):
        elf = types.SimpleNamespace(symbols=[("k_sys_work_q", 0x3000, 100, 1)],
                                    word={0x50: 0x3000, 0x60: 0x3004}.get)
        fns = {n: fake_fn() for n in ("k_sys_work_q_init", "mine", "other",
                                      "k_work_submit_to_queue")}
        fns["k_sys_work_q_init"].literals = fns["mine"].literals = {0x50}
        fns["other"].literals = {0x60}
        self.assertEqual(cws.system_queue_users(elf, fns), ["mine"])
        self.assertEqual(self.fns["init"].literals, {0x614, 0x618, 0x61c})

    def test_a_handler_is_on_another_queue_only_if_it_is_the_known_one(self):
        config = "CONFIG_BT_TX_PROCESSOR_THREAD=y\n"
        for source in ("", "app/libapp.a(main.c.obj)", "app/libapp.a(hci_core.c.obj)"):
            found, _, elsewhere = cws.work_handlers(FakeElf(), self.fns, config,
                                                    lambda address: source)
            self.assertIn("tx_processor", found, source)
            self.assertEqual(elsewhere, 0)

    def test_two_handlers_of_one_name_are_told_apart(self):
        elf = FakeElf()
        elf.symbols = elf.symbols + [("tx_processor", 0xb01, 4, 2),
                                     ("my_work", 0x2400, 16, 1)]
        elf.words = {**elf.words, 0x2404: 0xb01}
        found, _, elsewhere = cws.work_handlers(
            elf, self.fns, "CONFIG_BT_TX_PROCESSOR_THREAD=y\n",
            {0x800: HCI_CORE, 0xb00: "app/libapp.a(main.c.obj)"}.get)
        self.assertEqual(found.get("tx_processor"), "my_work")
        self.assertEqual(elsewhere, 1)

    def test_handlers(self):
        config = "CONFIG_BT_TX_PROCESSOR_THREAD=y\n"
        found, unknown, elsewhere = cws.work_handlers(FakeElf(), self.fns, config,
                                                      lambda address: HCI_CORE)
        # tick by its contents, leaf by the k_work_init_delayable() call; not
        # run_time_work (no handler yet) nor a_struct (its flags are no item's)
        self.assertEqual(found, {"lst_fn": "tick", "leaf": "init"})
        self.assertEqual(unknown, 1, "the second call's r1 is not known")
        self.assertEqual(elsewhere, 1)
        found, _, elsewhere = cws.work_handlers(FakeElf(), self.fns, "",
                                                lambda address: HCI_CORE)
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
        self.add_object("CMakeFiles/app.dir/src/own.c.obj")
        self.elf = self.build / "zephyr" / "zephyr.elf"
        self.elf.write_bytes(make_elf(
            [("text", 6, 0x100, self.CODE), ("datas", 3, 0x20000000, self.DATA)],
            [("lst_fn", 0x101, 16, 2), ("work_queue_main", 0x111, 16, 2),
             ("secret_name", 0x121, 32, 2), ("memcpy", 0x141, 28, 2),
             ("tick", 0x20000000, 16, 1), ("secret_work", 0x20000010, 16, 1)]))
        self.write_map(self.MAP)
        (self.build / "zephyr" / ".config").write_text(
            "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048\n")

    def add_object(self, path):
        file = self.build / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(b"")

    def write_config(self, text):
        (self.build / "zephyr" / ".config").write_text(text)

    def closed_bytes_given(self, input_file):
        """What objdump gets of the closed library's code if the map says it
        comes from input_file."""
        self.write_map(self.MAP.replace("SDK/lib/libclosed.a(own.c.obj)", input_file))
        return self.code_given(self.run_check()[2])[0][0x20:0x40]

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

    def test_a_closed_archive_in_the_build_with_our_object_name_is_left_out(self):
        self.add_object("modules/lib/CMakeFiles/lib.dir/own.c.obj")
        self.add_object("modules/connectedhomeip/obj/src/own.c.obj")
        for archive in ("app/libvendor.a", "libvendor.a", "vendor/libapp.a",
                        "app/liblib.a", "modules/liblib.a", "modules/lib/vendor.a",
                        "modules/connectedhomeip/libx.a"):
            self.assertEqual(self.closed_bytes_given(f"{archive}(own.c.obj)"),
                             bytes(0x20), archive)

    def test_a_closed_object_in_the_build_is_left_out(self):
        self.add_object("vendor/own.c.obj")
        for path in ("vendor/own.c.obj", "own.c.obj", "CMakeFiles/app.dir/own.c.obj"):
            self.assertEqual(self.closed_bytes_given(path), bytes(0x20), path)

    def test_objects_of_this_build_are_read(self):
        self.add_object("modules/lib/CMakeFiles/lib.dir/deep/er/own.c.obj")
        self.add_object("modules/connectedhomeip/obj/src/own.c.obj")
        for path in ("app/libapp.a(own.c.obj)", "modules/lib/liblib.a(own.c.obj)",
                     "modules/connectedhomeip/lib/libCHIP.a(own.c.obj)",
                     "CMakeFiles/app.dir/./src/own.c.obj"):
            self.assertEqual(self.closed_bytes_given(path), b"\xcc" * 0x20, path)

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

    def test_code_that_the_map_gives_nobody_costs_the_allowance(self):
        dump = self.LISTING.replace("120 <TARGET>", "15c <memcpy+0x1c>")
        self.write_config("CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=1024\n")
        code, out, _ = self.run_check(dump)
        self.assertEqual(code, 1)
        self.assertIn(f"lst_fn 8 > code of unknown origin {cws.CLOSED_STACK}", out)

    def test_an_interrupt_saves_the_fpu_registers_too(self):
        self.write_config("CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048\nCONFIG_FPU=y\n")
        need = 8 + cws.CLOSED_STACK + 8 + 104 + 256
        self.assertIn(f"needs {need} of 2048", self.run_check()[1])

    def test_the_output_counts_the_pointer_calls(self):
        dump = self.LISTING.replace("bl\t140 <memcpy>", "blx\tr3")
        self.assertIn("not seen: what 1 calls through a pointer lead to",
                      self.run_check(dump)[1])
        self.assertIn("not seen: what 0 calls", self.run_check()[1])

    def test_an_image_linked_with_lto_is_not_checked(self):
        self.write_config("CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048\nCONFIG_LTO=y\n")
        code, out, given = self.run_check()
        self.assertEqual((code, given), (1, None))
        self.assertIn("CONFIG_LTO=y", out)
        self.assertIn("Nothing was checked", out)

    def verdict(self, functions, handlers=(), unknown=0, elsewhere=0):
        """(exit code, output) for an image with these functions, in which
        work_handlers() finds this."""
        listing = "".join(f"\n00000100 <{n}>:\n     100:\tbx\tlr\n" for n in functions)
        found = dict.fromkeys(handlers, "item"), unknown, elsewhere
        with mock.patch.object(cws, "work_handlers", return_value=found):
            return self.run_check(listing)[:2]

    def test_nothing_is_queued(self):
        code, out = self.verdict(["z_cstart"])
        self.assertEqual(code, 0)
        self.assertIn("nothing in the image is put on a work queue", out)
        for functions, unknown, elsewhere in (
                (["z_cstart", "k_work_submit"], 0, 0),
                (["z_cstart", "z_work_submit_to_queue"], 0, 0),
                (["z_cstart", "k_work_schedule_for_queue"], 0, 0),
                (["z_cstart", "k_work_reschedule"], 0, 0),
                (["z_cstart", "k_work_poll_submit"], 0, 0),
                (["z_cstart"], 1, 0),
                (["main"], 0, 0)):
            code, out = self.verdict(functions, (), unknown, elsewhere)
            self.assertEqual(code, 1, (functions, unknown, elsewhere))
            self.assertIn("nothing was checked", out)
        self.assertNotIn("nothing in the image", self.verdict(["z_cstart"], (), 0, 1)[1])

    def test_every_handler_is_on_another_queue(self):
        kernel = ["z_cstart", "work_queue_main", "k_work_submit_to_queue"]
        code, out = self.verdict(kernel, (), 0, 2)
        self.assertEqual(code, 0)
        self.assertIn("all 2 handlers run on other queues", out)
        self.assertEqual(self.verdict(kernel, (), 1, 2)[0], 1, "one is not known")
        self.assertEqual(self.verdict(kernel, (), 0, 0)[0], 1, "none was found")
        for name in ("k_work_submit", "k_work_schedule", "k_work_reschedule",
                     "k_work_poll_submit"):
            code, out = self.verdict(kernel + [name], (), 0, 2)
            self.assertEqual(code, 1, name)
            self.assertIn(f"but {name} can put work on the system work queue", out)

    def test_a_work_item_inside_a_struct_does_not_pass(self):
        """struct { int id; struct k_work work; } with Z_WORK_INITIALIZER, sent
        with k_work_submit(), beside an item of another queue."""
        host = "zephyr/x/libsubsys__bluetooth__host.a"
        self.add_object("zephyr/x/CMakeFiles/subsys__bluetooth__host.dir/ecc.c.obj")
        self.write_map(self.MAP.replace("SDK/lib/libclosed.a(own.c.obj)",
                                        f"{host}(ecc.c.obj)")
                       .replace("0x20000000       0x20", "0x20000000       0x24"))
        self.elf.write_bytes(make_elf(
            [("text", 6, 0x100, self.CODE),
             ("datas", 3, 0x20000000, struct.pack("<9I", 0, 0x121, 0, 0,
                                                  7, 0, 0x101, 0, 0))],
            [("lst_fn", 0x101, 16, 2), ("generate_pub_key", 0x121, 16, 2),
             ("k_work_submit", 0x131, 16, 2), ("pub_key_work", 0x20000000, 16, 1),
             ("mine", 0x20000010, 20, 1)]))
        self.write_config("CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048\nCONFIG_BT_LONG_WQ=y\n")
        listing = "".join(f"\n00000{at} <{name}>:\n     {at}:\tbx\tlr\n" for at, name in (
            ("100", "lst_fn"), ("110", "work_queue_main"), ("120", "generate_pub_key"),
            ("130", "k_work_submit")))
        code, out, _ = self.run_check(listing)
        self.assertEqual(code, 1, out)
        self.assertIn("all 1 handlers that were found run on other queues, but "
                      "k_work_submit can", out)


if __name__ == "__main__":
    unittest.main()
