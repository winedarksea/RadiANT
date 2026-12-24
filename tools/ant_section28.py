#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Section 28 of docs/radiant-actuator.md in one module: pairing on RadiANT
(28.1) and page 1 X_AUTH (28.2), both sides, as frozen at master f9e01a12
(rulings 12 and 13 of section 11.1).

Kept apart from tools/ant_component.py so a revision of section 28 touches
this file only. ant_component owns the frame codecs (pages 60 and 61, page
49 subpage 3) and calls this module through its ``Section28Hooks``
interface; it loads this module on first use, and its vector checker
(tools/check_ecomp_vectors.py) uses the keys below, so there is one encoder.

- Keys: ``k_p1``, ``bcast_wrap`` / ``bcast_wrap_fields`` / ``bcast_unwrap``
  (the 30-byte root set), ``xauth_window_tag``, ``check_byte7_chain``.
- ``ComponentSection28(x_auth=False, w=4)``: the component side, passed as
  ``make_component(kind, section28=ComponentSection28(...))``. Without one a
  component gets ``ComponentSection28()`` (pairing on, X_AUTH off).
- ``RadiantPairer``: the controller side of a window (28.1.2-28.1.6) and
  of the root set (28.2.4).
- ``XAuthReceiver``: a keyed receiver of page 1 (28.2.7, rules 1-12).
"""

from __future__ import annotations

import importlib.util
import random
import sys
from pathlib import Path


def _component_module():
    ac = globals().get("_AC")
    if ac is not None:
        return ac
    if "ant_component" in sys.modules:
        return sys.modules["ant_component"]
    spec = importlib.util.spec_from_file_location(
        "ant_component", Path(__file__).resolve().parent / "ant_component.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules["ant_component"] = module
    spec.loader.exec_module(module)
    return module


A = _component_module()
CRYPTO = A.CRYPTO

INDEX_LIMIT = 1 << 24              # the message index is a uint24 (28.2.2)
EPOCH_LIMIT = 1 << 16              # E is a uint16 (28.2.4)
ROUTINE_EVERY = 8                  # one routine window in eight (model)
SUBPAGE3_EVERY = 256               # messages (28.2.3)
SUBPAGE3_TOLERANCE = 2             # periods (28.2.7 rule 6)
QUERY_TAGGED_PERIODS = 4           # a tagged subpage 3 answers a Query (28.2.3)
EPOCH_CAP = 4096                   # ruling 13 (28.2.7 rules 5, 6)
TENTATIVES = 4                     # rule 5
TENTATIVE_LIFE_W = 16              # rule 5: dropped 16W messages after
ANCHOR_LIFE_PERIODS = 1200         # rule 9
SUSPENSION_PERIODS = 1024          # rule 3, a listener with no slot
ROOT_MISS_MESSAGES = 40            # 28.2.4: then Request Control again
# Frame 0 gives the window's time left in whole seconds, repeated for a step.
KEY_SLACK_MS = 500
ROOT_ASKS = 3                      # ... at most three times
MISMATCH_ASK_PERIODS = 256         # 28.2.5: at most once per 256 periods


def _le(value, n):
    return int(value).to_bytes(n, "little")


# --------------------------------------------------------------------------
# Keys (28.2.4, 28.2.6)
# --------------------------------------------------------------------------

def k_p1(k_bcast: bytes, epoch: int, base_devnum: int) -> bytes:
    """K_p1 = radiant_sec_kdf(K_bcast, "pg1", E, base_devnum)."""
    return CRYPTO.kdf(bytes(k_bcast), "pg1", epoch, base_devnum)


def _wrap_keys(k_slot, generation, base_devnum):
    return (CRYPTO.kdf(bytes(k_slot), "bkw", generation, base_devnum),
            CRYPTO.kdf(bytes(k_slot), "bkm", generation, base_devnum))


def _wrap_mac(k_mac, n, ct, tail, session_id, counter, slot):
    bound = _le(session_id, 4) + _le(counter, 4) + bytes([slot])
    return CRYPTO.cmac(k_mac, n + ct + tail + bound)[:8]


def bcast_wrap(k_slot: bytes, generation: int, base_devnum: int,
               k_bcast: bytes, w: int, session_id: int, counter: int,
               slot: int) -> bytes:
    """The 30-byte root set: ct (16) || mac (8) || G (4 LE) || W || 0xFF.
    The MAC covers n, ct, G, W and the session id, counter and slot of the
    Request Control the set answers, which are not on the air."""
    k_wrap, k_mac = _wrap_keys(k_slot, generation, base_devnum)
    n = CRYPTO.nonce_block(0, base_devnum, 0, 0x06)
    ct = CRYPTO.ctr_xor(k_wrap, n, bytes(k_bcast))
    tail = _le(generation, 4) + bytes([w])
    return ct + _wrap_mac(k_mac, n, ct, tail, session_id, counter, slot) + \
        tail + b"\xFF"


def bcast_wrap_fields(fields) -> bytes:
    """bcast_wrap from a vector's fields."""
    return bcast_wrap(bytes.fromhex(fields["k_slot"]), fields["generation"],
                      fields["base_devnum"], bytes.fromhex(fields["k_bcast"]),
                      fields["w"], fields["session_id"], fields["counter"],
                      fields["slot"])


def bcast_unwrap(k_slot: bytes, base_devnum: int, root_set: bytes,
                 session_id: int, counter: int, slot: int):
    """(K_bcast, G, W) from a root set that answers this Request Control,
    or None when its MAC does not verify."""
    root_set = bytes(root_set)
    if len(root_set) != A.PAIR_ROOT_SET or root_set[29] != 0xFF:
        return None
    ct, mac, tail = root_set[:16], root_set[16:24], root_set[24:29]
    generation = int.from_bytes(tail[:4], "little")
    w = tail[4]
    k_wrap, k_mac = _wrap_keys(k_slot, generation, base_devnum)
    n = CRYPTO.nonce_block(0, base_devnum, 0, 0x06)
    if _wrap_mac(k_mac, n, ct, tail, session_id, counter, slot) != mac:
        return None
    if w not in (2, 4, 8):
        return None
    return CRYPTO.ctr_xor(k_wrap, n, ct), generation, w


def xauth_window_tag(key: bytes, devnum: int, window_start: int,
                     packets) -> bytes:
    """trunc_8W(CMAC(K_p1, nonce_block || p_0[0..6] || ...)): epoch field
    the start index's bits 16-23, counter field its low 16 bits, domain
    0x02 (28.2.6)."""
    if not 0 <= window_start < INDEX_LIMIT:
        raise ValueError("the message index is 24 bits")
    message = CRYPTO.nonce_block(window_start >> 16, devnum,
                                 window_start & 0xFFFF, CRYPTO.DOM_SPREAD_MAC)
    for packet in packets:
        message += bytes(packet)[:7]
    return CRYPTO.cmac(bytes(key), message)[:len(packets)]


def check_byte7_chain(key, fields, pages):
    """A window vector's rules: W 2, 4 or 8, a start at a multiple of W,
    page 1 alone, and byte 7 of each page the previous window's tag byte
    (0x00 in the first window). Raises ValueError."""
    start, w = fields["window_start"], len(pages)
    if w not in (2, 4, 8):
        raise ValueError("W must be 2, 4 or 8")
    if start % w:
        raise ValueError("window_start is not a multiple of W")
    if any(p[0] != 1 for p in pages):
        raise ValueError("a component window holds page 1 alone")
    if start == 0:
        want = bytes(w)
    elif "previous_pages" in fields:
        prev = [bytes.fromhex(x) for x in fields["previous_pages"]]
        want = xauth_window_tag(key, fields["devnum"], start - len(prev), prev)
    else:
        raise ValueError("a window after the first needs previous_pages")
    for i, page in enumerate(pages):
        if page[7] != want[(start + i) % w]:
            raise ValueError("page %d byte 7 is %02X, not %02X"
                             % (i, page[7], want[(start + i) % w]))


# --------------------------------------------------------------------------
# The component side
# --------------------------------------------------------------------------

class ComponentSection28(A.Section28Hooks):
    """Section 28 at a component.

    - ``win``: the window's exchange (None when page 60 is off the air).
    - ``k_bcast``, ``generation``, ``w`` (fixed for the root), ``epoch``,
      ``epoch_t0``: the broadcast root and the key epoch (X_AUTH on).
    - ``flash_ok``: False models a failed flash write (fail closed, 28.2.4;
      a removal that needs a rotation fails, 28.2.5).
    - counts in ``component.pair_counts``: opened, completed, failed_two,
      pending_freed, ignored, rotations.
    """

    def __init__(self, x_auth=False, w=A.XAUTH_W_DEFAULT, k_bcast=None,
                 generation=0):
        if w not in (2, 4, 8):
            raise ValueError("W is 2, 4 or 8")
        self.x_auth = bool(x_auth)
        self.w = w
        self.k_bcast = bytes(k_bcast) if k_bcast is not None else None
        self.generation = generation
        self.epoch = -1                  # advanced before first use
        self.epoch_t0 = 0.0
        self.flash_ok = True
        self.win = None
        self.msg = 0
        self.root_queue = []             # (slot, session id, counter)
        self.root_frames = []
        self._freeing = False
        self._closing = False
        self._pages = {}                 # index -> page 1 as sent
        self._holes = set()
        self._last_stale = None
        self._last_gen_shown = None

    # -- bookkeeping ---------------------------------------------------

    @staticmethod
    def _count(c, what):
        c.pair_counts[what] = c.pair_counts.get(what, 0) + 1

    @property
    def keyed(self):
        """X_AUTH on and its state written (fail closed otherwise)."""
        return self.x_auth and self.flash_ok and self.k_bcast is not None

    def _new_epoch(self, c):
        self.epoch += 1
        if self.epoch >= EPOCH_LIMIT:
            return self._rotate(c)
        self._carry_stale(c)
        self.epoch_t0 = c.now
        self._pages, self._holes = {}, set()
        c.wake493 = True

    def _carry_stale(self, c):
        """Rebase the last stale-session answer onto the index of the epoch
        that starts now. The index restarts at 0, and one window in any 4W
        messages (28.2.6) counts message periods, not indexes: the answer
        keeps its distance as an index at or below 0, and one 4W or more
        back is forgotten."""
        if self._last_stale is None:
            return
        old = int((c.now - self.epoch_t0) / c.observer_period_ms() + 1e-6)
        gap = old - self._last_stale
        self._last_stale = -gap if gap < 4 * self.w else None

    def _rotate(self, c):
        """A new K_bcast (28.2.5): G + 1, E = 0, one record."""
        self.k_bcast = bytes(c.rng.getrandbits(8) for _ in range(16))
        self.generation = (self.generation + 1) & 0xFFFFFFFF
        self.epoch = 0
        self._carry_stale(c)
        self.epoch_t0 = c.now
        self._pages, self._holes = {}, set()
        if self.win is None:
            c.page60_over()                     # a frame of the old root's set
        self.root_queue, self.root_frames = [], []
        c.wake493 = True
        self._count(c, "rotations")

    # -- the message index (28.2.2) -----------------------------------

    def message_index(self, c):
        """Message periods since the key epoch began."""
        m = int((c.now - self.epoch_t0) / c.observer_period_ms() + 1e-6)
        if m >= INDEX_LIMIT:
            self._new_epoch(c)
            m = 0
        return m

    def page1_key(self, c):
        return k_p1(self.k_bcast, self.epoch, c.devnum)

    # -- hooks: sessions and slots ------------------------------------

    def session_started(self, c):
        if self.x_auth:
            if self.k_bcast is None:
                self.k_bcast = bytes(c.rng.getrandbits(8) for _ in range(16))
            self._new_epoch(c)

    def _rotates(self, slot):
        return (self.x_auth and slot.transport == A.TRANSPORT_RADIANT and
                slot.route != A.ROUTE_OPEN and not self._freeing)

    def may_remove(self, c, slot, cause):
        return self.flash_ok or not self._rotates(slot)

    def slot_removed(self, c, slot, cause):
        self.root_queue = [q for q in self.root_queue if q[0] != slot.index]
        if self.win is not None and self.win.get("slot") == slot.index:
            self.win["slot"] = None
        if self._rotates(slot):
            self._rotate(c)

    def confirm(self, c, slot):
        slot.pending = False
        self._count(c, "completed")
        if self.win is not None and self.win.get("slot") == slot.index:
            self.win["confirmed"] = True

    def request_control_accepted(self, c, slot, proc):
        """The root set answers every accepted Request Control of a slot
        that may hold the root (28.2.4)."""
        if not self.keyed or slot.pending or slot.route == A.ROUTE_OPEN or \
                slot.k_slot is None or proc.counter is None:
            return
        self.root_queue = [q for q in self.root_queue if q[0] != slot.index]
        self.root_queue.append((slot.index, c.session_id, proc.counter))

    # -- hooks: the window (28.1) --------------------------------------

    def window_opened(self, c):
        scalar = bytes(c.rng.getrandbits(8) for _ in range(32))
        c.page60_over()
        self.win = {"state": "taking", "scalar": scalar,
                    "pub": A.x25519_public(scalar), "held": {}, "first_t": None,
                    "last_t": None, "complete_t": None, "result": None,
                    "until": None, "slot": None, "confirmed": False,
                    "frame": 0}
        self._count(c, "opened")
        c.wake48 = True
        c._keep_awake()

    def window_closed(self, c):
        win = self.win
        if self._closing or win is None or win["state"] != "taking":
            return
        if win["held"]:
            self._result(c, A.PAIR_INCOMPLETE)
        else:
            self.win = None
            c.page60_over()

    def receive(self, c, data):
        win = self.win
        frame = A.decode_pairing_frame(data)
        if win is None or win["state"] != "taking" or frame["frame"] != "key" \
                or frame["page_number"] != A.PAGE_PAIRING_REPLY:
            self._count(c, "ignored")
            return None
        index, chunk = frame["index"], bytes.fromhex(frame["chunk"])
        held = win["held"].get(index)
        if held is not None:
            if held != chunk:                       # a second sender
                self._count(c, "failed_two")
                self._result(c, A.PAIR_FAILED)
            return None                             # a repeat
        win["held"][index] = chunk
        win["last_t"] = c.now
        if win["first_t"] is None:
            win["first_t"] = c.now
        if len(win["held"]) == A.PAIR_KEY_FRAMES:
            data = b"".join(win["held"][i] for i in range(A.PAIR_KEY_FRAMES))
            if not A.key_set_ok(data):
                self._result(c, A.PAIR_FAILED)      # a bad set check
            else:
                win["complete_t"] = c.now
                win["peer"] = data[:32]
        return None

    def _result(self, c, status, slot=0xFF, kid=0xFFFFFFFF):
        win = self.win
        win["state"] = "result"
        c.page60_over()         # the result goes next, not the window's frame
        win["result"] = A.encode_pairing_result(status, slot, kid)
        win["status"] = status
        win["until"] = c.now + (A.PAIR_PENDING_MS if status == A.PAIR_ACCEPTED
                                else A.PAIR_RESULT_MS)
        if c.window != A.WINDOW_CLOSED:
            self._closing = True
            c._close_window()
            self._closing = False

    def tick(self, c):
        win = self.win
        if win is None:
            return
        if win["state"] == "taking" and win["complete_t"] is None and \
                win["held"] and c.now - win["last_t"] >= A.PAIR_PARTIAL_DROP_MS:
            win["held"], win["first_t"] = {}, None    # a partial set dropped
        if win["state"] == "taking" and win["complete_t"] is not None and \
                c.now - win["complete_t"] >= A.PAIR_COLLECT_MS:
            peer = win["peer"]
            if A.x25519(win["scalar"], peer) == bytes(32):
                return self._result(c, A.PAIR_FAILED)  # a refused key
            key = A.k_slot_exchange(win["scalar"], peer)
            self._closing = True
            index = c.pair_radiant(key, route=A.ROUTE_WINDOW, pending=True)
            self._closing = False
            if index < 0:
                return self._result(c, A.PAIR_TABLE_FULL)
            win["slot"] = index
            return self._result(c, A.PAIR_ACCEPTED, index, A.key_id(key))
        if win["state"] == "result":
            if win["status"] == A.PAIR_ACCEPTED and win["confirmed"]:
                self.win = None
                c.page60_over()
            elif c.now >= win["until"]:
                index = win["slot"]
                if win["status"] == A.PAIR_ACCEPTED and index is not None:
                    slot = c.slot_of(index)
                    if slot is not None and slot.pending:
                        self._freeing = True        # not a removal (28.2.5)
                        c._remove_slot(index, cause=0)
                        self._freeing = False
                        self._count(c, "pending_freed")
                self.win = None
                c.page60_over()

    def keeps_awake(self, c):
        return self.win is not None or bool(self.root_frames) or \
            bool(self.root_queue)

    def _root_frames_for(self, c, entry):
        index, session_id, counter = entry
        slot = c.slot_of(index)
        if slot is None or slot.k_slot is None or not self.keyed:
            return []
        root_set = bcast_wrap(slot.k_slot, self.generation, c.devnum,
                              self.k_bcast, self.w, session_id, counter, index)
        return [A.encode_root_frame(i, root_set)
                for _ in range(A.PAIR_ROOT_PASSES)
                for i in range(A.PAIR_ROOT_FRAMES)]

    def pick(self, c, n):
        """Page 60 in the even messages while it is on the air (28.1.1):
        the window's frames, its result, then root sets."""
        if self.win is None and not self.root_frames and not self.root_queue:
            return None
        self.msg += 1
        if self.msg % 2:
            if self.msg % 32 == 1 and self.msg > 1:
                return c.page48()
            if self.msg % SUBPAGE3_EVERY == 3 and self.subpage3(c):
                return c.page49(3)
            return None                     # odd: page 1 or what must go
        win = self.win
        if win is not None and win["state"] == "taking":
            frame = A.PAIR_FRAME_ORDER[win["frame"] % len(A.PAIR_FRAME_ORDER)]
            win["frame"] += 1
            if frame == 0:
                return c.pairing_beacon()
            return A.encode_key_frame(A.PAGE_PAIRING, frame, win["pub"])
        if win is not None and win["state"] == "result" and not (
                win["status"] == A.PAIR_ACCEPTED and win["confirmed"]):
            return win["result"]
        if not self.root_frames and self.root_queue:
            index, _sid, counter = self.root_queue[0]
            if any(q[0] == index and q[1] == counter for q in c.tagged_q):
                return None     # the tagged answer goes first (28.2.4)
            self.root_frames = self._root_frames_for(c, self.root_queue.pop(0))
        if self.root_frames:
            return self.root_frames.pop(0)
        return None

    def routine_allowed(self, c, n):
        if self.win is not None or self.root_frames or self.root_queue:
            return False                       # routine pages pause (28.1.1)
        if self.keyed:
            m = self.message_index(c)
            return (m // self.w) % ROUTINE_EVERY == ROUTINE_EVERY - 1
        return True

    def stale_window_index(self, c):
        if not self.keyed:
            return None
        return self.message_index(c), self.w

    def power_lost(self, c):
        """RAM is gone: an open window ends unseen (no result frame), its
        key pair with it; a pending slot it made is freed, not removed
        (28.2.5); the root sets queued are dropped."""
        win = self.win
        if win is not None and win.get("slot") is not None:
            slot = c.slot_of(win["slot"])
            if slot is not None and slot.pending:
                self._freeing = True
                c._remove_slot(win["slot"], cause=0)
                self._freeing = False
                self._count(c, "pending_freed")
        self.win = None
        c.page60_over()
        self.root_queue, self.root_frames = [], []

    def stale_answer_allowed(self, c):
        """At most one stale-session window in any 4W messages (28.2.6)."""
        if not self.keyed:
            return A.Section28Hooks.stale_answer_allowed(self, c)
        m = self.message_index(c)
        if self._last_stale is not None and m - self._last_stale < 4 * self.w:
            return False
        self._last_stale = m
        return True

    # -- hooks: page 1 X_AUTH (28.2) -----------------------------------

    def x_auth_declared(self, c):
        return self.x_auth

    def subpage3(self, c):
        if not self.keyed:
            return None                         # fail closed
        return {"generation": self.generation & 0xFF, "key_epoch": self.epoch,
                "message_index": self.message_index(c)}

    def page1_byte7(self, c, page):
        """Byte m mod W of the previous window's tag; 0x00 in the first
        window of a key epoch or after a window with a hole."""
        if not self.keyed:
            return 0xFF
        m = self.message_index(c)
        if m in self._pages:
            return self._pages[m][7]
        w = self.w
        start = m - m % w
        prev = start - w
        if prev < 0:
            return 0x00
        pages = [self._pages.get(i) for i in range(prev, start)]
        if any(p is None for p in pages) or any(
                i in self._holes for i in range(prev, start)):
            return 0x00
        return xauth_window_tag(self.page1_key(c), c.devnum, prev,
                                pages)[m - start]

    def frozen_page1(self, c, page):
        """Every copy of page 1 in one period is the first (28.2.2)."""
        if not self.keyed:
            return page
        m = self.message_index(c)
        got = self._pages.setdefault(m, bytes(page))
        for old in [i for i in self._pages if i < m - 2 * self.w]:
            del self._pages[old]
        return got

    def page1_sent(self, c):
        """This index period has its page 1 already (frozen)."""
        return self.keyed and self.message_index(c) in self._pages

    def note_sent(self, c, page):
        if self.keyed and page[0] != 1:
            self._holes.add(self.message_index(c))


# --------------------------------------------------------------------------
# The controller side of a window (28.1.2-28.1.6) and of the root set
# --------------------------------------------------------------------------

class RadiantPairer:
    """A controller's pairing action, fed with what it hears:

    - ``candidate(devnum)`` when its search acquires a master;
    - ``hear(devnum, page)`` for each page from the master it tracks;
    - ``next_reply()``: the page 61 frame for the next reply slot, or None;
      then ``acked(ok)`` with that frame's outcome;
    - ``request_sent(session_id, counter)`` for each Request Control it
      sends on the slot (the root set answers one), and ``answered(ok)``
      when the tagged answer to the first one arrives, `ok` its success
      (a verified answer confirms the slot whatever its result, 28.1.6);
    - ``tick()`` after moving the clock.

    ``state``: searching, matching, keys, sending, result, confirming,
    joined, failed, table full. After joined, ``k_slot``, ``slot`` and
    ``devnum``; with X_AUTH, ``k_bcast``, ``generation`` and ``w`` once a
    root set unwraps. ``needs_root()`` says when to send Request Control
    again (28.2.4, 28.2.5).
    """

    def __init__(self, clock, window=A.WINDOW_REMOTE, kind=0, scalar=None,
                 seed=7):
        rng = random.Random(seed)
        self.clock = clock
        self.window = window
        self.kind = kind
        self.scalar = scalar or bytes(rng.getrandbits(8) for _ in range(32))
        self.pub = A.x25519_public(self.scalar)       # one per window
        self.my_set = A.pairing_key_set(self.pub)
        self.state = "searching"
        self.started = clock.now
        self.exclude = set()
        self.devnum = None
        self.since = None
        self.candidate_t = None
        self.asm = None
        self.asm_t = None                 # its first frame was heard
        self.peer = None
        self.k_slot = None
        self.slot = None
        self.reply_index = 0
        self.tries = 0
        self.x_auth = False
        self.root_chunks = {}
        self.k_bcast = None
        self.generation = None            # the highest G unwrapped
        self.w = None
        self.asked = None                 # (session id, counter, time)
        self.asks = 0
        self.mismatch_t = None
        self.last_mismatch_ask = None

    def _fail(self, why="failed"):
        self.state = why

    def candidate(self, devnum):
        if self.state != "searching" or devnum in self.exclude:
            return False
        self.devnum, self.since, self.state = devnum, self.clock.now, "matching"
        self.candidate_t = self.clock.now
        self.asm = None                   # another master's keys are not its own
        return True

    def _leave(self):
        """Not the one: the search goes on without it (28.1.2)."""
        self.exclude.add(self.devnum)
        self.devnum, self.state = None, "searching"

    def hear(self, devnum, page):
        page = bytes(page)
        if devnum != self.devnum:
            return self.state
        if page[0] == A.PAGE_DISCOVERY_2 and page[1] == 3:
            gen = A.decode_page(0, page)["generation"]
            if self.generation is not None and gen != self.generation & 0xFF:
                self.mismatch_t = self.clock.now
            return self.state
        if page[0] != A.PAGE_PAIRING:
            return self.state
        frame = A.decode_pairing_frame(page)
        if self.state == "matching" and frame["frame"] == "key":
            self.since = self.clock.now     # it has a window: wait for frame 0
            self._key(page)                 # and it need not come round again
        elif self.state == "matching" and frame["frame"] == "beacon":
            if frame["window"] != self.window or (
                    self.kind and frame["kind"] != self.kind):
                self._leave()               # not the window wanted
                return self.state
            if frame["room"] == 0:
                self._fail("table full")
                return self.state
            self.x_auth = bool(frame["x_auth"])
            self.state, self.since = "keys", self.clock.now
            if self.asm is not None and self.clock.now - self.asm_t > \
                    A.PAIR_WINDOW_MS + KEY_SLACK_MS - 1000 * frame["remaining_s"]:
                self.asm = None     # from before this window opened
            self._exchange()
        elif self.state == "keys" and frame["frame"] == "key":
            self._key(page)
            self._exchange()
        elif self.state == "result" and frame["frame"] == "result":
            if frame["status"] == A.PAIR_TABLE_FULL:
                self._fail("table full")
            elif frame["status"] != A.PAIR_ACCEPTED:
                self._fail()
            elif frame["key_id"] != A.key_id(self.k_slot):
                self._fail()                    # another set was taken
            else:
                self.slot = frame["slot"]
                self.state, self.since = "confirming", self.clock.now
        elif self.state == "joined" and frame["frame"] == "root":
            self.root_chunks[frame["index"]] = bytes.fromhex(frame["chunk"])
            if len(self.root_chunks) == A.PAIR_ROOT_FRAMES:
                self._unwrap()
        return self.state

    def _key(self, page):
        if self.asm is None:
            self.asm, self.asm_t = A.KeySetAssembler(A.PAGE_PAIRING), self.clock.now
        self.asm.feed(page)

    def _exchange(self):
        """With all six key frames, on the window wanted (28.1.2)."""
        if self.asm is None or len(self.asm.chunks) < A.PAIR_KEY_FRAMES:
            return
        data = b"".join(self.asm.chunks[i] for i in range(A.PAIR_KEY_FRAMES))
        if not A.key_set_ok(data):
            self.asm = None                         # start the set again
            return
        got = data[:32]
        if A.x25519(self.scalar, got) == bytes(32):
            self._fail()                            # a refused key
            return
        self.peer = got
        self.k_slot = A.k_slot_exchange(self.scalar, got)
        self.state, self.reply_index, self.tries = "sending", 0, 0

    def _unwrap(self):
        root_set = b"".join(self.root_chunks[i]
                            for i in range(A.PAIR_ROOT_FRAMES))
        self.root_chunks = {}
        if self.asked is None:
            return False
        got = bcast_unwrap(self.k_slot, self.devnum, root_set, self.asked[0],
                           self.asked[1], self.slot)
        if got is None:
            return False                  # not ours, or not this answer
        root, generation, w = got
        if self.generation is not None and generation < self.generation:
            return False                  # 28.2.4: never below the highest
        self.k_bcast, self.generation, self.w = root, generation, w
        self.asks = 0
        if self.mismatch_t is not None and self.asked[2] >= self.mismatch_t:
            self.mismatch_t = None
        return True

    def next_reply(self):
        if self.state != "sending":
            return None
        i = self.reply_index
        return bytes([A.PAGE_PAIRING_REPLY, i << 4 | (A.PAIR_KEY_FRAMES - 1)]) \
            + self.my_set[6 * i:6 * i + 6]

    def acked(self, ok):
        if self.state != "sending":
            return
        if ok:
            self.reply_index += 1
            self.tries = 0
            if self.reply_index == A.PAIR_KEY_FRAMES:
                self.state, self.since = "result", self.clock.now
        else:
            self.tries += 1
            if self.tries >= A.PAIR_FRAME_RETRIES:
                self._fail()

    def request_sent(self, session_id, counter):
        self.asked = (session_id, counter, self.clock.now)

    def answered(self, ok):
        """The tagged answer to the first Request Control arrived. It
        verifies under K_slot, so the slot is confirmed whatever its result
        (28.1.6); `ok` False (for example *rejected: not configured*) means
        describe the controller and ask again, not a failed pairing."""
        if self.state == "confirming":
            self.state = "joined"

    def needs_root(self, period_ms):
        """True when the controller should send Request Control again: no
        root set unwrapped 40 messages after its last ask (at most three
        times), or a generation mismatch (once per 256 periods)."""
        if self.state != "joined" or not self.x_auth or self.asked is None:
            return False
        now = self.clock.now
        if self.mismatch_t is not None:
            last = self.last_mismatch_ask
            if last is None or now - last >= MISMATCH_ASK_PERIODS * period_ms:
                self.last_mismatch_ask = now
                return True
            return False
        if self.k_bcast is None and self.asks < ROOT_ASKS and \
                now - self.asked[2] >= ROOT_MISS_MESSAGES * period_ms:
            self.asks += 1
            return True
        return False

    def tick(self):
        now = self.clock.now
        if self.state in ("joined", "failed", "table full"):
            return self.state
        if self.state == "matching" and (
                now - self.since >= A.PAIR_CANDIDATE_WAIT_MS or
                now - self.candidate_t >= A.PAIR_CANDIDATE_MAX_MS):
            self._leave()
        if self.state == "keys" and now - self.since >= A.PAIR_KEYS_WAIT_MS:
            self._fail()
        if self.state == "result" and now - self.since >= A.PAIR_RESULT_WAIT_MS:
            self._fail()
        if self.state == "confirming" and now - self.since >= \
                A.PAIR_ANSWER_WAIT_MS:
            self._fail()
        if self.state in ("searching", "matching") and now - self.started >= \
                A.PAIR_READY_MS:
            self._fail()
        return self.state


# --------------------------------------------------------------------------
# A keyed receiver of page 1 (28.2.7)
# --------------------------------------------------------------------------

class _Ref:
    """An anchor or a tentative anchor: an E, an index and a time."""

    def __init__(self, epoch, index, t):
        self.epoch, self.index, self.t = epoch, index, t
        self.heard = t
        self.pages = {}            # index -> first copy of page 1
        self.conflict = set()      # window starts with two different copies
        self.judged = set()
        self.last_ok = None        # start of the last verified window

    def at(self, now, period):
        return self.index + int(round((now - self.t) / period))


class XAuthReceiver:
    """Verifies a component's page 1. ``slot_holder`` True for a controller
    with a slot that may hold the root (rules 3, 5, 6 differ). Feed every
    page heard with ``hear(page, now)``; a slot holder feeds a tagged
    subpage 3 that answers its Query with ``hear_tagged_subpage3(page, now,
    query_t)``, and a new root with ``set_root``.

    ``verdicts``: (epoch, window start, ok); ``floor`` (E, start) or None;
    ``anchor`` a _Ref or None; ``tentatives``; ``suspended``."""

    def __init__(self, k_bcast, generation, w, devnum, period_ms,
                 base_devnum=None, slot_holder=False):
        self.k_bcast = bytes(k_bcast)
        self.generation = generation
        self.w = w
        self.devnum = devnum
        self.base_devnum = devnum if base_devnum is None else base_devnum
        self.period = period_ms
        self.slot_holder = slot_holder
        self.floor = None
        self.anchor = None
        self.anchor_failed = False
        self.tentatives = []
        self.turn = 0
        self.suspended = False
        self.mismatch_t = None
        self.last_verified = None
        self.tokens = 2.0          # one per W periods after one spare
        self.tokens_t = None
        self.verdicts = []
        self._keys = {}

    # -- keys and state -------------------------------------------------

    def _key(self, epoch):
        if epoch not in self._keys:
            self._keys[epoch] = k_p1(self.k_bcast, epoch, self.base_devnum)
        return self._keys[epoch]

    def set_root(self, k_bcast, generation, w):
        """A root of a new generation (a slot holder's root set, or the
        maker's app): the suspension ends; anchors go with the old root."""
        self.k_bcast, self.generation, self.w = bytes(k_bcast), generation, w
        self._keys = {}
        self.floor = self.anchor = None
        self.tentatives = []
        self.suspended, self.mismatch_t = False, None

    def _above_floor(self, epoch, start):
        return self.floor is None or (epoch, start) > self.floor

    def _within_cap(self, epoch):
        return self.floor is None or epoch <= self.floor[0] + EPOCH_CAP

    def _refill(self, now):
        if self.tokens_t is None:
            self.tokens_t = now
        self.tokens = min(2.0, self.tokens + (now - self.tokens_t) /
                          (self.w * self.period))
        self.tokens_t = now

    # -- subpage 3 --------------------------------------------------------

    def _generation_ok(self, sub, now):
        if sub["generation"] != self.generation & 0xFF:
            self.suspended, self.mismatch_t = True, now     # rule 3
            return False
        return True

    def _add_tentative(self, epoch, index, now):
        start = index - index % self.w
        if not self._above_floor(epoch, start) or not self._within_cap(epoch):
            return
        self.tentatives.append(_Ref(epoch, index, now))
        if len(self.tentatives) > TENTATIVES:
            self.tentatives.pop(0)                         # the oldest

    def hear_tagged_subpage3(self, page, now, query_t):
        """A slot holder's anchor (rule 5) and its move to a higher E
        (rule 6)."""
        if now - query_t > QUERY_TAGGED_PERIODS * self.period:
            return
        sub = A.decode_page(0, page)
        if not self._generation_ok(sub, now):
            return
        e, m = sub["key_epoch"], sub["message_index"]
        if not self._above_floor(e, m - m % self.w):
            return
        if self.anchor is None or e > self.anchor.epoch:
            self.anchor, self.anchor_failed = _Ref(e, m, now), False
            self.last_verified = now

    def _clear_subpage3(self, sub, now):
        if not self._generation_ok(sub, now):
            return
        if self.slot_holder:
            return                         # anchors only from a tagged one
        e, m = sub["key_epoch"], sub["message_index"]
        if self.anchor is None:
            self._add_tentative(e, m, now)                 # rule 5
        elif e > self.anchor.epoch:
            self._add_tentative(e, m, now)                 # rule 6
        # same E: agrees within 2 periods or is ignored; it moves nothing

    # -- page 1 -----------------------------------------------------------

    def hear(self, page, now):
        page = bytes(page)
        self._expire(now)
        if page[0] == A.PAGE_DISCOVERY_2 and page[1] == 3:
            self._clear_subpage3(A.decode_page(0, page), now)
            return None
        if page[0] != 1:
            return None
        refs = ([self.anchor] if self.anchor else []) + self.tentatives
        for ref in refs:
            m = ref.at(now, self.period)
            held = ref.pages.setdefault(m, page)
            if held != page:                               # rule 2
                ref.conflict.add(m - m % self.w)
        return self._judge_all(now)

    def _expire(self, now):
        if not self.slot_holder and self.suspended and self.mismatch_t is not \
                None and now - self.mismatch_t >= SUSPENSION_PERIODS * self.period:
            self.suspended = False                         # rule 3
        if self.anchor is not None and now - (self.last_verified or
                                              self.anchor.heard) >= \
                ANCHOR_LIFE_PERIODS * self.period:
            self.anchor = None                             # rule 9
        life = TENTATIVE_LIFE_W * self.w * self.period
        self.tentatives = [t for t in self.tentatives if now - t.heard < life]

    def _ready(self, ref, now):
        """The window before the current one under ref, if its tag bytes
        are all heard and it is not judged yet."""
        m = ref.at(now, self.period)
        start = m - m % self.w
        prev = start - self.w
        if prev < 0 or prev in ref.judged:
            return None
        if any(i not in ref.pages for i in range(prev, start + self.w)):
            return None
        return prev

    def _judge_all(self, now):
        self._refill(now)
        got = None
        if self.anchor is not None and not self.anchor_failed:
            prev = self._ready(self.anchor, now)
            if prev is not None:
                got = self._judge(self.anchor, prev, now)
                if not got:
                    self.anchor_failed = True              # rule 8
        candidates = list(self.tentatives)
        if self.anchor is not None and self.anchor_failed:
            candidates.append(self.anchor)
        ready = [(ref, self._ready(ref, now)) for ref in candidates]
        ready = [(ref, prev) for ref, prev in ready if prev is not None]
        if ready and self.tokens >= 1.0:
            ref, prev = ready[self.turn % len(ready)]
            self.turn += 1
            ok = self._judge(ref, prev, now)
            got = ok if got is None else got
        for ref, prev in ready:
            ref.judged.add(prev)            # one judgement per window
        return got

    def _judge(self, ref, prev, now):
        ref.judged.add(prev)
        w = self.w
        pages = [ref.pages[i] for i in range(prev, prev + w)]
        tags = bytes(ref.pages[i][7] for i in range(prev + w, prev + 2 * w))
        want = xauth_window_tag(self._key(ref.epoch), self.devnum, prev, pages)
        ok = (tags == want and prev not in ref.conflict and
              prev + w not in ref.conflict and
              self._above_floor(ref.epoch, prev) and not self.suspended)
        if not ok:                                         # rule 8: charged
            self.tokens = max(0.0, self.tokens - 1.0)
        self.verdicts.append((ref.epoch, prev, ok))
        if not ok:
            ref.last_ok = None
            return False
        if ref is not self.anchor:                         # rule 5: adopted
            self.anchor, self.tentatives = ref, []
        self.anchor_failed = False
        # rule 7: slew at most 1/16 of a period; the floor after two in a row
        m = prev + w
        expected = ref.t + (m - ref.index) * self.period
        heard_t = now - (ref.at(now, self.period) - m) * self.period
        slew = max(-self.period / 16, min(self.period / 16,
                                          heard_t - expected))
        ref.t += slew
        if ref.last_ok == prev - w:
            self.floor = max(self.floor or (ref.epoch, prev), (ref.epoch, prev))
        ref.last_ok = prev
        self.last_verified = now
        for i in [i for i in ref.pages if i < prev - w]:
            del ref.pages[i]
        return True
