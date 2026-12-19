#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Section 28 of docs/radiant-actuator.md in one module: pairing on RadiANT
(28.1) and page 1 X_AUTH (28.2), both sides.

Kept apart from tools/ant_component.py so a revision of section 28 touches
this file only. ant_component owns the frame codecs (pages 60 and 61, page
49 subpage 3) and calls this module through the ``Section28Hooks``
interface; it loads this module on first use.

- Keys: ``k_p1``, ``bcast_wrap`` / ``bcast_unwrap``, ``xauth_window_tag``.
- ``ComponentSection28(x_auth=False, w=4)``: the component side, passed as
  ``make_component(kind, section28=ComponentSection28(...))``. Without one a
  component gets ``ComponentSection28()`` (pairing on, X_AUTH off).
- ``RadiantPairer``: the controller side of a window (28.1.2-28.1.6).
- ``XAuthReceiver``: a keyed receiver of page 1 (28.2.7).

PROVISIONAL (2026-12-18): a second revision of section 28 after its
security review will change the X_AUTH key or nonce (W bound in), how the
generation G is delivered (authenticated, monotonic), the anchor and floor
rules, and the pending-slot confirmation. This module follows the text at
b58037a1 for those parts (``k_p1``, ``xauth_window_tag``, ``bcast_wrap``,
``XAuthReceiver``, ``RadiantPairer._unwrap``,
``ComponentSection28.request_control_accepted``); the window's frames and
its collection rules are the stable part.
"""

from __future__ import annotations

import importlib.util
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
ANCHOR_DROP_MS = 600000.0          # 28.2.7 rule 6
SUBPAGE3_TOLERANCE = 2             # periods, 28.2.7 rule 4
ROOT_MISS_MESSAGES = 32            # 28.2.4: no root within 32 messages
ROOT_ASKS = 3                      # ... then Request Control again, 3 times
GENERATION_SEARCH = 256            # controller: generations it will try


# --------------------------------------------------------------------------
# Keys (28.2.4, 28.2.6)
# --------------------------------------------------------------------------

def k_p1(k_bcast: bytes, epoch: int, base_devnum: int) -> bytes:
    """K_p1 = radiant_sec_kdf(K_bcast, "pg1", E, base_devnum)."""
    return CRYPTO.kdf(bytes(k_bcast), "pg1", epoch, base_devnum)


def _wrap_keys(k_slot, generation, base_devnum):
    return (CRYPTO.kdf(bytes(k_slot), "bkw", generation, base_devnum),
            CRYPTO.kdf(bytes(k_slot), "bkm", generation, base_devnum))


def bcast_wrap(k_slot: bytes, generation: int, base_devnum: int,
               k_bcast: bytes) -> bytes:
    """The 24 bytes ct || trunc64(CMAC(K_wmac, n || ct)), n =
    nonce_block(0, base_devnum, 0, 0x06), keys from K_slot and G."""
    k_wrap, k_mac = _wrap_keys(k_slot, generation, base_devnum)
    n = CRYPTO.nonce_block(0, base_devnum, 0, 0x06)
    ct = CRYPTO.ctr_xor(k_wrap, n, bytes(k_bcast))
    return ct + CRYPTO.cmac(k_mac, n + ct)[:8]


def bcast_unwrap(k_slot: bytes, generation: int, base_devnum: int,
                 wrapped: bytes):
    """K_bcast, or None when the MAC does not verify."""
    k_wrap, k_mac = _wrap_keys(k_slot, generation, base_devnum)
    n = CRYPTO.nonce_block(0, base_devnum, 0, 0x06)
    ct, mac = bytes(wrapped[:16]), bytes(wrapped[16:24])
    if CRYPTO.cmac(k_mac, n + ct)[:8] != mac:
        return None
    return CRYPTO.ctr_xor(k_wrap, n, ct)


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


# --------------------------------------------------------------------------
# The component side
# --------------------------------------------------------------------------

class ComponentSection28(A.Section28Hooks):
    """Section 28 at a component. Its state:

    - ``win``: the window's exchange (None when page 60 is off the air):
      ``state`` taking, result or root; the held page 61 frames; the
      result frame; the pending slot.
    - ``k_bcast``, ``generation``, ``epoch``, ``epoch_t0``: the broadcast
      root and the key epoch (with X_AUTH on).
    - counts in ``component.pair_counts``: opened, completed, failed_two,
      pending_freed, ignored.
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
        self.win = None
        self.msg = 0
        self.root_queue = []             # slot indices awaiting the root
        self.root_frames = []
        self.root_to = None
        self._closing = False
        self._pages = {}                 # index -> page 1 bytes absorbed
        self._holes = set()

    # -- bookkeeping ---------------------------------------------------

    @staticmethod
    def _count(c, what):
        c.pair_counts[what] = c.pair_counts.get(what, 0) + 1

    def _ensure_root(self, c):
        if self.k_bcast is None:
            self.k_bcast = bytes(c.rng.getrandbits(8) for _ in range(16))

    def _new_epoch(self, c):
        self.epoch += 1
        if self.epoch >= EPOCH_LIMIT:
            return self._rotate(c)
        self.epoch_t0 = c.now
        self._pages, self._holes = {}, set()
        c.wake493 = True

    def _rotate(self, c):
        """A new K_bcast (28.2.5): G advances, E starts again at 0."""
        self.k_bcast = bytes(c.rng.getrandbits(8) for _ in range(16))
        self.generation = (self.generation + 1) & 0xFFFFFFFF
        self.epoch = 0
        self.epoch_t0 = c.now
        self._pages, self._holes = {}, set()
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
            self._ensure_root(c)
            self._new_epoch(c)

    def slot_removed(self, c, slot, cause):
        if slot.index in self.root_queue:
            self.root_queue.remove(slot.index)
        if self.win is not None and self.win.get("slot") == slot.index:
            self.win["slot"] = None
        if self.x_auth and slot.root_gen is not None and cause != 2:
            self._rotate(c)

    def request_control_accepted(self, c, slot):
        win = self.win
        if slot.pending:
            slot.pending = False
            self._count(c, "completed")
            if win is not None and win.get("slot") == slot.index:
                win["confirmed"] = True
        if self.x_auth and slot.index not in self.root_queue:
            self.root_queue.append(slot.index)
            slot.root_gen = self.generation

    # -- hooks: the window (28.1) --------------------------------------

    def window_opened(self, c):
        scalar = bytes(c.rng.getrandbits(8) for _ in range(32))
        self.win = {"state": "taking", "scalar": scalar,
                    "pub": A.x25519_public(scalar), "held": {}, "first_t": None,
                    "complete_t": None, "result": None, "until": None,
                    "slot": None, "confirmed": False, "frame": 0, "msg": 0}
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
        if win["first_t"] is None:
            win["first_t"] = c.now
        if len(win["held"]) == A.PAIR_KEY_FRAMES:
            data = b"".join(win["held"][i] for i in range(A.PAIR_KEY_FRAMES))
            if not A.key_set_ok(data):
                self._count(c, "failed_two")
                self._result(c, A.PAIR_FAILED)
            else:
                win["complete_t"] = c.now
                win["peer"] = data[:32]
        return None

    def _result(self, c, status, slot=0xFF, kid=0xFFFFFFFF):
        win = self.win
        win["state"] = "result"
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
        if win["state"] == "taking" and win["complete_t"] is not None and \
                c.now - win["complete_t"] >= A.PAIR_COLLECT_MS:
            peer = win["peer"]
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
            elif c.now >= win["until"]:
                index = win["slot"]
                if win["status"] == A.PAIR_ACCEPTED and index is not None:
                    slot = c.slot_of(index)
                    if slot is not None and slot.pending:
                        c._remove_slot(index, cause=0)
                        self._count(c, "pending_freed")
                self.win = None

    def keeps_awake(self, c):
        return self.win is not None or bool(self.root_frames) or \
            bool(self.root_queue)

    def _root_frames_for(self, c, index):
        slot = c.slot_of(index)
        if slot is None or slot.k_slot is None:
            return []
        wrapped = bcast_wrap(slot.k_slot, self.generation, c.devnum,
                             self.k_bcast)
        return [A.encode_root_frame(i, wrapped)
                for _ in range(A.PAIR_ROOT_PASSES)
                for i in range(A.PAIR_ROOT_FRAMES)]

    def pick(self, c, n):
        """Page 60 in the even messages while it is on the air (28.1.1):
        the window's frames, its result, then the wrapped roots."""
        if self.win is None and not self.root_frames and not self.root_queue:
            return None
        self.msg += 1
        if self.msg % 2:
            if self.msg % 32 == 1 and self.msg > 1:
                return c.page48()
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
            self.root_to = self.root_queue.pop(0)
            self.root_frames = self._root_frames_for(c, self.root_to)
        if self.root_frames:
            return self.root_frames.pop(0)
        return None

    def routine_allowed(self, c, n):
        if self.win is not None or self.root_frames or self.root_queue:
            return False                       # routine pages pause (28.1.1)
        if self.x_auth:
            m = self.message_index(c)
            return (m // self.w) % ROUTINE_EVERY == ROUTINE_EVERY - 1
        return True

    # -- hooks: page 1 X_AUTH (28.2) -----------------------------------

    def x_auth_declared(self, c):
        return self.x_auth

    def subpage3(self, c):
        if not self.x_auth:
            return None
        return {"w": self.w, "generation": self.generation & 0x0F,
                "key_epoch": self.epoch, "message_index": self.message_index(c)}

    def page1_byte7(self, c, page):
        """Byte m mod W of the previous window's tag; 0x00 in the first
        window of a key epoch or after a window with a hole."""
        if not self.x_auth:
            return 0xFF
        m = self.message_index(c)
        w = self.w
        self._pages.setdefault(m, bytes(page))
        start = m - m % w
        prev = start - w
        if prev < 0:
            return 0x00
        pages = [self._pages.get(i) for i in range(prev, start)]
        if any(p is None for p in pages) or any(
                i in self._holes for i in range(prev, start)):
            return 0x00
        for old in [i for i in self._pages if i < prev]:
            del self._pages[old]
        return xauth_window_tag(self.page1_key(c), c.devnum, prev, pages)[m - start]

    def note_sent(self, c, page):
        if self.x_auth and page[0] != 1:
            self._holes.add(self.message_index(c))


# --------------------------------------------------------------------------
# The controller side of a window (28.1.2-28.1.6)
# --------------------------------------------------------------------------

class RadiantPairer:
    """A controller's pairing action, fed with what it hears:

    - ``candidate(devnum)`` when its search acquires a master;
    - ``hear(devnum, page)`` for each page from the master it tracks;
    - ``next_reply()``: the page 61 frame for the next reply slot, or None;
      then ``acked(ok)`` with that frame's outcome;
    - ``answered(ok)`` with the outcome of its Request Control on the slot;
    - ``tick()`` after moving the clock.

    ``state``: searching, matching, keys, sending, result, confirming,
    joined, failed, table full. After joined, ``k_slot``, ``slot`` and
    ``devnum``; with X_AUTH, ``k_bcast`` once a root unwraps.
    """

    def __init__(self, clock, window=A.WINDOW_REMOTE, kind=0, scalar=None,
                 seed=7):
        import random
        rng = random.Random(seed)
        self.clock = clock
        self.window = window
        self.kind = kind
        self.scalar = scalar or bytes(rng.getrandbits(8) for _ in range(32))
        self.pub = A.x25519_public(self.scalar)
        self.my_set = A.pairing_key_set(self.pub)
        self.state = "searching"
        self.started = clock.now
        self.exclude = set()
        self.devnum = None
        self.since = None
        self.asm = None
        self.peer = None
        self.k_slot = None
        self.slot = None
        self.reply_index = 0
        self.tries = 0
        self.root_chunks = {}
        self.k_bcast = None
        self.generation_low = None
        self.generation = None
        self.x_auth = False

    def _fail(self, why="failed"):
        self.state = why

    def candidate(self, devnum):
        if self.state != "searching" or devnum in self.exclude:
            return False
        self.devnum, self.since, self.state = devnum, self.clock.now, "matching"
        return True

    def hear(self, devnum, page):
        page = bytes(page)
        if devnum != self.devnum:
            return self.state
        if page[0] == A.PAGE_DISCOVERY_2 and page[1] == 3:
            self.generation_low = A.decode_page(0, page)["generation"]
            return self.state
        if page[0] != A.PAGE_PAIRING:
            return self.state
        frame = A.decode_pairing_frame(page)
        if self.state == "matching" and frame["frame"] == "beacon":
            if frame["window"] != self.window or (
                    self.kind and frame["kind"] != self.kind):
                return self.state
            if frame["room"] == 0:
                self._fail("table full")
                return self.state
            self.x_auth = bool(frame["x_auth"])
            self.state, self.since = "keys", self.clock.now
            self.asm = A.KeySetAssembler(A.PAGE_PAIRING)
        elif self.state == "keys" and frame["frame"] == "key":
            got = self.asm.feed(page)
            if got is False:
                self.asm = A.KeySetAssembler(A.PAGE_PAIRING)
            elif got:
                self.peer = got
                self.k_slot = A.k_slot_exchange(self.scalar, got)
                self.state, self.reply_index, self.tries = "sending", 0, 0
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

    def _unwrap(self):
        wrapped = b"".join(self.root_chunks[i]
                           for i in range(A.PAIR_ROOT_FRAMES))
        self.root_chunks = {}
        first = 0 if self.generation is None else self.generation
        for g in range(first, first + GENERATION_SEARCH):
            if self.generation_low is not None and g & 0x0F != \
                    self.generation_low:
                continue
            root = bcast_unwrap(self.k_slot, g, self.devnum, wrapped)
            if root is not None:
                self.k_bcast, self.generation = root, g
                return True
        return False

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

    def answered(self, ok):
        if self.state == "confirming":
            if ok:
                self.state = "joined"
            else:
                self._fail()

    def tick(self):
        now = self.clock.now
        if self.state in ("joined", "failed", "table full"):
            return self.state
        if self.state == "matching" and now - self.since >= \
                A.PAIR_CANDIDATE_WAIT_MS:
            self.exclude.add(self.devnum)
            self.devnum, self.state = None, "searching"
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

class XAuthReceiver:
    """Verifies a component's page 1 X_AUTH. Feed ``hear(page, now)`` with
    every page heard (one per message period). ``verdicts`` collects
    ``(epoch, window_start, ok)``; ``floor`` is the highest verified
    (epoch, start); ``anchor`` (epoch, index, time) or None."""

    def __init__(self, k_bcast, generation, devnum, period_ms,
                 base_devnum=None, w=A.XAUTH_W_DEFAULT):
        self.k_bcast = bytes(k_bcast)
        self.generation = generation
        self.devnum = devnum
        self.base_devnum = devnum if base_devnum is None else base_devnum
        self.period = period_ms
        self.w = w
        self.floor = None
        self.anchor = None
        self.tentative = None
        self.last_verified = None
        self.stale = False
        self.verdicts = []
        self._pages = {}                       # (E, index) -> page
        self._judged = set()

    def set_root(self, k_bcast, generation):
        """A new root (28.2.5): the floor stays with the old root."""
        self.k_bcast, self.generation = bytes(k_bcast), generation
        self.floor = self.anchor = self.tentative = None
        self.stale = False

    def _above_floor(self, epoch, start):
        if self.floor is None:
            return True
        return (epoch, start) > self.floor

    def _index(self, ref, now):
        return ref[1] + int(round((now - ref[2]) / self.period))

    def hear(self, page, now):
        page = bytes(page)
        if self.anchor is not None and self.last_verified is not None and \
                now - self.last_verified >= ANCHOR_DROP_MS:
            self.anchor = None                 # rule 6; the floor stays
        if page[0] == A.PAGE_DISCOVERY_2 and page[1] == 3:
            return self._subpage3(A.decode_page(0, page), now)
        if page[0] != 1:
            return None
        got = None
        for ref in (self.anchor, self.tentative):
            if ref is None:
                continue
            m = self._index(ref, now)
            self._pages[(ref[0], m)] = page
            got = self._judge(ref, m, now) if got is None else got
        return got

    def _subpage3(self, sub, now):
        if sub["generation"] != self.generation & 0x0F:
            self.stale = True                  # 28.2.5: not our root
            return None
        self.w = sub["w"]
        e, m = sub["key_epoch"], sub["message_index"]
        start = m - m % self.w
        if self.anchor is None:
            if self._above_floor(e, start):
                self.tentative = (e, m, now)
            return None
        if e == self.anchor[0]:
            return None                         # rule 4: moves nothing
        if e > self.anchor[0]:
            self.tentative = (e, m, now)
        return None

    def _judge(self, ref, m, now):
        """Judge the window before the one m is in, once its tag bytes are
        all heard."""
        e, w = ref[0], self.w
        start = m - m % w
        prev = start - w
        if prev < 0 or (e, prev) in self._judged:
            return None
        tag_pages = [self._pages.get((e, i)) for i in range(start, start + w)]
        if any(p is None for p in tag_pages):
            return None
        pages = [self._pages.get((e, i)) for i in range(prev, start)]
        if any(p is None for p in pages):
            return None
        self._judged.add((e, prev))
        want = xauth_window_tag(k_p1(self.k_bcast, e, self.base_devnum),
                                self.devnum, prev, pages)
        ok = bytes(p[7] for p in tag_pages) == want and \
            self._above_floor(e, prev)
        self.verdicts.append((e, prev, ok))
        if ok:
            if ref is self.tentative:
                self.anchor, self.tentative = ref, None
            # rule 5: the anchor moves at most a sixteenth of a period
            expected = self.anchor[2] + (m - self.anchor[1]) * self.period
            slew = max(-self.period / 16, min(self.period / 16,
                                              now - expected))
            self.anchor = (e, m, expected + slew)
            self.floor = (e, prev)
            self.last_verified = now
            for key in [k for k in self._pages if k[0] < e or k[1] < prev]:
                del self._pages[key]
        return ok
