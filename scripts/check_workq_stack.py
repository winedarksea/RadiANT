# SPDX-License-Identifier: Apache-2.0

"""Fail a build whose system work queue stack is smaller than its work needs.

Why this exists (2026-12-22): a gear changer's front stopped dead on the bench,
"USAGE FAULT, Stack overflow, current thread sysworkq". Its work items open and
close a RadiANT channel, which runs a whole scheduler pass, on Zephyr's default
of 1024 bytes. It ran for 25 minutes first, because the deep path is taken only
when the radio happens to be idle.

This reads the linked image, so it needs no list that somebody has to keep:

  * every statically defined work item (K_WORK_DEFINE, K_WORK_DELAYABLE_DEFINE:
    known by its contents, or by a name that ends in `work`) gives its handler,
    and so does every call of k_work_init() and k_work_init_delayable();
  * handlers in OTHER_QUEUES run on a queue of their own and are left out;
  * the disassembly gives each function's frame and its calls;
  * calls through a pointer are followed for the callbacks in CALLBACKS below;
    an allowance covers the rest.

The need is the deepest handler + the queue thread's own frames + one exception
frame + the allowance. It is an estimate. It can be too high, because it knows
which function calls which and not under what condition. It does not see a
pointer call that is not in CALLBACKS, nor a handler passed to k_work_init() in
a variable (counted in the output as "not found").
scripts/check_stack_budget.py checks chains named by hand; this finds them.
"""

import argparse
import re
import struct
import subprocess
import sys

# caller -> callees through a pointer (regular expressions on whole names)
CALLBACKS = [
    # radiant_sched.c's owner callbacks
    (r"pass|pass_step|notify_done|arm_next|arm_rx_window|arm_tx_op",
     r"api_sched_done|api_sched_armed"),
    # radiant_transfer.c's io
    (r"radiant_transfer_\w+|arm_\w+", r"api_xfer_\w+"),
    # a kind's operations (struct radiant_act_ops)
    (r"command|op_\w+|act|input_\w+|radiant_act_advance",
     r"radiant_act_(shifting|aero|fan|brake|dropper|tire|suspension|strength)_\w+"),
    # a kind's button and reset (struct eq_kind)
    (r"button_fn|pair_start|next_window|second_runs|pairing_light|reset|reset_fn|eq_reset\w*",
     r"gp_button|gp_window|fwd_forget|mem_forget"),
    # settings and the flash under it
    (r"settings_save_one|settings_delete", r"settings_nvs_save"),
    (r"nvs_\w+", r"flash_nrf_\w+|flash_nrf_rram\w*|nrf_rram\w*"),
]

# Handlers that never run on the system work queue: name -> the .config symbol
# that must be y for that, or None. Each was read in the source that submits
# it. A handler that is missing here is counted, so a gap errs on the safe side.
OTHER_QUEUES = {
    # zephyr/modules/openthread/openthread.c: openthread_work_q
    "openthread_process": None,
    # zephyr/subsys/bluetooth/host: BT RX WQ, bt_long_wq, bt_tx_processor_workq
    "rx_work_handler": "CONFIG_BT_RECV_WORKQ_BT",
    "generate_pub_key": "CONFIG_BT_LONG_WQ",
    "generate_dh_key": "CONFIG_BT_LONG_WQ",
    "db_hash_process": "CONFIG_BT_LONG_WQ",
    "tx_processor": "CONFIG_BT_TX_PROCESSOR_THREAD",
    # nrf/subsys/mpsl/init, nrf/subsys/bluetooth/controller: mpsl_work_submit()
    "mpsl_low_prio_work_handler": None,
    "mpsl_calibration_work_handler": None,
    "receive_work_handler": None,
    # radiant/src/radiant_radio_nrf_gate_mpsl.c: gate_wq
    "request_work_fn": None,
    "denied_work_fn": None,
    # apps/common/app_restart.c: the bench command that overflows the stack
    "overflow_fn": None,
}

# A failed assertion ends the image, so what it prints on the way is not work.
ENDS = {"assert_print"}

# Paths tried inside one group of functions that call each other, before the
# sum of the group's frames is taken instead.
MAX_STEPS = 200000

_CLONE = re.compile(r"\.(constprop|isra|part|cold|lto_priv)(\.\d+)*$")


def base(name):
    return _CLONE.sub("", name)


class Fn:
    __slots__ = ("size", "calls", "pointer", "inits")

    def __init__(self):
        self.size = 0
        self.calls = set()
        self.pointer = False
        self.inits = []     # handlers given to k_work_init*(): where the
                            # address is stored, or None if it is not a constant


def _regs(text):
    n = 0
    for part in text.split(","):
        m = re.match(r"\s*[rsd](\d+)-[rsd](\d+)", part)
        n += int(m[2]) - int(m[1]) + 1 if m else 1
    return n


def parse_disassembly(text):
    """Function name -> Fn. Frames are summed over the whole function, so one
    that adjusts its stack on two paths counts both: never too small."""
    fns = {}
    fn = name = r1 = None
    for line in text.splitlines():
        m = re.match(r"^[0-9a-f]+ <(.+)>:$", line)
        if m:
            name = m[1]
            fn = fns.setdefault(name, Fn())
            r1 = None
            continue
        m = re.match(r"\s+[0-9a-f]+:\s+(\S+)\s*(.*)", line)
        if fn is None or not m:
            continue
        op, args = m[1], m[2]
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
        if re.match(r"r1\b", args) and not op.startswith(("cmp", "cb", "tst", "str")):
            m = re.search(r"\[pc, #\d+\].*\(([0-9a-f]+) <", args)
            r1 = int(m[1], 16) if m and op.startswith("ldr") else None
        elif op.startswith(("ldrd", "ldm")) and re.search(r"\br1\b", args):
            r1 = None
        if re.search(r"<k_work_init(_delayable)?>", args):
            fn.inits.append(r1)
        if op.startswith("bl"):         # a call may change r1
            r1 = None
        if op.startswith("blx") and "<" not in args:
            fn.pointer = True
        elif op.startswith("b"):        # bl, and b or b.w as a tail call
            m = re.search(r"<([^>+]+)>", args)
            if m and m[1] != name:
                fn.calls.add(m[1])
        elif op.startswith("bx") and "lr" not in args:
            fn.pointer = True
    return fns


def add_callbacks(fns, table=None):
    for fn_name, fn in fns.items():
        if base(fn_name) in ENDS:
            fn.calls.clear()
            continue
        if not fn.pointer:
            continue
        for caller, callee in CALLBACKS if table is None else table:
            if re.fullmatch(caller, base(fn_name)):
                fn.calls.update(n for n in fns if n != fn_name and
                                re.fullmatch(callee, base(n)))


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
        for s in self.sections:
            if s[1] != 2:               # SHT_SYMTAB
                continue
            strings = self.sections[s[6]][4]
            for off in range(s[4], s[4] + s[5], 16):
                name, value, size, info = struct.unpack_from("<IIIB", data, off)
                end = data.index(b"\0", strings + name)
                self.symbols.append((data[strings + name:end].decode(), value,
                                     size, info & 15))

    def writable(self, address):
        return any(s[2] & 1 and s[3] <= address < s[3] + s[5]
                   for s in self.sections)

    def word(self, address):
        for s in self.sections:
            if s[1] == 1 and s[3] <= address and address + 4 <= s[3] + s[5]:
                return struct.unpack_from("<I", self.data,
                                          s[4] + address - s[3])[0]
        return None


def work_handlers(elf, fns, config):
    """(handler name -> the work item's name or the function that initialises
    it, how many initialisations have a handler that is not a constant, how
    many handlers run on another queue)."""
    functions = {}
    for name, value, _, kind in elf.symbols:
        if kind == 2:
            functions.setdefault(value & ~1, name)
    found = {}
    for name, value, size, kind in elf.symbols:
        if kind != 1 or size < 16 or name == "__stdout":
            continue
        # struct k_work: node, handler, queue, flags. In a static item node and
        # queue are 0 and flags is 0, or K_WORK_DELAYABLE. The handler is 0
        # until k_work_init() runs.
        node, handler, queue, flags = (elf.word(value + n) for n in (0, 4, 8, 12))
        handler = functions.get((handler or 0) & ~1)
        if handler in fns and (
                re.search(r"work(\.\d+)?$", name) or
                elf.writable(value) and node == queue == 0 and
                (flags == 0x100 or flags == 0 and size == 16)):
            found[handler] = name
    unknown = 0
    for name, fn in fns.items():
        for at in fn.inits:
            handler = functions.get((elf.word(at) or 0) & ~1) if at else None
            if handler in fns:
                found[handler] = name
            else:
                unknown += 1
    every = len(found)
    for handler in list(found):
        symbol = OTHER_QUEUES.get(base(handler), "")
        if symbol is None or (symbol and config_value(config, symbol) == "y"):
            del found[handler]
    return found, unknown, every - len(found)


def config_value(text, symbol):
    m = re.search(rf"^{symbol}=(.*)$", text, re.MULTILINE)
    return m[1] if m else None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--elf", required=True)
    ap.add_argument("--config", required=True, help="the image's .config")
    ap.add_argument("--objdump", required=True)
    ap.add_argument("--allowance", type=int, default=256,
                    help="bytes for pointer calls that are not followed")
    args = ap.parse_args(argv)

    with open(args.config, encoding="utf-8", errors="replace") as f:
        config = f.read()
    limit = int(config_value(config, "CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE") or 0)
    exception = 104 if config_value(config, "CONFIG_FPU") == "y" else 32

    with open(args.elf, "rb") as f:
        elf = Elf32(f.read())
    text = subprocess.run([args.objdump, "-d", "--no-show-raw-insn", args.elf],
                          capture_output=True, text=True, check=True).stdout
    fns = parse_disassembly(text)
    handlers, unknown, elsewhere = work_handlers(elf, fns, config)
    if ("z_cstart" in fns and "work_queue_main" not in fns and
            not any(re.match(r"k_work_(submit|schedule|reschedule)", n) for n in fns)):
        print("workq stack: ok - no system work queue in the image")
        return 0
    if elsewhere and not handlers and not unknown:
        print(f"workq stack: ok - all {elsewhere} handlers run on other queues")
        return 0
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
