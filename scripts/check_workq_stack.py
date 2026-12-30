# SPDX-License-Identifier: Apache-2.0

"""Fail a build whose system work queue stack is smaller than its work needs.

Why this exists (2026-12-22): a gear changer's front stopped dead on the bench,
"USAGE FAULT, Stack overflow, current thread sysworkq". Its work items open and
close a RadiANT channel, which runs a whole scheduler pass, on Zephyr's default
of 1024 bytes. It ran for 25 minutes first, because the deep path is taken only
when the radio happens to be idle.

This reads the linked image, except the code of closed libraries, so it needs
no list that somebody has to keep:

  * a statically defined work item that is a variable of its own (K_WORK_DEFINE,
    K_WORK_DELAYABLE_DEFINE: known by its contents, or by a name that ends in
    `work`) gives its handler, and so does every call of k_work_init() and
    k_work_init_delayable();
  * handlers in OTHER_QUEUES run on a queue of their own and are left out;
  * the disassembly gives each function's frame and its calls;
  * calls through a pointer are followed for the callbacks in CALLBACKS below;
    an allowance covers the rest;
  * a call into a closed library costs CLOSED_STACK, and ends the path.

Closed code is never decoded (docs/decisions.md, ADR 0002). The linker's map
says which input object each byte came from. Only the bytes of objects that this
build compiled, and of the toolchain's open C, C++ and compiler libraries, go
into the copy of the image that objdump gets. Everything else in it is zero and
has no name. Without a map that fits the image the check fails.

The need is the deepest handler + the queue thread's own frames + one exception
frame + the allowance. It is an estimate. It can be too high, because it knows
which function calls which and not under what condition. It does not see a
pointer call that is not in CALLBACKS (the output counts them), nor code in a
chip's ROM, nor what a closed library calls back, nor a handler
passed to k_work_init() in a variable (counted in the output as "not found"),
nor a k_work_poll item.

It also does not see a work item inside a larger struct that is set up with
Z_WORK_INITIALIZER. In the image that is a zero, a function's address and two
more zeros, and so are timers and tables of callbacks (seen in this
repository's images), so the contents cannot tell them apart. Use
k_work_init() for such an item. If no handler was found for the system work
queue but something can put work on it, the check fails.

An image linked with CONFIG_LTO=y fails too: its code comes from objects that
the link made, so the map no longer says what each byte was compiled from.
scripts/check_stack_budget.py checks chains named by hand; this finds them.
"""

import argparse
import bisect
import functools
import os
import re
import struct
import subprocess
import sys
import tempfile

# caller -> callees through a pointer (regular expressions on whole names)
CALLBACKS = [
    # radiant_sched.c's owner callbacks
    (r"pass|pass_step|notify_done|arm_next|arm_rx_window|arm_tx_op",
     r"api_sched_done|api_sched_armed"),
    # radiant_transfer.c's io, and radiant_burst.c's own calls of it
    (r"radiant_transfer_\w+|arm_\w+", r"api_xfer_\w+"),
    (r"finish|release_block", r"api_xfer_done"),
    (r"retry_packet", r"api_xfer_retry_t_sync"),
    # a kind's operations (struct radiant_act_ops)
    (r"command|op_\w+|act|input_\w+|radiant_act_advance",
     r"radiant_act_(shifting|aero|fan|brake|dropper|tire|suspension|strength)_\w+"),
    # a kind's button and reset (struct eq_kind)
    (r"button_fn|pair_start|next_window|second_runs|pairing_light|reset|reset_fn|eq_reset\w*",
     r"gp_button|gp_window|fwd_forget|mem_forget"),
    # settings and the flash under it, which asks MPSL for a time slot
    (r"settings_save_one|settings_delete", r"settings_(nvs|zms)_save"),
    (r"nvs_\w+|zms_\w+|flash_write|flash_erase|flash_read|z_impl_flash_\w+",
     r"(flash_nrf|nrf_rram)_(write|erase|fill|read)"),
    # Bluetooth host to controller, and random numbers
    (r"bt_send|bt_hci_send", r"hci_driver_send"),
    (r"rand_get|\w*sys_c?s?rand_get", r"entropy_\w+_get_entropy"),
]

# Handlers that never run on the system work queue: name -> (the end of the
# archive(object) it is compiled into, by the linker's map; the .config symbol
# that must be y for that, or None). Each was read in the source that submits
# it. A handler that is missing here, or that comes from another object, is
# counted, so a gap errs on the safe side.
OTHER_QUEUES = {
    # zephyr/modules/openthread/openthread.c: openthread_work_q
    "openthread_process": ("libopenthread_utils.a(openthread.c.obj)", None),
    # zephyr/subsys/bluetooth/host: BT RX WQ, bt_long_wq, bt_tx_processor_workq
    "rx_work_handler": ("bluetooth__host.a(hci_core.c.obj)", "CONFIG_BT_RECV_WORKQ_BT"),
    "generate_pub_key": ("bluetooth__host.a(ecc.c.obj)", "CONFIG_BT_LONG_WQ"),
    "generate_dh_key": ("bluetooth__host.a(ecc.c.obj)", "CONFIG_BT_LONG_WQ"),
    "db_hash_process": ("bluetooth__host.a(gatt.c.obj)", "CONFIG_BT_LONG_WQ"),
    "tx_processor": ("bluetooth__host.a(hci_core.c.obj)", "CONFIG_BT_TX_PROCESSOR_THREAD"),
    # nrf/subsys/mpsl/init, nrf/subsys/bluetooth/controller: mpsl_work_submit()
    "mpsl_low_prio_work_handler": ("mpsl__init.a(mpsl_init.c.obj)", None),
    "mpsl_calibration_work_handler": ("mpsl__init.a(mpsl_init.c.obj)", None),
    "receive_work_handler": ("bluetooth__controller.a(hci_driver.c.obj)", None),
    # radiant/src/radiant_radio_nrf_gate_mpsl.c: gate_wq
    "request_work_fn": ("radiant.a(radiant_radio_nrf_gate_mpsl.c.obj)", None),
    "denied_work_fn": ("radiant.a(radiant_radio_nrf_gate_mpsl.c.obj)", None),
    # apps/common/app_restart.c: the bench command that overflows the stack
    "overflow_fn": ("libapp.a(app_restart.c.obj)", None),
}

# The kernel's calls that put work on a queue, and those that always mean the
# system work queue.
ANY_SUBMIT = r"[kz]_work_(poll_)?(submit|schedule|reschedule)(_\w+)?"
SYSTEM_SUBMIT = r"k_work_(poll_submit|submit|schedule|reschedule)"

# A failed assertion ends the image, so what it prints on the way is not work.
ENDS = {"assert_print"}

# What a call into a closed library may need. Its code is not read, so this is
# the whole stack Nordic gives, by default, to the thread that does the libraries'
# low-priority work: MPSL_WORK_STACK_SIZE in nrf/subsys/mpsl/init/Kconfig (NCS
# v3.4.3). That thread's own frames and the open code it calls fit in it too, so
# one call into a library needs less. Nordic documents no figure for one call.
# The nRF52840's random numbers come from another closed library (nrf_cc310). For
# that one the number has no source: it is a guess.
CLOSED_STACK = 1024

# The toolchain's libraries whose source is open.
OPEN_LIBRARIES = {"libc.a", "libm.a", "libgcc.a", "libstdc++.a", "libsupc++.a"}

# Paths tried inside one group of functions that call each other, before the
# sum of the group's frames is taken instead.
MAX_STEPS = 200000

_CLONE = re.compile(r"\.(constprop|isra|part|cold|lto_priv)(\.\d+)*$")


def base(name):
    return _CLONE.sub("", name)


class Fn:
    __slots__ = ("size", "calls", "pointer", "inits", "literals")

    def __init__(self):
        self.size = 0
        self.calls = set()
        self.pointer = 0    # calls through a pointer
        self.inits = []     # handlers given to k_work_init*(): where the
                            # address is stored, or None if it is not a constant
        self.literals = set()   # where the constants it loads are stored


def _regs(text):
    n = 0
    for part in text.split(","):
        m = re.match(r"\s*[rsd](\d+)-[rsd](\d+)", part)
        n += int(m[2]) - int(m[1]) + 1 if m else 1
    return n


def parse_disassembly(text, left_out=lambda address: None):
    """Function name -> Fn. Frames are summed over the whole function, so one
    that adjusts its stack on two paths counts both: never too small.
    left_out(address) names the closed library an address belongs to, or None.
    Such a library is one Fn, which costs CLOSED_STACK and calls nothing."""
    fns = {}
    fn = name = r1 = None
    for line in text.splitlines():
        m = re.match(r"^([0-9a-f]+) <(.+)>:$", line)
        if m:
            if left_out(int(m[1], 16)):
                fn = None
                continue
            name = m[2]
            fn = fns.setdefault(name, Fn())
            r1 = None
            continue
        m = re.match(r"\s+([0-9a-f]+):\s+(\S+)\s*(.*)", line)
        if fn is None or not m or left_out(int(m[1], 16)):
            continue
        op, args = m[2], m[3]
        regs = re.search(r"\{(.*)\}", args)
        if regs and (op.startswith("push") or
                     (op.startswith("stmdb") and args.startswith("sp!"))):
            fn.size += 4 * _regs(regs[1])
        elif regs and op.startswith("vpush"):
            fn.size += (8 if "d" in regs[1] else 4) * _regs(regs[1])
        elif op.startswith("sub") and re.match(r"sp,(\s*sp,)?\s*#(\d+)", args):
            fn.size += int(re.match(r"sp,(\s*sp,)?\s*#(\d+)", args)[2])
        else:
            m = re.search(r"\[sp, #-(\d+)\]!", args)
            if m:
                fn.size += int(m[1])
        m = re.search(r"\[pc, #\d+\].*\(([0-9a-f]+) <", args)
        if m:
            fn.literals.add(int(m[1], 16))
        if re.match(r"r1\b", args) and not op.startswith(("cmp", "cb", "tst", "str")):
            r1 = int(m[1], 16) if m and op.startswith("ldr") else None
        elif op.startswith(("ldrd", "ldm")) and re.search(r"\br1\b", args):
            r1 = None
        if re.search(r"<k_work_init(_delayable)?>", args):
            fn.inits.append(r1)
        if op.startswith("bl"):         # a call may change r1
            r1 = None
        if op.startswith("blx") and "<" not in args:
            fn.pointer += 1
        elif op.startswith("b"):        # bl, and b or b.w as a tail call
            m = re.match(r"([0-9a-f]+)\b", args)
            library = m and left_out(int(m[1], 16))
            m = re.search(r"<([^>+]+)>", args)
            if library:
                fns.setdefault(library, Fn()).size = CLOSED_STACK
                fn.calls.add(library)
            elif m and m[1] != name:
                fn.calls.add(m[1])
        elif op.startswith("bx") and "lr" not in args:
            fn.pointer += 1
    return fns


def add_callbacks(fns, table=None):
    """Follow the pointer calls in the table. What is left in Fn.pointer is the
    calls that are not followed. A function that the table matches counts as
    followed, whatever number of pointer calls it has."""
    for fn_name, fn in fns.items():
        if base(fn_name) in ENDS:
            fn.calls.clear()
            fn.pointer = 0
            continue
        if not fn.pointer:
            continue
        for caller, callee in CALLBACKS if table is None else table:
            if re.fullmatch(caller, base(fn_name)):
                callees = {n for n in fns if n != fn_name and
                           re.fullmatch(callee, base(n))}
                fn.calls |= callees
                if callees:
                    fn.pointer = 0


def reachable(fns, roots):
    seen, todo = set(), list(roots)
    while todo:
        name = todo.pop()
        if name in fns and name not in seen:
            seen.add(name)
            todo += fns[name].calls
    return seen


def components(fns):
    """Function name -> the group of functions it is in that can all reach each
    other (Tarjan). Most groups are one function."""
    index, low, group, stack = {}, {}, {}, []

    def visit(v):
        index[v] = low[v] = len(index)
        stack.append(v)
        for w in sorted(fns[v].calls):
            if w not in fns:
                continue
            if w not in index:
                visit(w)
                low[v] = min(low[v], low[w])
            elif w not in group:
                low[v] = min(low[v], index[w])
        if low[v] == index[v]:
            members = set(stack[stack.index(v):])
            del stack[stack.index(v):]
            group.update((w, members) for w in members)

    for name in fns:
        if name not in index:
            visit(name)
    return group


class Deepest:
    """deepest(name): (bytes, [names]) of the deepest path; a call back into the
    path ends it. The result does not depend on which root is asked first: only
    a path that starts outside a group of mutual callers is remembered."""

    def __init__(self, fns):
        self.fns = fns
        self.group = components(fns)
        self.memo = {}

    def __call__(self, name):
        if name not in self.fns:
            return 0, []
        if name not in self.memo:
            self.steps = 0
            try:
                self.memo[name] = self._walk(name, frozenset())
            except OverflowError:
                self.memo[name] = self._bound(name)
        return self.memo[name]

    def _outside(self, callee):
        steps = self.steps
        got = self(callee)
        self.steps = steps
        return got

    def _walk(self, name, path):
        self.steps += 1
        if self.steps > MAX_STEPS:
            raise OverflowError
        path |= {name}
        best = (0, [])
        for callee in sorted(self.fns[name].calls):
            if callee in path:
                continue
            if callee in self.group[name]:
                got = self._walk(callee, path)
            else:
                got = self._outside(callee)
            if got[0] > best[0]:
                best = got
        size = self.fns[name].size
        return size + best[0], [f"{name} {size}"] + best[1]

    def _bound(self, name):
        group = self.group[name]
        size = sum(self.fns[n].size for n in group)
        best = max((self._outside(c) for n in sorted(group)
                    for c in sorted(self.fns[n].calls) if c not in group),
                   key=lambda d: d[0], default=(0, []))
        return size + best[0], [f"{name} and {len(group) - 1} functions that "
                                f"call each other {size}"] + best[1]


class Elf32:
    """Just enough of a little-endian ELF32 file: symbols and initialised data."""

    def __init__(self, data):
        if data[:6] != b"\x7fELF\x01\x01":
            raise ValueError("not a little-endian ELF32 file")
        shoff = struct.unpack_from("<I", data, 32)[0]
        entsize, count = struct.unpack_from("<HH", data, 46)
        self.data = data
        self.sections = [struct.unpack_from("<10I", data, shoff + i * entsize)
                         for i in range(count)]
        self.symbols = []
        self.symbol_at = []             # each one's place in the file
        for s in self.sections:
            if s[1] != 2:               # SHT_SYMTAB
                continue
            strings = self.sections[s[6]][4]
            for off in range(s[4], s[4] + s[5], 16):
                name, value, size, info = struct.unpack_from("<IIIB", data, off)
                end = data.index(b"\0", strings + name)
                self.symbols.append((data[strings + name:end].decode(), value,
                                     size, info & 15))
                self.symbol_at.append(off)

    def section_name(self, section):
        table = self.sections[struct.unpack_from("<H", self.data, 50)[0]]
        start = table[4] + section[0]
        return self.data[start:self.data.index(b"\0", start)].decode()

    def writable(self, address):
        return any(s[2] & 1 and s[3] <= address < s[3] + s[5]
                   for s in self.sections)

    def word(self, address):
        for s in self.sections:
            if s[1] == 1 and s[3] <= address and address + 4 <= s[3] + s[5]:
                return struct.unpack_from("<I", self.data,
                                          s[4] + address - s[3])[0]
        return None


def compiled_here(build, objdump):
    """A function that says whether the code of an input file named in the map
    may be read: an object of this build, or an open toolchain library. A member
    of an archive counts as this build's only if the folder where the build
    puts that archive's own objects has a file of that name, so neither a
    closed archive in the build folder nor a closed object that was put into
    one of our archives does. (The one thing this cannot tell: a closed object
    added to a target that also compiles a source of the same name.)"""
    @functools.lru_cache(None)
    def real(path):
        return os.path.normcase(os.path.realpath(path))

    build = real(build)
    toolchain = os.path.dirname(os.path.dirname(real(objdump)))
    objects = {os.path.normcase(os.path.join(folder, f))
               for folder, _, files in os.walk(build) for f in files
               if f.endswith((".o", ".obj"))}

    @functools.lru_cache(None)
    def compiled_for(archive):
        """The names of the objects that were compiled for an archive."""
        place, name = os.path.split(archive)
        target = re.sub(r"^lib|\.(a|lib)$", "", name)
        if os.path.relpath(archive, build) == os.path.join("app", "libapp.a"):
            place = build               # Zephyr puts this one in a folder of its own
        folder = os.path.join(place, "CMakeFiles", target + ".dir")
        chip = os.path.join(build, "modules", "connectedhomeip")
        if place == os.path.normcase(os.path.join(chip, "lib")):      # Matter is not built by CMake
            folder = os.path.join(chip, "obj")
        return {os.path.basename(o) for o in objects
                if o.startswith(os.path.normcase(folder) + os.sep)}

    def allowed(path, member):
        file = real(os.path.join(build, path.replace("\\", "/")))
        if file.startswith(build + os.sep):
            if member:
                return os.path.normcase(member) in compiled_for(file)
            return file in objects and re.search(
                r"[/\\]cmakefiles[/\\][^/\\]+\.dir[/\\]", file, re.I) is not None
        return (member is not None and file.startswith(toolchain + os.sep) and
                os.path.basename(file) in OPEN_LIBRARIES)
    return allowed


class CodeMap:
    """Which bytes of the image may be read, from the linker's map. A byte is
    left out unless the map gives it to an allowed input file, and also if the
    map gives it to a second one that is not allowed."""

    def __init__(self, text, elf, allowed):
        marker = "\nLinker script and memory map\n"
        if marker not in text:
            raise ValueError("not a linker map")
        self.elf = elf
        # code section -> a byte for each of its bytes: 1 if it may be read
        self.open = {s: bytearray(s[5]) for s in elf.sections
                     if s[2] & 4 and s[5]}              # SHF_EXECINSTR
        self.closed = []    # (first address, end, library)
        self.sources = []   # (first address, end, input file) of open code
        sections = {elf.section_name(s): s for s in elf.sections
                    if s[2] & 2 and s[5]}               # SHF_ALLOC
        placed = {}
        section = None
        for line in text.split(marker)[1].splitlines():
            m = re.match(r"([^\s*]\S*)", line)
            if m:
                section = sections.get(m[1])
            m = re.match(r"(\s*)\S*\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)(?:\s+(\S.*))?$",
                         line)
            if not section or not m:
                continue
            start, size, file = int(m[2], 16), int(m[3], 16), m[4]
            if section not in placed:       # the output section's own line
                placed[section] = (start, size)
                continue
            input_file = re.match(r"(.+\.(?:a|lib))\((.+)\)$|(.+\.(?:o|obj))$",
                                  file or "")
            if not size or not (input_file or file == "linker stubs"):
                continue
            if input_file:
                path = input_file[1] or input_file[3]
                if not allowed(path, input_file[2]):
                    self.closed.append((start, start + size,
                                        re.split(r"[/\\]", path)[-1]))
                    continue
            if section in self.open:
                self._mark(section, start, size, 1)
                self.sources.append((start, start + size, file))
        if any(placed.get(s) != (s[3], s[5]) for s in self.open):
            raise ValueError("the map is not this image's")
        for start, end, _ in self.closed:
            for s in self.open:
                if s[3] <= start < s[3] + s[5]:
                    self._mark(s, start, end - start, 0)
        self.edges = []     # first address and end of each joined closed range
        for start, end, _ in sorted(self.closed):
            if self.edges and start <= self.edges[-1]:
                self.edges[-1] = max(self.edges[-1], end)
            else:
                self.edges += [start, end]

    def _mark(self, section, start, size, value):
        marks = self.open[section]
        start -= section[3]
        if start < 0 or start + size > len(marks):
            raise ValueError("the map is not this image's")
        marks[start:start + size] = bytes([value]) * size

    def left_out(self, address):
        """The closed library at an address, or None if it may be read."""
        for s, marks in self.open.items():
            if s[3] <= address < s[3] + s[5] and marks[address - s[3]]:
                return None
        return next((library for start, end, library in self.closed
                     if start <= address < end), "code of unknown origin")

    def source(self, address):
        """The input file that open code at an address comes from, or ""."""
        return next((file for start, end, file in self.sources
                     if start <= address < end), "")

    def readable_elf(self):
        """The image for objdump: code that may not be read is zero, and a
        symbol in it has no name."""
        data = bytearray(self.elf.data)
        for s, marks in self.open.items():
            if s[1] == 8:                   # SHT_NOBITS: not in the file
                continue
            data[s[4]:s[4] + s[5]] = bytes(s[5])
            for run in re.finditer(b"\1+", marks):
                at = slice(s[4] + run.start(), s[4] + run.end())
                data[at] = self.elf.data[at]
        for (_, value, _, _), at in zip(self.elf.symbols, self.elf.symbol_at):
            if self._closed_symbol(value):
                data[at:at + 4] = bytes(4)
        return bytes(data)

    def _closed_symbol(self, value):
        return bisect.bisect_right(self.edges, value & ~1) % 2 == 1

    def drop_closed_symbols(self):
        self.elf.symbols = [s for s in self.elf.symbols
                            if not self._closed_symbol(s[1])]

    def summary(self):
        code = [c for c in self.closed
                if any(s[3] <= c[0] < s[3] + s[5] for s in self.open)]
        if not code:
            return "no closed code in the image"
        return (f"{len(code)} ranges, {sum(e - s for s, e, _ in code)} bytes of "
                f"closed code not read: {', '.join(sorted({c[2] for c in code}))}")


def on_other_queue(name, source, config):
    end, symbol = OTHER_QUEUES.get(base(name), (None, None))
    return (end is not None and source.endswith(end) and
            (symbol is None or config_value(config, symbol) == "y"))


def work_handlers(elf, fns, config, source):
    """(handler name -> the work item's name or the function that initialises
    it, how many initialisations have a handler that is not a constant, how
    many handlers run on another queue). source(address) names the input file
    that the code at an address comes from."""
    functions = {}
    for name, value, _, kind in elf.symbols:
        if kind == 2:
            functions.setdefault(value & ~1, name)
    found, elsewhere = {}, set()

    def add(address, item):
        handler = functions[address]
        if on_other_queue(handler, source(address), config):
            elsewhere.add(address)
        else:
            found[handler] = item

    for name, value, size, kind in elf.symbols:
        if kind != 1 or size < 16 or name == "__stdout":
            continue
        # struct k_work: node, handler, queue, flags. In a static item node and
        # queue are 0 and flags is 0, or K_WORK_DELAYABLE. The handler is 0
        # until k_work_init() runs.
        node, handler, queue, flags = (elf.word(value + n) for n in (0, 4, 8, 12))
        handler = (handler or 0) & ~1
        if functions.get(handler) in fns and (
                re.search(r"work(\.\d+)?$", name) or
                elf.writable(value) and node == queue == 0 and
                (flags == 0x100 or flags == 0 and size == 16)):
            add(handler, name)
    unknown = 0
    for name, fn in fns.items():
        for at in fn.inits:
            handler = (elf.word(at) or 0) & ~1 if at else None
            if functions.get(handler) in fns:
                add(handler, name)
            else:
                unknown += 1
    return found, unknown, len(elsewhere)


def system_queue_users(elf, fns):
    """The functions that can put work on the system work queue: the kernel's
    own, and any other that loads the queue's address."""
    queue = {value for name, value, _, _ in elf.symbols if name == "k_sys_work_q"}
    return sorted(n for n, fn in fns.items() if re.fullmatch(SYSTEM_SUBMIT, base(n)) or
                  base(n) != "k_sys_work_q_init" and
                  any(elf.word(at) in queue for at in fn.literals))


def config_value(text, symbol):
    m = re.search(rf"^{symbol}=(.*)$", text, re.MULTILINE)
    return m[1] if m else None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--elf", required=True)
    ap.add_argument("--config", required=True, help="the image's .config")
    ap.add_argument("--objdump", required=True)
    ap.add_argument("--map", help="the linker's map (default: beside the ELF)")
    ap.add_argument("--build-dir", help="the image's build folder, which the "
                    "map's paths start from (default: the folder above the ELF's)")
    ap.add_argument("--allowance", type=int, default=256,
                    help="bytes for pointer calls that are not followed")
    args = ap.parse_args(argv)

    with open(args.config, encoding="utf-8", errors="replace") as f:
        config = f.read()
    limit = int(config_value(config, "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE") or 0)
    exception = 104 if config_value(config, "CONFIG_FPU") == "y" else 32

    if config_value(config, "CONFIG_LTO") == "y":
        print("workq stack: FAIL - this image is linked with CONFIG_LTO=y, so the "
              "linker's map does not say which code is a closed library's. Nothing "
              "was checked. Turn CONFIG_LTO off to have the stack checked")
        return 1

    with open(args.elf, "rb") as f:
        elf = Elf32(f.read())
    map_file = args.map or os.path.splitext(args.elf)[0] + ".map"
    build = args.build_dir or os.path.dirname(os.path.dirname(os.path.abspath(args.elf)))
    try:
        with open(map_file, encoding="utf-8", errors="replace") as f:
            code = CodeMap(f.read(), elf, compiled_here(build, args.objdump))
    except (OSError, ValueError) as e:
        print(f"workq stack: FAIL - {map_file}: {e}. Without the linker's map "
              "closed code cannot be left out, so nothing was read")
        return 1
    with tempfile.TemporaryDirectory() as folder:
        readable = os.path.join(folder, "readable.elf")
        with open(readable, "wb") as f:
            f.write(code.readable_elf())
        text = subprocess.run([args.objdump, "-d", "--no-show-raw-insn", readable],
                              capture_output=True, text=True, check=True).stdout
    code.drop_closed_symbols()
    fns = parse_disassembly(text, code.left_out)
    print(f"workq stack: {code.summary()}")
    handlers, unknown, elsewhere = work_handlers(elf, fns, config, code.source)
    if ("z_cstart" in fns and not handlers and not unknown and not elsewhere and
            not any(re.fullmatch(ANY_SUBMIT, base(n)) for n in fns)):
        print("workq stack: ok - nothing in the image is put on a work queue")
        return 0
    if elsewhere and not handlers and not unknown:
        users = system_queue_users(elf, fns)
        if not users:
            print(f"workq stack: ok - all {elsewhere} handlers run on other queues")
            return 0
        print(f"workq stack: FAIL - all {elsewhere} handlers that were found run on "
              f"other queues, but {', '.join(users)} can put work on the system "
              "work queue. A work item inside a struct is only seen if "
              "k_work_init() or k_work_init_delayable() sets it up")
        return 1
    if not handlers or "work_queue_main" not in fns:
        print("workq stack: FAIL - no work items or no work_queue_main in the "
              "image, so nothing was checked")
        return 1
    add_callbacks(fns)
    sys.setrecursionlimit(20000)
    deepest = Deepest(fns)
    depth, path = max((deepest(h) for h in sorted(handlers)),
                      key=lambda d: d[0])
    need = depth + fns["work_queue_main"].size + exception + args.allowance
    verdict = "ok" if need <= limit else "FAIL"
    pointers = sum(fns[n].pointer for n in reachable(fns, handlers))
    print(f"workq stack: not seen: what {pointers} calls through a pointer lead to, "
          "and any work item inside a struct that Z_WORK_INITIALIZER sets up")
    print(f"workq stack: {verdict} - needs {need} of {limit} bytes "
          f"({len(handlers)} handlers, {unknown} not found, deepest {depth} + queue "
          f"{fns['work_queue_main'].size} + exception {exception} + allowance "
          f"{args.allowance})")
    if verdict != "ok":
        print("  " + " > ".join(path))
        print("  Raise CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE, or move the work to "
              "a thread of its own.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
