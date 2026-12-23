#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""tools/ant_component_control.py without hardware: reference components
(tools/ec_reference.py) in-process stand in for the radio, and a fake ANT
stick carries the same component's messages as ANT frames for StickLink."""

from __future__ import annotations

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_component as A  # noqa: E402
import ant_component_control as C  # noqa: E402
import ant_wire as W  # noqa: E402

S28 = A.section28()
SCALAR = bytes(range(1, 33))


def paired(reference="aero-panel", x_auth=False, devnum=None):
    c = C.build_model(reference, devnum=devnum, x_auth=x_auth)
    link = C.ModelLink(c)
    s = C.ComponentSession(link, c.kind, out=lambda *_: None)
    s.pair(scalar=SCALAR)
    return c, link, s


class Names(unittest.TestCase):
    def test_reason_bytes(self):
        self.assertEqual(C.reason_byte("automation.speed"), 0x21)
        self.assertEqual(C.reason_byte("operator"), 0x00)
        self.assertEqual(C.reason_byte("forwarded"), 0x40)
        self.assertEqual(C.reason_byte("none"), 0xFF)
        self.assertEqual(C.reason_byte("0x23"), 0x23)
        self.assertEqual(C.reason_text(0x21), "automation.speed")
        with self.assertRaises(ValueError):
            C.reason_byte("rider")
        with self.assertRaises(ValueError):
            C.reason_byte("operator.speed")

    def test_every_command_has_a_name(self):
        for kind in A.KIND_CLASSES:
            table = C.command_table(kind)
            for op in A.CP_COMMON:
                self.assertIn(op, table.values(), (kind, op))
            for op in A.CP_KIND.get(kind, {}):
                self.assertIn(op, table.values(), (kind, op))
            for op in (A.OP_SET_PARAMETER, A.OP_GET_PARAMETER):
                self.assertIn(op, table.values())
            # It carries a key: BLE only (actuator 15.1).
            self.assertNotIn(A.OP_ADD_CONTROLLER, table.values())
        with self.assertRaises(ValueError) as e:
            C.parse_step(A.KIND_AERO, "add_controller:0,0,k_slot=" + "00" * 16)
        self.assertIn("BLE only", str(e.exception))

    def test_kind_names_stay_apart(self):
        gc = C.command_table(A.KIND_GEAR_CHANGER)
        self.assertEqual(gc["toggle"], A.OP_TOGGLE)
        self.assertEqual(gc["gc_toggle"], A.OP_GC_TOGGLE)
        self.assertEqual(gc["shift"], A.OP_GC_SHIFT)
        self.assertNotIn("shift", C.command_table(A.KIND_AERO))
        self.assertNotIn("set_pressure", C.command_table(A.KIND_AERO))
        self.assertEqual(C.command_table(A.KIND_TIRE)["set_pressure"],
                         A.OP_TIRE_SET_PRESSURE)

    def test_parse_steps(self):
        aero = A.KIND_AERO
        f = C.parse_step(aero, "move_to:40,reason=automation.speed").fields
        self.assertEqual(f, {"opcode": A.OP_MOVE_TO, "target": 40,
                             "reason": 0x21})
        f = C.parse_step(aero, "set_position:home").fields
        self.assertEqual(f, {"opcode": A.OP_SET_POSITION, "semantic": 0})
        f = C.parse_step(aero, "set_mode:automatic").fields
        self.assertEqual(f["mode"], A.MODE_AUTOMATIC)
        f = C.parse_step(aero, "set_parameter:16,30").fields
        self.assertEqual(f, {"opcode": A.OP_SET_PARAMETER, "parameter": 16,
                             "value": 30})
        f = C.parse_step(aero, "open_window:app").fields
        self.assertEqual(f["window"], A.WINDOW_APP)
        f = C.parse_step(A.KIND_GEAR_CHANGER, "shift:-2").fields
        self.assertEqual(f, {"opcode": A.OP_GC_SHIFT, "n": -2})
        f = C.parse_step(aero, "query:page=57,d1=19").fields
        self.assertEqual(f["opcode"], A.OP_QUERY)
        req = A.decode_page(aero, bytes([70]) + bytes.fromhex(f["query"]))
        self.assertEqual((req["page"], req["descriptor_1"],
                          req["command_type"]), (57, 19, A.REQ_DATA_PAGE))
        self.assertEqual(C.parse_step(aero, "status:2").name, "status")
        for text in ("query:48", "query:57,19"):
            f = C.parse_step(aero, text).fields
            req = A.decode_page(aero, bytes([70]) + bytes.fromhex(f["query"]))
            self.assertEqual(req["page"], int(text[6:8]))
        self.assertEqual(req["descriptor_1"], 19)
        raw = "FFFF13FF013901"
        self.assertEqual(C.parse_step(aero, "query:" + raw).fields["query"],
                         raw)

    def test_bad_steps(self):
        for text in ("fly", "move_to", "move_to:1,2,3", "pair:both",
                     "history:delete", "history:op=le,from=3",
                     "history:op=range", "history:op=ge", "set_parameter:16",
                     "status:soon"):
            with self.subTest(text), self.assertRaises(ValueError):
                C.parse_step(A.KIND_AERO, text)

    def test_records_request_bytes(self):
        raw = bytes([70]) + bytes.fromhex(C.records_hex(
            A.KIND_TIRE, A.RACP_REPORT, A.RACP_OP_GE, 513, A.FILTER_EVENT))
        req = A.decode_page(A.KIND_TIRE, raw)
        self.assertEqual(req["command_type"], A.REQ_RECORDS)
        self.assertEqual((req["racp_opcode"], req["operator"], req["operand"],
                          req["filter_type"]),
                         (A.RACP_REPORT, A.RACP_OP_GE, 513, A.FILTER_EVENT))


class Pairing(unittest.TestCase):
    def test_pair_with_x_auth_root(self):
        c, link, s = paired(x_auth=True)
        self.assertIsNotNone(s.key)
        self.assertEqual(s.key.k_bcast, c.s28.k_bcast)
        self.assertEqual(s.key.w, c.s28.w)
        slot = c.slot_of(s.key.slot)
        self.assertIsNotNone(slot)
        self.assertFalse(slot.pending)
        self.assertEqual(A.key_id(s.key.k_slot), A.key_id(slot.k_slot))

    def test_root_set_never_heard(self):
        """28.2.4: three asks, then page 1 unverified; the slot is kept."""
        c = C.build_model("aero-panel", x_auth=True)
        link = C.ModelLink(c)
        real = link.recv

        def deaf_to_roots():
            data = real()
            if data and data[0] == A.PAGE_PAIRING and \
                    A.decode_pairing_frame(data[:8])["frame"] == "root":
                return None
            return data
        link.recv = deaf_to_roots
        lines = []
        s = C.ComponentSession(link, c.kind, out=lines.append)
        key = s.pair(scalar=SCALAR)
        self.assertIsNone(key.k_bcast)
        self.assertTrue(any("unverified" in x for x in lines))
        self.assertEqual(s.command({"opcode": A.OP_MOVE_TO, "target": 20})
                         .outcome[0], A.COMPLETED)

    def test_pair_without_x_auth(self):
        c, _, s = paired()
        self.assertIsNone(s.key.k_bcast)
        self.assertEqual(c.pair_counts["completed"], 1)

    def test_no_window_no_pairing(self):
        c = C.build_model("tire-reservoir")
        s = C.ComponentSession(C.ModelLink(c), c.kind)
        with self.assertRaises(RuntimeError):
            s.pair(scalar=SCALAR, press=False, timeout_s=40)

    def test_window_opened_late_pairs(self):
        """The user presses the component's button 12 s after the tool
        started: the channel follows one component, which is not left."""
        c = C.build_model("tire-reservoir")
        link = C.ModelLink(c)
        s = C.ComponentSession(link, c.kind)
        recv, t0, opened = link.recv, c.clock.now, []

        def late(*a, **kw):
            if not opened and c.clock.now - t0 >= 12000:
                opened.append(c.open_window(A.WINDOW_REMOTE))
            return recv(*a, **kw)
        link.recv = late
        s.pair(scalar=SCALAR, press=False)
        self.assertTrue(opened)
        self.assertEqual(c.pair_counts["completed"], 1)

    def test_table_full(self):
        c = C.build_model("tire-reservoir", )
        c.table_size = 1
        c.slots = c.slots[:1]
        s = C.ComponentSession(C.ModelLink(c), c.kind)
        s.pair(scalar=SCALAR)
        s2 = C.ComponentSession(C.ModelLink(c), c.kind)
        with self.assertRaises(RuntimeError) as e:
            s2.pair(scalar=bytes(range(3, 35)))
        self.assertIn("table full", str(e.exception))

    def test_key_store_round_trip_and_counter(self):
        c, link, s = paired()
        with tempfile.TemporaryDirectory() as d:
            store = C.KeyStore(Path(d) / "keys.json")
            store.put(s.key)
            r = s.command({"opcode": A.OP_MOVE_TO, "target": 30})
            self.assertEqual(r.outcome[0], A.COMPLETED)
            store.put(s.key)
            again = C.KeyStore(Path(d) / "keys.json").get(c.kind, c.devnum)
            self.assertEqual(again.k_slot, s.key.k_slot)
            # the reserved block's end (B1): never below the next counter
            self.assertGreaterEqual(again.counter, s.ctl.counter)
            # A later run with the stored key: its counter carries on, so
            # the component does not take it for a replay.
            s2 = C.ComponentSession(link, c.kind, key=again)
            r = s2.command({"opcode": A.OP_MOVE_TO, "target": 60})
            self.assertEqual(r.outcome[0], A.COMPLETED, r)
            self.assertTrue(store.drop(c.kind, c.devnum))
            self.assertIsNone(C.KeyStore(Path(d) / "keys.json")
                              .get(c.kind, c.devnum))


class KeyStoreReview(unittest.TestCase):
    """Review findings B1-B3, B5 (2026-12-19)."""

    def test_counter_block_stored_before_use(self):
        """B1: a run that dies mid-block leaves the stored counter above
        every counter it used."""
        c, link, s = paired()
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "keys.json"
            store = C.KeyStore(path)
            store.put(s.key)
            s2 = C.ComponentSession(link, c.kind, key=store.get(c.kind,
                                                                c.devnum),
                                    store=store, out=lambda *_: None)
            r = s2.command({"opcode": A.OP_MOVE_TO, "target": 30})
            self.assertEqual(r.outcome[0], A.COMPLETED)
            used = r.counter
            # no explicit save: what is on disk already covers it
            on_disk = C.KeyStore(path).get(c.kind, c.devnum)
            self.assertGreater(on_disk.counter, used)

    def test_two_runs_merge_and_never_go_back(self):
        """B2: a second store's save keeps the first's entries, and the
        higher counter for the same key."""
        c, _, s = paired()
        other = C.Key(A.KIND_FAN, 77, bytes(16), 1, counter=5)
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "keys.json"
            first = C.KeyStore(path)
            second = C.KeyStore(path)
            first.put(s.key)
            second.put(other)                  # must keep first's entry
            both = C.KeyStore(path)
            self.assertIsNotNone(both.get(c.kind, c.devnum))
            self.assertIsNotNone(both.get(A.KIND_FAN, 77))
            # first moves on; second, stale, saves a lower counter
            hi = dataclasses_replace(s.key, counter=s.key.counter + 500)
            first.put(hi)
            second.put(dataclasses_replace(s.key, counter=2))
            self.assertEqual(C.KeyStore(path).get(c.kind, c.devnum).counter,
                             hi.counter)
            # a key forgotten by one run is not brought back by another
            # that holds it unchanged
            third = C.KeyStore(path)
            first.drop(A.KIND_FAN, 77)
            third.save()
            self.assertIsNone(C.KeyStore(path).get(A.KIND_FAN, 77))
            self.assertFalse((Path(d) / "keys.json.lock").exists())

    def test_repairing_elsewhere_is_kept(self):
        """B2: a device paired again by another run (a new K_slot) is not
        put back to the old key by a run that only held it."""
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "keys.json"
            C.KeyStore(path).put(C.Key(A.KIND_FAN, 5, bytes(16), 1,
                                       counter=9))
            holder = C.KeyStore(path)
            C.KeyStore(path).put(C.Key(A.KIND_FAN, 5, bytes([1]) * 16, 2,
                                       counter=3))
            holder.put(C.Key(A.KIND_FAN, 6, bytes(16), 1, counter=3))
            got = C.KeyStore(path).get(A.KIND_FAN, 5)
            self.assertEqual(got.k_slot, bytes([1]) * 16)
            self.assertEqual(got.counter, 3)

    def test_key_without_counter_is_refused(self):
        """B3: no counter stored is no counter 1."""
        c, _, s = paired()
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "keys.json"
            entry = s.key.to_json()
            del entry["counter"]
            path.write_text(C.json.dumps({"keys": [entry]}), encoding="utf-8")
            store = C.KeyStore(path)
            with self.assertRaises(ValueError) as e:
                store.get(c.kind, c.devnum)
            self.assertIn("no counter", str(e.exception))
            with self.assertRaises(ValueError):
                C.Key.from_json(entry)
            # kept untouched until forgotten
            store.put(C.Key(A.KIND_FAN, 9, bytes(16), 1, counter=3))
            self.assertEqual(len(C.json.loads(path.read_text())["keys"]), 2)
            self.assertTrue(store.drop(c.kind, c.devnum))
            self.assertEqual(len(C.json.loads(path.read_text())["keys"]), 1)

    def test_device_zero_needs_a_name_with_two_keys(self):
        """B5: with keys for two components of the kind, device 0 (the
        first heard) is refused; pairing still may use it."""
        with tempfile.TemporaryDirectory() as d:
            keys = Path(d) / "k.json"
            store = C.KeyStore(keys)
            for n in (11, 12):
                store.put(C.Key(A.KIND_FAN, n, bytes(16), 1, counter=3))
            err = io.StringIO()
            with contextlib.redirect_stderr(err), \
                    self.assertRaises(SystemExit):
                C.main(["--kind", "fan", "--keys", str(keys), "status"])
            self.assertIn("name the device", err.getvalue())

    def test_restart_mid_command_takes_control_again(self):
        """A restart the session has not seen yet: the command is refused
        stale and page 48 shows a new id; the session sends Request
        Control, whose tagged answer confirms the id, and the command goes
        again (owner ruling 2026-12-19)."""
        c, link, s = paired()
        c.power_loss()
        result = s.command({"opcode": A.OP_MOVE_TO, "target": 70})
        if result.outcome[0] == A.FAILED:
            # page 48 heard before the refusal: failed *restart* (section
            # 9), and the next command takes control first
            self.assertEqual(result.outcome, (A.FAILED, A.R_RESTART))
            result = s.command({"opcode": A.OP_MOVE_TO, "target": 70})
        self.assertEqual(result.outcome[0], A.COMPLETED, result)
        self.assertEqual(s.ctl.session_id, c.session_id)
        self.assertTrue(s.ctl.confirmed)
        self.assertTrue(s.ctl.confirmed)
        self.assertEqual(s.ctl.session_id, c.session_id)


class RestoredKey(unittest.TestCase):
    """Review aca88931 finding 13: a saved key restored in a new session.
    The component may have lost power since the key was last used (its new
    session refuses everything before Request Control, *rejected: stale
    session*), so the session takes control once, ahead of its first
    command, within that command's deadline."""

    def restore(self, c, key, store=None):
        s = C.ComponentSession(C.ModelLink(c), c.kind, key=key,
                               out=lambda *_: None, store=store)
        sent = []
        real = s.ctl.send

        def spy(fields, max_age_ms=None):
            sent.append(fields["opcode"])
            return real(fields, max_age_ms)
        s.ctl.send = spy
        return s, sent

    def test_after_power_loss_control_first(self):
        c, _, s = paired()
        c.power_loss()
        s2, sent = self.restore(c, s.key)
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 70})
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertAlmostEqual(c.position, 70, delta=1)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL, A.OP_MOVE_TO])
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 20})
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL, A.OP_MOVE_TO,
                                A.OP_MOVE_TO], "control taken once")

    def test_component_still_active(self):
        c, _, s = paired()
        s2, sent = self.restore(c, s.key)
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 40})
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertAlmostEqual(c.position, 40, delta=1)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL, A.OP_MOVE_TO])

    def test_explicit_request_control_is_not_repeated(self):
        c, _, s = paired()
        c.power_loss()
        s2, sent = self.restore(c, s.key)
        self.assertTrue(s2.command(dict(C.RC_FIELDS)).ok)
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 55})
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL, A.OP_MOVE_TO])

    def test_counters_stored_before_use_never_reused(self):
        c, _, s = paired()
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "keys.json"
            store = C.KeyStore(path)
            store.put(s.key)
            s.store = store
            self.assertTrue(s.command({"opcode": A.OP_MOVE_TO,
                                       "target": 30}).ok)
            last = s.ctl.counter - 1
            c.power_loss()
            key = C.KeyStore(path).get(c.kind, c.devnum)
            self.assertGreater(key.counter, last)
            s2, _ = self.restore(c, key, store=store)
            used = []
            real = s2.ctl._next_counter

            def spy():
                n = real()
                # its block's end was stored before it is used
                self.assertGreater(C.KeyStore(path).get(c.kind, c.devnum)
                                   .counter, n)
                used.append(n)
                return n
            s2.ctl._next_counter = spy
            r = s2.command({"opcode": A.OP_MOVE_TO, "target": 75})
            self.assertEqual(r.outcome[0], A.COMPLETED, r)
            self.assertEqual(len(used), 2)          # Request Control, move
            self.assertTrue(all(n > last for n in used), (used, last))
            self.assertEqual(len(set(used)), len(used))

    def test_unanswered_request_control_keeps_the_deadline(self):
        c, _, s = paired()
        c.power_loss()
        s2, sent = self.restore(c, s.key)
        s2.ensure_session()
        s2.link.alive = False
        t0 = s2.clock.now
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 65}, timeout_s=3)
        self.assertFalse(r.ok)
        self.assertTrue(r.error.startswith(
            "Request Control for a restored key"), r.error)
        self.assertLessEqual(s2.clock.now - t0, 3000 + s2.link.period_ms)
        self.assertNotIn(A.OP_MOVE_TO, sent, "the command never went")
        s2.link.alive = True
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 65})
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertEqual(sent.count(A.OP_REQUEST_CONTROL), 2,
                         "asked again by the next command")

    def test_control_after_the_deadline_leaves_the_command_unsent(self):
        """Review d55671e7 finding 03: Request Control answered after the
        shared deadline. The command is not sent; the result says so
        (unsent timeout, no counter), unlike "no answer" (sent, fate
        unknown), so a caller may safely send it again."""
        c, _, s = paired()
        c.power_loss()
        s2, sent = self.restore(c, s.key)
        s2.ensure_session()
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 70},
                       timeout_s=0.1)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL])
        self.assertEqual(r.error, C.UNSENT_TIMEOUT)
        self.assertIsNone(r.counter)
        self.assertEqual(r.states, [])
        self.assertFalse(r.ok)
        for _ in range(50):
            s2.pump()
        self.assertNotAlmostEqual(c.position, 70, delta=1)
        # control is held: the retry goes at once, without asking again
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 70})
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertAlmostEqual(c.position, 70, delta=1)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL, A.OP_MOVE_TO])

    def test_control_in_time_sends_the_command_promptly(self):
        """Finding 03, the other side: control taken inside the deadline
        and the command goes at once, under the same deadline."""
        c, _, s = paired()
        c.power_loss()
        s2, sent = self.restore(c, s.key)
        s2.ensure_session()
        times = []
        real = s2.ctl.send

        def stamp(fields, max_age_ms=None):
            times.append(s2.clock.now)
            return real(fields, max_age_ms)
        s2.ctl.send = stamp
        r = s2.command({"opcode": A.OP_MOVE_TO, "target": 35}, timeout_s=5)
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertIsNone(r.error)
        self.assertEqual(sent, [A.OP_REQUEST_CONTROL, A.OP_MOVE_TO])
        self.assertLessEqual(times[1] - times[0],
                             2 * s2.link.period_ms)


def dataclasses_replace(key, **kw):
    import dataclasses
    return dataclasses.replace(key, **kw)


class Commands(unittest.TestCase):
    def test_motion_completes_with_basis(self):
        c, _, s = paired()
        r = s.command({"opcode": A.OP_MOVE_TO, "target": 80, "reason": 0x21})
        self.assertEqual(r.outcome, (A.COMPLETED, A.BASIS_MEASURED))
        self.assertIn(A.EXECUTING, [x[0] for x in r.states])
        self.assertAlmostEqual(c.position, 80, delta=1)
        self.assertEqual(c.last_proc.fields.get("reason"), 0x21)

    def test_refusal_is_reported(self):
        _, _, s = paired()
        r = s.command(C.command_fields(A.KIND_AERO, "move_to", "150"))
        self.assertEqual(r.outcome, (A.REJECTED, A.R_OUT_OF_RANGE))
        self.assertFalse(r.ok)

    def test_unpaired_session_refuses_locally(self):
        c = C.build_model("aero-panel")
        s = C.ComponentSession(C.ModelLink(c), c.kind)
        r = s.command({"opcode": A.OP_STOP})
        self.assertEqual(r.error, "no key: pair first")

    def test_query_answers_are_tagged_pages(self):
        c, _, s = paired()
        r = s.query(A.PAGE_DISCOVERY)
        self.assertTrue(r.ok)
        self.assertEqual(r.answers[0][0], A.PAGE_DISCOVERY)
        self.assertEqual(A.decode_page(c.kind, r.answers[0])["session_id"],
                         c.session_id)
        r = s.command(C.command_fields(c.kind, "get_parameter", "16"))
        self.assertEqual(r.answers[0][:2], bytes([A.PAGE_VALUE, 16]))

    def test_lost_command_is_retransmitted(self):
        c, link, s = paired()
        real = link.send
        drops = [2]

        def lossy(data):
            if len(data) == 24 and drops[0]:
                drops[0] -= 1
                return False
            return real(data)
        link.send = lossy
        r = s.command({"opcode": A.OP_MOVE_TO, "target": 20})
        self.assertEqual(r.outcome[0], A.COMPLETED)

    def test_stale_session_resend(self):
        c, link, s = paired()
        s.command({"opcode": A.OP_MOVE_TO, "target": 10})
        c.power_loss()
        r = s.command({"opcode": A.OP_MOVE_TO, "target": 30}, timeout_s=20)
        self.assertEqual(s.session_id, c.session_id)
        self.assertIsNotNone(r.outcome)


class Shifting(unittest.TestCase):
    """The gear changer (kind 7, docs/radiant-shifting.md): its own
    opcodes by name, on a rear, a front and a hub."""

    def run_steps(self, reference, *texts):
        c, _, s = paired(reference)
        return c, [s.command(C.parse_step(c.kind, t).fields) for t in texts]

    def test_rear(self):
        c, (up, down, gear) = self.run_steps("shift-rear-primary", "shift:1",
                                             "shift:-1", "set_gear:3")
        for r in (up, down, gear):
            self.assertEqual(r.outcome[0], A.COMPLETED, r)
        self.assertEqual(A.decode_page(c.kind, c.page1())["gear"], 3)

    def test_front_toggle_and_trim(self):
        c, rs = self.run_steps("shift-front-other-maker", "gc_toggle",
                               "trim:1")
        for r in rs:
            self.assertIsNotNone(r.outcome, r)
            self.assertNotEqual(r.outcome, (A.REJECTED, A.R_NOT_SUPPORTED))

    def test_hub_and_history(self):
        c, _, s = paired("shift-hub")
        r = s.command(C.parse_step(c.kind, "set_gear:2").fields)
        self.assertEqual(r.outcome[0], A.COMPLETED, r)
        h = s.history()
        self.assertTrue(C._record_end(h.answers[-1]))

    def test_rear_refuses_front_only_ops(self):
        _, (toggle,) = self.run_steps("shift-rear-primary", "gc_toggle")
        self.assertEqual(toggle.outcome[0], A.REJECTED)


class History(unittest.TestCase):
    def test_records_then_end_of_transfer(self):
        c, _, s = paired()
        for t in (10, 20, 30):
            s.command({"opcode": A.OP_MOVE_TO, "target": t})
        r = s.history()
        pages = [p for p in r.answers if not C._record_end(p)]
        self.assertTrue(pages)
        self.assertTrue(all(p[0] == A.PAGE_EVENT for p in pages))
        end = C.record_end_fields(r.answers[-1])
        self.assertEqual(end["response_code"], A.RACP_SUCCESS)
        self.assertEqual(end["count"], len(pages))
        n = s.history(A.RACP_REPORT_NUMBER)
        self.assertEqual(C.record_end_fields(n.answers[-1])["count"],
                         len(pages))
        last = A.from_le(pages[-1][1:3])
        ge = s.history(A.RACP_REPORT, A.RACP_OP_GE, last)
        self.assertEqual(len([p for p in ge.answers
                              if not C._record_end(p)]), 1)
        first = s.history(A.RACP_REPORT, A.RACP_OP_FIRST)
        self.assertEqual(first.answers[0], pages[0])

    def test_le_and_range_are_ble_only(self):
        _, _, s = paired()
        with self.assertRaises(ValueError):
            s.history(A.RACP_REPORT, A.RACP_OP_LE, 3)

    def test_strength_attempt_stream(self):
        c, _, s = paired("strength-machine")
        r = s.history(A.RACP_REPORT_NUMBER, filter_type=A.FILTER_ATTEMPT)
        self.assertTrue(C._record_end(r.answers[-1]))


class Groups(unittest.TestCase):
    def test_outcome_rules(self):
        G = C.group_outcome
        done = (A.COMPLETED, A.BASIS_MEASURED)
        self.assertEqual(G([done, done]), (A.COMPLETED, A.R_NONE))
        self.assertEqual(G([done, (A.PENDING, A.R_WAIT_WHEEL_SPEED)]),
                         (A.PENDING, A.R_NONE))
        self.assertEqual(G([done, (A.REJECTED, A.R_OUT_OF_RANGE)]),
                         (A.PARTIAL, A.R_NONE))
        self.assertEqual(G([(A.BLOCKED, A.R_BATTERY)] * 2),
                         (A.BLOCKED, A.R_BATTERY))
        self.assertEqual(G([(A.BLOCKED, A.R_BATTERY),
                            (A.REJECTED, A.R_MODE)]), (A.FAILED, A.R_NONE))
        # A configured member that never answered: member missing.
        self.assertEqual(G([None, None]), (A.FAILED, A.R_MEMBER_MISSING))
        self.assertEqual(G([done, None]), (A.PARTIAL, A.R_NONE))

    def test_group_with_a_silent_member(self):
        _, _, front = paired("tire-reservoir", devnum=101)
        _, link, rear = paired("tire-reservoir", devnum=102)
        fields = C.command_fields(A.KIND_TIRE, "get_parameter", "6")
        g, members = C.Group([front, rear]).command(fields, timeout_s=3)
        self.assertEqual(g, (A.COMPLETED, A.R_NONE))
        link.alive = False
        g, members = C.Group([front, rear]).command(
            {"opcode": A.OP_STOP}, timeout_s=3)
        self.assertEqual(members[1][0], 102)
        # sent, never answered: unknown (it may have run), not *failed*
        self.assertIsNone(members[1][1])
        self.assertEqual(members[1][2].error, "no answer")
        # 2.11: one completed, one silent: partially completed.
        self.assertEqual(members[0][1][0], A.COMPLETED)
        self.assertEqual(g, (A.PARTIAL, A.R_NONE))


class FakeStick:
    """An ANT stick whose one channel tracks an in-process component: the
    component's messages come out as broadcast and burst frames, acked and
    burst frames go into it, each answered TX_COMPLETED."""

    def __init__(self, *components):
        self.links = {ch: C.ModelLink(c) for ch, c in enumerate(components)}
        self.c = components[0]
        self.link = self.links[0]
        self.out = []
        self.written = []
        self.turn = 0

    def write(self, _ep, data):
        msg_id, payload = data[2], bytes(data[3:3 + data[1]])
        self.written.append((msg_id, payload))
        ch = payload[0] & 0x1F
        c = self.links[ch].component
        if msg_id == W.MESG_REQUEST_ID and payload[1] == W.MESG_CHANNEL_ID_ID:
            self.out.append((W.MESG_CHANNEL_ID_ID, bytes([
                ch, c.devnum & 0xFF, c.devnum >> 8,
                c.device_type, A.TRANSMISSION_TYPE])))
        elif msg_id == W.MESG_ACKNOWLEDGED_DATA_ID:
            self.links[ch].send(payload[1:9])
            self.out.append((W.MESG_RESPONSE_EVENT_ID, bytes([
                ch, W.MESG_EVENT_ID, W.EVENT_TRANSFER_TX_COMPLETED])))
        elif msg_id == W.MESG_BURST_DATA_ID:
            self.burst = getattr(self, "burst", b"") + payload[1:9]
            if payload[0] & 0x80:
                self.links[ch].send(self.burst)
                self.burst = b""
                self.out.append((W.MESG_RESPONSE_EVENT_ID, bytes([
                    ch, W.MESG_EVENT_ID, W.EVENT_TRANSFER_TX_COMPLETED])))
        else:
            self.out.append((W.MESG_RESPONSE_EVENT_ID,
                             bytes([ch, msg_id, 0])))

    def next_frame(self, _deadline):
        if self.out:
            return self.out.pop(0)
        # The channels take turns, whichever link is reading.
        ch = self.turn % len(self.links)
        self.turn += 1
        data = self.links[ch].recv()
        if data is None:
            return None
        if len(data) == 8:
            return (W.MESG_BROADCAST_DATA_ID, bytes([ch]) + data)
        for seq, last, payload in A.burst_split(data):
            self.out.append((W.MESG_BURST_DATA_ID, bytes(
                [ch | seq << 5 | (0x80 if last else 0)]) + payload))
        return self.out.pop(0)


class Stick(unittest.TestCase):
    def test_stick_link_end_to_end(self):
        c = C.build_model("aero-panel", x_auth=True)
        stick = FakeStick(c)
        link = C.StickLink(stick, stick, 0, A.KIND_AERO, devnum=0)
        self.assertEqual(link.devnum, c.devnum)
        config = [m for m, _ in stick.written[:6]]
        self.assertEqual(config, [W.MESG_ASSIGN_CHANNEL_ID, W.MESG_CHANNEL_ID_ID,
                                  W.MESG_CHANNEL_RADIO_FREQ_ID,
                                  W.MESG_CHANNEL_MESG_PERIOD_ID,
                                  W.MESG_CHANNEL_SEARCH_TIMEOUT_ID,
                                  W.MESG_OPEN_CHANNEL_ID])
        self.assertEqual(stick.written[1][1][3:5],
                         bytes([A.DEVICE_TYPES[A.KIND_AERO], 0x05]))
        self.assertEqual(stick.written[2][1][1], 57)
        s = C.ComponentSession(link, A.KIND_AERO)
        c.open_window(A.WINDOW_REMOTE)         # the button, pressed
        key = s.pair(scalar=SCALAR, press=False)
        self.assertEqual(key.k_bcast, c.s28.k_bcast)
        r = s.command({"opcode": A.OP_MOVE_TO, "target": 55})
        self.assertEqual(r.outcome[0], A.COMPLETED)
        bursts = [p for m, p in stick.written if m == W.MESG_BURST_DATA_ID]
        self.assertEqual([p[0] >> 5 for p in bursts[:3]], [0, 1, 6])
        link.close()

    def test_two_channels_share_one_reader(self):
        """A group on one stick: each link's reads hand the other's frames
        over instead of dropping them."""
        a = C.build_model("tire-reservoir", devnum=101)
        b = C.build_model("tire-reservoir", devnum=102)
        stick = FakeStick(a, b)
        links = [C.StickLink(stick, stick, ch, A.KIND_TIRE, devnum=d)
                 for ch, d in ((0, 101), (1, 102))]
        self.assertEqual([x.devnum for x in links], [101, 102])
        sessions = []
        for c, link, seed in ((a, links[0], 1), (b, links[1], 2)):
            c.open_window(A.WINDOW_REMOTE)
            s = C.ComponentSession(link, A.KIND_TIRE)
            s.pair(scalar=bytes(range(seed, seed + 32)), press=False)
            sessions.append(s)
        g, members = C.Group(sessions).command(
            C.command_fields(A.KIND_TIRE, "get_parameter", "6"), timeout_s=5)
        self.assertEqual(g, (A.COMPLETED, A.R_NONE), members)

    def test_member_not_found(self):
        """A member that is off: its channel is closed, the group reports
        it missing and still commands the other."""
        a = C.build_model("tire-reservoir", devnum=101)
        b = C.build_model("tire-reservoir", devnum=102)
        stick = FakeStick(a, b)
        link = C.StickLink(stick, stick, 0, A.KIND_TIRE, devnum=101)
        stick.links[1].alive = False
        with self.assertRaises(C.ComponentNotFound):
            C.StickLink(stick, stick, 1, A.KIND_TIRE, devnum=102,
                        search_s=0.05)
        self.assertEqual(stick.written[-1],
                         (W.MESG_CLOSE_CHANNEL_ID, bytes([1])))
        a.open_window(A.WINDOW_REMOTE)
        s = C.ComponentSession(link, A.KIND_TIRE)
        key = s.pair(scalar=SCALAR, press=False)
        off = C.ComponentSession(C.MissingLink(A.KIND_TIRE, 102),
                                 A.KIND_TIRE, key=C.Key.from_json(
                                     dict(key.to_json(), devnum=102)))
        g, members = C.Group([s, off]).command(
            C.command_fields(A.KIND_TIRE, "get_parameter", "6"), timeout_s=5)
        self.assertEqual(members[0][1][0], A.COMPLETED)
        self.assertEqual(members[1][1], (A.FAILED, A.R_MEMBER_MISSING))
        self.assertEqual(g, (A.PARTIAL, A.R_NONE))

    def test_session_id_asked_until_it_comes(self):
        """Lost page 70 requests do not use up the wait."""
        c = C.build_model("aero-panel")
        stick = FakeStick(c)
        link = C.StickLink(stick, stick, 0, A.KIND_AERO)
        s = C.ComponentSession(link, A.KIND_AERO)
        asked = []

        class Clock:
            now = 0.0
        link.clock = Clock()

        def recv():
            Clock.now += 125.0
            if len(asked) > 5:
                return bytes([A.PAGE_DISCOVERY, 0, 1, 2, 3, 4, 0, 0])
            return bytes(8)
        link.recv = recv
        link.queue = []
        s.request_page = lambda page, *a: asked.append(page)
        self.assertIsNotNone(s.ensure_session())
        self.assertEqual(asked, [A.PAGE_DISCOVERY] * 6)


class Cli(unittest.TestCase):
    def run_main(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = C.main(list(argv))
        return code, out.getvalue()

    def test_dry_run(self):
        code, text = self.run_main(
            "--dry-run", "--reference", "aero-panel", "--x-auth", "pair",
            "move_to:40,reason=automation.speed", "history", "status:1")
        self.assertEqual(code, 0, text)
        self.assertIn("joined", text)
        self.assertIn("completed (measured)", text)
        self.assertIn("end of transfer: success", text)

    def test_dry_run_failing_step(self):
        code, text = self.run_main("--dry-run", "--kind", "aero", "pair",
                                   "move_to:150")
        self.assertEqual(code, 1)
        self.assertIn("rejected: out of range", text)

    def test_dry_run_group(self):
        code, text = self.run_main("--dry-run", "--reference", "tire-reservoir",
                                   "--device", "11,12", "pair",
                                   "get_parameter:6")
        self.assertEqual(code, 0, text)
        self.assertIn("group of 2", text)

    def test_dry_run_key_file(self):
        with tempfile.TemporaryDirectory() as d:
            keys = str(Path(d) / "k.json")
            code, _ = self.run_main("--dry-run", "--kind", "fan", "--keys",
                                    keys, "pair")
            self.assertEqual(code, 0)
            self.assertIsNotNone(C.KeyStore(keys).get(A.KIND_FAN, 0x1234))

    def test_self_test(self):
        code, text = self.run_main("--self-test")
        self.assertEqual(code, 0, text)
        self.assertEqual(text.count("PASS"), 8)


if __name__ == "__main__":
    unittest.main()
