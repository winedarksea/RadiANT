# SPDX-License-Identifier: Apache-2.0
"""Small synthetic USBPcap streams; no dependency on private ride captures."""
import contextlib
import io
import re
import struct
import tempfile
import unittest
from pathlib import Path

import ant_key_msgs as akm
import ant_pages as ap
import ant_wire as aw
import decode_pcap as dp


def usb(payload, bus=1, device=7, endpoint=0x81, status=0, declared=None):
    return struct.pack('<HQIHBHHBBI', 27, 1, status, 0, 1, bus, device,
                       endpoint, dp.TRANSFER_BULK,
                       len(payload) if declared is None else declared) + payload


def pcap(*packets, tail=b'', times=None):
    """Packets 1 ms apart from t=1 s, or at `times` (seconds) if given."""
    header = struct.pack('<IHHIIII', dp.PCAP_MAGIC_US, 2, 4, 0, 0, 65535, 249)
    if times is None:
        times = [1 + i / 1000 for i in range(len(packets))]
    out = b''
    for t, p in zip(times, packets):
        sec = int(t)
        out += struct.pack('<IIII', sec, round((t - sec) * 1e6), len(p), len(p)) + p
    return header + out + tail


def host(msg_id, body):
    """A host->dev bulk URB carrying one message."""
    return usb(aw.frame(msg_id, bytes(body)), endpoint=0x01)


def dev(msg_id, body):
    return usb(aw.frame(msg_id, bytes(body)))


def event(ch, code):
    return dev(aw.MESG_RESPONSE_EVENT_ID, [ch, aw.MESG_EVENT_ID, code])


def response(ch, ref, code):
    return dev(aw.MESG_RESPONSE_EVENT_ID, [ch, ref, code])


def rx(ch, ticks, payload=bytes(8), device_type=11, device_number=0x1234):
    """A dev->host BROADCAST_DATA with device id, RSSI and timestamp."""
    return dev(aw.MESG_BROADCAST_DATA_ID,
               bytes([ch]) + payload + bytes([0xE0])
               + bytes([device_number & 0xFF, device_number >> 8, device_type, 5])
               + bytes(3) + bytes([ticks & 0xFF, (ticks >> 8) & 0xFF]))


def run_main(args):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = dp.main([str(a) for a in args])
    return rc, out.getvalue()


class DecodeTests(unittest.TestCase):
    def decode(self, data, **kwargs):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(data)
            header, lines = dp.decode(path, **kwargs)
        return '\n'.join(header), lines

    def test_split_coalesced_and_embedded_sync(self):
        a = aw.frame(aw.MESG_BROADCAST_DATA_ID, bytes([1, 0xA4]) + bytes(7))
        b = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00')
        header, lines = self.decode(pcap(usb(a[:2]), usb(a[2:] + b)))
        self.assertEqual(len(lines), 2)
        self.assertIn('bad_checksum_candidates=0', header)
        self.assertIn('broadcasts=1', header)

    def test_corrupt_candidate_is_reported_and_following_frame_survives(self):
        bad = bytearray(aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00'))
        bad[-1] ^= 1
        good = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x01')
        header, lines = self.decode(pcap(usb(b'junk' + bad + good)))
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].endswith('STARTUP_MESG 01'))
        self.assertIn('bad_checksum_candidates=1', header)
        self.assertIn('discarded_bytes=9', header)
        self.assertIn('bad checksum candidate', header)

    def test_eof_recovers_frames_behind_incomplete_false_sync(self):
        good = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x01')
        prefix = b'\xa4\xff\x00\xa4\xfe\x00'
        header, lines = self.decode(pcap(usb(prefix + good + good + b'\xa4\x09')))
        self.assertEqual(len(lines), 2)
        # Name and length only: the bytes may be a truncated message's payload.
        self.assertTrue(all(line.endswith('STARTUP_MESG len=1  ' + dp.HEURISTIC_MARK)
                            for line in lines))
        self.assertIn('incomplete_candidates_resynchronized=1', header)
        self.assertIn('heuristic_messages=2', header)
        self.assertIn('discarded_bytes=6', header)
        self.assertIn('incomplete_ant_bytes=2', header)

    def test_embedded_complete_frame_waits_for_outer_frame_until_eof(self):
        inner = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x01')
        outer = aw.frame(aw.MESG_BROADCAST_DATA_ID, b'\x01' + inner + b'\x00')
        header, lines = self.decode(pcap(usb(outer[:-1]), usb(outer[-1:])))
        self.assertEqual(len(lines), 1)
        self.assertIn('BROADCAST_DATA', lines[0])
        self.assertIn('incomplete_candidates_resynchronized=0', header)

    def test_eof_recovered_frames_stay_out_of_transfer_summary(self):
        response = aw.frame(aw.MESG_RESPONSE_EVENT_ID,
                            bytes([1, aw.MESG_ACKNOWLEDGED_DATA_ID, 0]))
        header, lines = self.decode(pcap(usb(b'\xa4\xff\x00' + response)))
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].endswith(dp.HEURISTIC_MARK))
        self.assertNotIn('accepted=', header)

    def test_frame_inside_a_truncated_message_is_not_counted(self):
        # A real broadcast whose payload happens to hold a complete,
        # checksum-valid broadcast frame, cut off by the end of the capture.
        inner = aw.frame(aw.MESG_BROADCAST_DATA_ID, bytes([2]) + bytes(8))
        outer = aw.frame(aw.MESG_EXT_BROADCAST_DATA_ID,
                         b'\x01' + inner + bytes(20 - len(inner)))
        header, lines = self.decode(pcap(usb(outer[:-3])))
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].endswith(dp.HEURISTIC_MARK))
        self.assertNotIn('broadcasts=', header)
        self.assertIn('heuristic_messages=1', header)

    def test_summary_keeps_heuristic_frames_apart(self):
        good = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x01')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(pcap(usb(good + b'\xa4\xff\x00' + good)))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(dp.main([str(path), '--summary']), 0)
            text = out.getvalue()
        self.assertIn('1  dev->host STARTUP_MESG\n', text)
        self.assertIn('1  dev->host STARTUP_MESG (heuristic)', text)

    def test_eof_recovery_does_not_join_streams(self):
        good = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x01')
        header, lines = self.decode(pcap(usb(b'\xa4\xff\x00' + good[:3]),
                                        usb(good[3:], endpoint=0x82)))
        self.assertFalse(lines)
        self.assertIn('incomplete_candidates_resynchronized=0', header)

    def test_bus_device_endpoint_and_direction_do_not_splice(self):
        f = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00')
        for other in ({'bus': 2}, {'device': 8}, {'endpoint': 0x82}, {'endpoint': 1}):
            with self.subTest(other=other):
                header, lines = self.decode(pcap(usb(f[:2]), usb(f[2:], **other)))
                self.assertFalse(lines)
                self.assertIn('incomplete_ant_streams=1', header)

    def test_truncated_pcap_headers_and_payloads(self):
        for tail in (b'\x01', struct.pack('<IIII', 1, 0, 40, 40) + b'short'):
            header, lines = self.decode(pcap(tail=tail))
            self.assertIn('truncated_pcap_records=1', header)
            self.assertFalse(lines)

    def test_usb_errors_and_malformed_payloads_are_not_clean_frames(self):
        f = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00')
        header, lines = self.decode(pcap(usb(f, status=1), usb(f, declared=99), b'bad'))
        self.assertFalse(lines)
        self.assertIn('nonzero_usb_statuses=1', header)
        self.assertIn('truncated_usb_payloads=1', header)
        self.assertIn('malformed_usb_records=1', header)

    def test_failed_empty_urb_breaks_a_partial_stream(self):
        f = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00')
        header, lines = self.decode(pcap(usb(f[:2]), usb(b'', status=1), usb(f[2:])))
        self.assertFalse(lines)
        self.assertIn('nonzero_usb_statuses=1', header)

    ACK = aw.MESG_ACKNOWLEDGED_DATA_ID

    def submit(self, ch=1, page=0x33):
        return host(self.ACK, bytes([ch, page]) + bytes(7))

    def test_mid_session_and_pending_transfer_accounting(self):
        # The first terminal event may settle a transfer submitted before the
        # capture began: it is presync, and the ledger starts after it.
        header, _ = self.decode(pcap(
            event(1, aw.EVENT_TRANSFER_TX_FAILED),
            self.submit(),
            response(1, self.ACK, 0),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED),
            self.submit(),
            response(1, self.ACK, 0)))
        self.assertIn('transfers submitted=2 accepted=2 refused=0 completed=1 '
                      'failed=0 pending=1 presync=1 confirmed=2', header)
        self.assertNotIn('unmatched', header)
        self.assertIn('EVENT_TRANSFER_TX_FAILED=1', header)

    def test_garmin_ledger_needs_no_response_no_error(self):
        # The Garmin USB-m never answers a 0x4F with RESPONSE_NO_ERROR.
        header, _ = self.decode(pcap(
            host(aw.MESG_ASSIGN_CHANNEL_ID, [1, 0, 0]),
            self.submit(),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED)))
        self.assertIn('transfers submitted=1 accepted=1 refused=0 completed=1 '
                      'failed=0 pending=0 presync=0 confirmed=0', header)

    def test_radiant_no_error_is_not_a_second_submission(self):
        header, _ = self.decode(pcap(
            host(aw.MESG_ASSIGN_CHANNEL_ID, [1, 0, 0]),
            self.submit(),
            response(1, self.ACK, aw.RESPONSE_NO_ERROR),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED)))
        self.assertIn('submitted=1 accepted=1 refused=0 completed=1 failed=0 '
                      'pending=0 presync=0 confirmed=1', header)

    def test_refusal_takes_back_the_newest_submission(self):
        header, _ = self.decode(pcap(
            host(aw.MESG_OPEN_CHANNEL_ID, [1]),
            self.submit(page=0x31),
            self.submit(page=0x33),
            response(1, self.ACK, aw.TRANSFER_IN_PROGRESS),
            event(1, aw.EVENT_TRANSFER_TX_FAILED)))
        self.assertIn('submitted=2 accepted=1 refused=1 completed=0 failed=1 '
                      'pending=0', header)

    def test_submit_crossing_go_to_search_is_tagged(self):
        # Garmin order: GO_TO_SEARCH, then the pending command's TX_FAILED.
        # A refusal behind it is "behind crossed"; a submit made while
        # searching and alive at the next broadcast is search/.../heard.
        header, _ = self.decode(pcap(
            host(aw.MESG_OPEN_CHANNEL_ID, [1]),
            rx(1, 0),
            self.submit(page=0x33),
            event(1, aw.EVENT_RX_FAIL_GO_TO_SEARCH),
            self.submit(page=0x37),
            response(1, self.ACK, aw.TRANSFER_IN_PROGRESS),
            event(1, aw.EVENT_TRANSFER_TX_FAILED),
            self.submit(page=0x31),
            rx(1, 8192),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED)))
        self.assertIn('ch=1: by_state track/crossed/unheard completed=0 failed=1 '
                      'refused=0 pending=0', header)
        self.assertIn('ch=1: by_state search/no_cross/unheard completed=0 failed=0 '
                      'refused=1 pending=0', header)
        self.assertIn('ch=1: by_state search/no_cross/heard completed=1 failed=0 '
                      'refused=0 pending=0', header)
        self.assertIn('ch=1: refused behind crossed=1', header)
        self.assertIn('ch=1: gts order gts_then_failed=1', header)

    def test_assign_seen_means_no_presync(self):
        header, _ = self.decode(pcap(
            host(aw.MESG_ASSIGN_CHANNEL_ID, [1, 0, 0]),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED)))
        self.assertIn('presync=0', header)
        self.assertIn('unmatched=1', header)

    def test_fec_page_breakdown(self):
        header, _ = self.decode(pcap(
            host(aw.MESG_ASSIGN_CHANNEL_ID, [1, 0, 0]),
            host(aw.MESG_CHANNEL_ID_ID, [1, 0, 0, ap.FEC_DEVICE_TYPE, 0]),
            self.submit(page=0x33),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED),
            self.submit(page=0x33),
            event(1, aw.EVENT_TRANSFER_TX_FAILED),
            self.submit(page=0x31),
            event(1, aw.EVENT_TRANSFER_TX_COMPLETED)))
        self.assertIn('ch=1: FE-C page 0x31 submitted=1 accepted=1 refused=0 '
                      'completed=1 failed=0 pending=0 completion=100.0 %', header)
        self.assertIn('ch=1: FE-C page 0x33 submitted=2 accepted=2 refused=0 '
                      'completed=1 failed=1 pending=0 completion=50.0 %', header)

    def test_zero_tail_is_padding_not_discarded(self):
        header, lines = self.decode(pcap(
            usb(aw.frame(aw.MESG_SYSTEM_RESET_ID, b'\x00') + b'\x00\x00',
                endpoint=0x01)))
        self.assertEqual(len(lines), 1)
        self.assertIn('discarded_bytes=0 padding_bytes=2', header)

    def test_mixed_junk_is_still_discarded(self):
        header, _ = self.decode(pcap(
            usb(b'\x00\x01' + aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00'))))
        self.assertIn('discarded_bytes=2 padding_bytes=0', header)

    def test_out_file_holds_only_the_body(self):
        f = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x00')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(pcap(usb(f)))
            out_file = Path(tmp) / 'out.txt'
            rc, stdout = run_main([path, '-o', out_file])
            body = out_file.read_text(encoding='utf-8')
        self.assertEqual(rc, 0)
        self.assertIn('devices seen', stdout)
        self.assertIn('diagnostics:', stdout)
        self.assertNotIn('devices seen', body)
        self.assertNotIn('diagnostics:', body)
        self.assertEqual(body.splitlines(), ['     0.000  dev->host  STARTUP_MESG 00'])

    def test_summary_contains_corruption_diagnostics(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(pcap(usb(b'\xa4\x00\x6f\x00')))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(dp.main([str(path), '--summary']), 0)
            self.assertIn('bad_checksum_candidates=1', out.getvalue())


class SlotLossTests(unittest.TestCase):
    """The summary's slot-loss line, from the receive timestamps."""

    def decode(self, packets, times, **kwargs):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(pcap(*packets, times=times))
            header, lines = dp.decode(path, **kwargs)
        return '\n'.join(header), lines

    @staticmethod
    def frames(slots, period, ch=1, t0=1.0):
        """(packets, times) for a frame in each of `slots`."""
        packets, times = [], []
        for n in slots:
            packets.append(rx(ch, (1000 + n * period) & 0xFFFF))
            times.append(t0 + n * period / 32768)
        return packets, times

    def test_silent_slots_count_without_rx_fail(self):
        pk, tm = self.frames([n for n in range(40) if not 10 <= n <= 12], 8192)
        header, _ = self.decode([host(aw.MESG_CHANNEL_MESG_PERIOD_ID, [1, 0x00, 0x20])] + pk,
                                [0.5] + tm)
        self.assertIn('ch=1: slots=40 heard=37 loss=7.5 % (rx_fail=0, 0.0 %) '
                      'longest_run=3 period 8192 (CHANNEL_PERIOD)', header)

    def test_quiet_gap_longer_than_a_wrap(self):
        # 8182 is not a divisor of 65536, so a wrong wrap count cannot hide.
        slots = list(range(10)) + list(range(30, 40))
        pk, tm = self.frames(slots, 8182)
        header, _ = self.decode([host(aw.MESG_CHANNEL_MESG_PERIOD_ID, [1, 0xF6, 0x1F])] + pk,
                                [0.5] + tm)
        self.assertIn('ch=1: slots=40 heard=20 loss=50.0 %', header)
        self.assertIn('longest_run=20', header)

    def test_close_and_reopen_gap_is_not_counted(self):
        pk, tm = self.frames(list(range(10)) + list(range(30, 40)), 8192)
        gap = tm[9] + 0.5
        packets = pk[:10] + [host(aw.MESG_CLOSE_CHANNEL_ID, [1]),
                             host(aw.MESG_OPEN_CHANNEL_ID, [1])] + pk[10:]
        times = tm[:10] + [gap, gap + 0.1] + tm[10:]
        header, _ = self.decode(packets, times)
        self.assertIn('ch=1: slots=20 heard=20 loss=0.0 %', header)

    def test_period_inferred_without_channel_period(self):
        pk, tm = self.frames([n for n in range(40) if n % 7 != 3], 8182)
        header, _ = self.decode(pk, tm)
        self.assertIn('period 8182 (inferred)', header)
        self.assertIn('slots=40 heard=34', header)

    def test_period_override_wins(self):
        pk, tm = self.frames(range(20), 8182)
        header, _ = self.decode([host(aw.MESG_CHANNEL_MESG_PERIOD_ID, [1, 0x00, 0x20])] + pk,
                                [0.5] + tm, periods={1: 8182})
        self.assertIn('period 8182 (--period)', header)
        self.assertNotIn('warning', header)

    def test_inferred_period_disagreeing_with_channel_period_warns(self):
        pk, tm = self.frames(range(20), 8070)
        header, _ = self.decode([host(aw.MESG_CHANNEL_MESG_PERIOD_ID, [1, 0x00, 0x20])] + pk,
                                [0.5] + tm)
        self.assertIn('warning: ch=1 inferred period 8070 differs from '
                      'CHANNEL_PERIOD 8192 by more than 1 %', header)

    def test_bunched_capture_timestamps_warn(self):
        # captures/zwift-20261123-184006.pcap at 118.269 s: under host load
        # USBPcap stamped 14 messages that arrived over 0.5 s with one time.
        pk, tm = self.frames(range(20), 2000)
        stamp = tm[5]
        tm = tm[:5] + [stamp + k * 0.00005 for k in range(8)] + tm[13:]
        # A message without RX ticks in the run counts, but adds no span.
        pk.insert(9, response(1, aw.MESG_CHANNEL_ID_ID, 0))
        tm.insert(9, tm[8])
        header, lines = self.decode(pk, tm)
        warn = [l for l in header.splitlines() if 'share one capture timestamp' in l]
        self.assertEqual(warn, [
            f'warning: {stamp - 1.0:.3f}s bus=1 device=7: 9 messages share one '
            'capture timestamp but span 427 ms of receive time (capture '
            'lagged; trust RX ticks, not this timeline)'])
        # Loss comes from the RX ticks, so it is untouched.
        self.assertIn('ch=1: slots=20 heard=20 loss=0.0 %', header)

    def test_spread_capture_timestamps_do_not_warn(self):
        pk, tm = self.frames(range(20), 8192)
        header, _ = self.decode(pk, tm)
        self.assertNotIn('share one capture timestamp', header)
        # Several frames from a scan channel in one URB burst are normal.
        packets = [rx(0, 1000 + n * 30, device_number=n + 1) for n in range(8)]
        header, _ = self.decode(packets, [1 + n * 0.0001 for n in range(8)])
        self.assertNotIn('share one capture timestamp', header)

    def test_scan_channel_has_no_slot_loss(self):
        packets = [rx(0, 1000 + n * 4000, device_number=n % 3 + 1) for n in range(10)]
        header, _ = self.decode(packets, [1 + n * 0.12 for n in range(10)])
        self.assertIn('ch=0: slots n/a (frames from 3 devices: a scan channel)', header)


class FecTests(unittest.TestCase):
    GRADE = ap.encode_fec_track_resistance(235, rolling_resistance=80)

    def decode(self, data):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(data)
            return dp.decode(path)

    def test_track_resistance_on_a_fec_channel_is_annotated(self):
        _, lines = self.decode(pcap(
            host(aw.MESG_CHANNEL_ID_ID, [2, 0, 0, ap.FEC_DEVICE_TYPE | 0x80, 0]),
            host(aw.MESG_ACKNOWLEDGED_DATA_ID, bytes([2]) + self.GRADE)))
        self.assertTrue(lines[-1].endswith('  [FE-C 0x33 grade=+2.35% crr=0.0040]'),
                        lines[-1])

    def test_same_bytes_on_a_power_channel_are_not(self):
        _, lines = self.decode(pcap(
            host(aw.MESG_CHANNEL_ID_ID, [2, 0, 0, ap.BPWR_DEVICE_TYPE, 0]),
            host(aw.MESG_ACKNOWLEDGED_DATA_ID, bytes([2]) + self.GRADE)))
        self.assertNotIn('[FE-C', lines[-1])

    def test_received_frame_identified_by_its_ext_device_id(self):
        trainer = bytes([0x19, 0x07, 0x5A, 0x34, 0x12, 0xA3, 0x95, 0x32])
        _, lines = self.decode(pcap(rx(3, 100, trainer, device_type=ap.FEC_DEVICE_TYPE),
                                    rx(4, 200, trainer, device_type=ap.BPWR_DEVICE_TYPE)))
        self.assertTrue(lines[0].endswith('[FE-C 0x19 ev=7 cad=90 accp=4660 '
                                          'power=1443W status=0x9 state=IN_USE]'),
                        lines[0])
        self.assertNotIn('[FE-C', lines[1])

    def test_annotations(self):
        cases = {
            ap.encode_fec_target_power(1001): '[FE-C 0x31 target=250.25W]',
            ap.encode_fec_track_resistance(None): '[FE-C 0x33 grade=unset(flat) crr=default]',
            ap.encode_fec_track_resistance(-150, 80): '[FE-C 0x33 grade=-1.50% crr=0.0040]',
            ap.encode_fec_cmd_status(0x33, 9, ap.FEC_CMD_STATUS_REJECTED, b'\xff' * 4):
                '[FE-C 0x47 last=0x33 seq=9 status=REJECTED]',
            ap.encode_fec_general(ap.FEC_TYPE_TRAINER, 41, 120, 8333, None,
                                  ap.FEC_STATE_READY):
                '[FE-C 0x10 type=25 t=10.25s dist=120m speed=8.333m/s hr=- state=READY]',
            bytes([0x50]) + bytes(7): '[FE-C 0x50]',
        }
        for payload, text in cases.items():
            with self.subTest(text=text):
                self.assertEqual(dp.fec_annotation(payload), text)

    def test_annotation_does_not_disturb_phase_input(self):
        line = PhaseTests.bcast(3, 1000, 1.0) + '  [FE-C 0x19 ev=1]'
        timing = dp.timing_from_lines([line])
        self.assertEqual(timing.frames()[3], [(1.0, 1000)])


class PhaseTests(unittest.TestCase):
    @staticmethod
    def bcast(ch, ticks, t):
        body = (bytes([ch]) + bytes(8) + bytes([0xE0]) + bytes(4) + bytes(3)
                + bytes([ticks & 0xFF, (ticks >> 8) & 0xFF]))
        return f'{t:10.3f}  dev->host  BROADCAST_DATA {body.hex()}'

    def test_misses_are_placed_against_the_other_channels_offset(self):
        lines = [f'{0:10.3f}  host->dev  CHANNEL_PERIOD 030020',
                 f'{0:10.3f}  host->dev  CHANNEL_PERIOD 02f61f']
        t = 1.0
        for n in range(40):
            ka = (1000 + n * 8192) & 0xFFFF
            kb = (1000 + n * 8182 + 200) & 0xFFFF
            # A goes quiet for three slots while B is ahead of it.
            if not 25 <= n <= 27:
                lines.append(self.bcast(3, ka, t))
            lines.append(self.bcast(2, kb, t + 0.001))
            t += 0.25
        rows, report = dp.phase(lines, 3, 2)
        self.assertEqual(len(rows), 40)
        self.assertEqual([r[1] for r in rows].count(False), 3)
        self.assertIn('longest miss run: 3 slots', '|'.join(report))
        for _, heard, d in rows:
            if not heard:
                # B minus A at slot n is 200 - 10 n ticks: -1.5 to -2.2 ms.
                self.assertTrue(-2.3 < d < -1.4, d)

    def test_wraps_inside_a_gap_on_both_channels_are_counted(self):
        # Both channels silent for 4 s = exactly two counter wraps, so the raw
        # timestamps either side of the gap are identical.
        lines = []
        for n, t in ((0, 1.0), (16, 5.0)):
            lines.append(self.bcast(3, (1000 + n * 8192) & 0xFFFF, t))
            lines.append(self.bcast(2, (1200 + n * 8192) & 0xFFFF, t + 0.001))
        rows, report = dp.phase(lines, 3, 2)
        self.assertEqual(len(rows), 17)
        self.assertEqual([r[1] for r in rows].count(False), 15)

    def test_heuristic_frames_do_not_count_as_heard(self):
        lines = []
        for n in range(5):
            t = 1.0 + n * 0.25
            line = self.bcast(3, 1000 + n * 8192, t)
            if n == 2:
                line += '  ' + dp.HEURISTIC_MARK
            lines.append(line)
            lines.append(self.bcast(2, 1200 + n * 8192, t + 0.001))
        rows, _ = dp.phase(lines, 3, 2)
        self.assertEqual([r[1] for r in rows], [True, True, False, True, True])

    def test_garmin_timestamp_is_the_last_two_bytes(self):
        # From captures/zwift-20261115-220629.pcap (Garmin USB-m): one byte
        # longer than the flagged layout, ticks 0x3B62 at the very end.
        body = bytes.fromhex('02103eb7418b60fa00e0694f0b0510006800623b')
        self.assertEqual(dp.rx_ticks(body), (2, 0x3B62))
        radiant = bytes.fromhex('000aff368234852852e0b205788120c0000698')
        self.assertEqual(dp.rx_ticks(radiant), (0, 0x9806))

    def test_reports_a_channel_with_no_timestamps(self):
        rows, report = dp.phase([self.bcast(3, 5, 1.0)], 3, 2)
        self.assertEqual(rows, [])
        self.assertIn('no timestamped frames on channel 2', report[0])


# Synthetic keys, as in tools/zwift_shim/test_shim_log.py: bytes 0xC1-0xD0
# appear in no header, channel number or other body below, so any run of them
# in the output is a leak.
KEY8 = bytes(range(0xC1, 0xC9))
KEY16 = bytes(range(0xC1, 0xD1))
NETKEY = aw.frame(aw.MESG_NETWORK_KEY_ID, b'\x00' + KEY8)
PLAIN = aw.frame(aw.MESG_RESPONSE_EVENT_ID, bytes([0x00, 0x46, 0x00]))
# A 0x7E whose LEN lies short: the failed candidate it claims ends inside the
# key, and the key holds an 0xA4 that starts a frame which checks by luck.
LUCKY = (bytes([0xA4, 0x05, aw.MESG_SET_ENCRYPT_KEY_ID, 0x00])
         + bytes([0xC1, 0xC2, 0xC3, 0xC4])
         + aw.frame(aw.MESG_BROADCAST_DATA_ID, bytes([0xC5, 0xC6])))
# (msg id, body, expected redacted text) for every key-bearing message.
KEY_FRAMES = [
    (aw.MESG_NETWORK_KEY_ID, b'\x00' + KEY8, '00' + '..' * 8),
    (aw.MESG_SET_128BIT_NETWORK_KEY_ID, b'\x01' + KEY16, '01' + '..' * 16),
    (aw.MESG_SET_ENCRYPT_KEY_ID, b'\x03' + KEY16, '03' + '..' * 16),
    (aw.MESG_SET_ENCRYPT_INFO_ID, bytes([aw.ENCRYPTION_INFO_SET_RNG_SEED]) + KEY16,
     '02' + '..' * 16),
    (aw.MESG_CRYPTO_KEY_NVM_OP_ID, b'\x01\x02' + KEY16, '0102' + '..' * 16),
    (aw.MESG_RADIANT_SET_KEY_ID, b'\x01\x80' + KEY16, '0180' + '..' * 16),
    (aw.MESG_RADIANT_PAIRING_ID, b'\x00\x02' + KEY16 + KEY16, '..' * 34),
]
REPO = Path(__file__).resolve().parent.parent


def leaks(text):
    """Every run of two consecutive key bytes found in `text`, as hex in any
    case (the decoded body, the raw URBs and the header all spell bytes so),
    and every single key byte the header spells as a field (``0xC8``)."""
    low = text.lower()
    found = {KEY16[i:i + 2].hex() for i in range(len(KEY16) - 1)
             if KEY16[i:i + 2].hex() in low}
    found |= set(re.findall(r'0x(?:c[1-9a-f]|d0)(?![0-9a-f])', low))
    return sorted(found)


REDACTED_TAIL = '  ' + 'REDACTED' + '  ' + '[ambiguous: inside a corrupt key frame]'


def lucky(key, inner_id, inner_body):
    """A corrupt 0x7E carrying `key`'s first four bytes, then a frame that
    checks by luck: `inner_id` with a body built from the rest of the key by
    `inner_body`. Everything after the 0x7E is key bytes in reality, so no
    output may depend on `key`."""
    outer = bytes([0xA4, 0x05, aw.MESG_SET_ENCRYPT_KEY_ID, 0x00]) + key[:4]
    chk = 0
    for b in outer:
        chk ^= b
    assert chk != 0xA4, 'outer candidate must fail its checksum'
    assert 0xA4 not in key
    return outer + aw.frame(inner_id, inner_body(key[4:]))


class KeyRedactionTests(unittest.TestCase):
    """Default and -o output never carries key bytes; --raw is the explicit
    sensitive mode (TODO: redact private keys in decoded USB traces)."""

    def decode(self, data, **kwargs):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(data)
            header, lines = dp.decode(path, **kwargs)
        return '\n'.join(header), lines

    def main_text(self, data, *args):
        """(stdout, stderr, -o file text or None) of main() on `data`."""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'sample.pcap'
            path.write_bytes(data)
            out_file = Path(tmp) / 'out.txt'
            argv = [str(path)] + [str(out_file) if a == '{out}' else a for a in args]
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                self.assertEqual(dp.main(argv), 0)
            body = out_file.read_text(encoding='utf-8') if out_file.exists() else None
        return out.getvalue(), err.getvalue(), body

    def test_every_key_message_both_directions(self):
        for msg_id, body, want in KEY_FRAMES:
            for endpoint, direction in ((0x01, 'host->dev'), (0x81, 'dev->host')):
                with self.subTest(msg=hex(msg_id), direction=direction):
                    header, lines = self.decode(pcap(
                        usb(aw.frame(msg_id, body), endpoint=endpoint)))
                    self.assertEqual(lines, [
                        f'     0.000  {direction}  {dp.MESSAGE_NAMES[msg_id]} {want}'])
                    self.assertEqual(leaks(header + '\n'.join(lines)), [])

    def test_encrypt_info_only_the_rng_seed_is_secret(self):
        _, lines = self.decode(pcap(
            host(aw.MESG_SET_ENCRYPT_INFO_ID, b'\x02' + KEY16),
            host(aw.MESG_SET_ENCRYPT_INFO_ID, b'\x00\x11\x22\x33\x44')))
        self.assertTrue(lines[0].endswith('SET_ENCRYPT_INFO 02' + '..' * 16))
        self.assertTrue(lines[1].endswith('SET_ENCRYPT_INFO 0011223344'))
        self.assertEqual(leaks('\n'.join(lines)), [])

    def test_nvm_crypto_op_store_and_load_are_both_masked(self):
        # The operation byte is not trusted to say which form a frame is.
        _, lines = self.decode(pcap(
            host(aw.MESG_CRYPTO_KEY_NVM_OP_ID, b'\x01\x02' + KEY16),
            host(aw.MESG_CRYPTO_KEY_NVM_OP_ID, b'\x00\x01\x00')))
        self.assertTrue(lines[0].endswith('CRYPTO_KEY_NVM_OP 0102' + '..' * 16))
        self.assertTrue(lines[1].endswith('CRYPTO_KEY_NVM_OP 0001..'))
        self.assertEqual(leaks('\n'.join(lines)), [])

    def test_key_frame_split_across_urbs(self):
        for cuts in ((4,), (7,), (2, 5, 9)):
            with self.subTest(cuts=cuts):
                parts, prev = [], 0
                for c in cuts + (len(NETKEY),):
                    parts.append(usb(NETKEY[prev:c]))
                    prev = c
                header, lines = self.decode(pcap(*parts))
                self.assertEqual(len(lines), 1)
                self.assertTrue(lines[0].endswith('NETWORK_KEY 00' + '..' * 8))
                self.assertEqual(leaks(header + '\n'.join(lines)), [])

    def test_eof_recovered_key_frame_shows_name_and_length(self):
        header, lines = self.decode(pcap(usb(b'\xa4\xff\x00' + NETKEY)))
        self.assertEqual(lines, ['     0.000  dev->host  NETWORK_KEY len=9  '
                                 + dp.HEURISTIC_MARK])
        self.assertIn('heuristic_messages=1', header)
        self.assertEqual(leaks(header + '\n'.join(lines)), [])

    def test_frame_inside_a_corrupt_key_candidate_is_not_printed(self):
        """The LUCKY case: the BROADCAST_DATA that checks by luck inside a
        corrupt 0x7E shows neither name nor length (its id and length are
        key bytes too) and is not counted. The real frame after it falls in
        the same window: a LEN byte could have claimed it."""
        header, lines = self.decode(pcap(usb(LUCKY + PLAIN)))
        self.assertIn('bad_checksum_candidates=1', header)
        self.assertIn('ambiguous_messages=2', header)
        self.assertEqual(lines, ['     0.000  dev->host' + REDACTED_TAIL] * 2)
        self.assertNotIn('broadcasts=', header)
        self.assertEqual(leaks(header + '\n'.join(lines)), [])

    def assert_key_independent(self, make):
        """decode() of make(key) gives the same header and lines for two
        different keys, and spells no byte of the 0xC1.. one."""
        outs = []
        for key in (KEY16, bytes(range(0x31, 0x41))):
            header, lines = self.decode(make(key))
            outs.append((header, lines))
        self.assertEqual(outs[0], outs[1])
        self.assertEqual(leaks(outs[0][0] + '\n'.join(outs[0][1])), [])
        return outs[0]

    def test_lucky_frames_leave_nothing_in_the_header(self):
        """A frame that checks by luck inside a corrupt key frame feeds no
        response count, period, FE-C ledger, broadcast count or slot timing."""
        cases = {
            'response': lambda k: pcap(usb(lucky(
                k, aw.MESG_RESPONSE_EVENT_ID, lambda r: bytes([1]) + r[:2]))),
            'event': lambda k: pcap(usb(lucky(
                k, aw.MESG_RESPONSE_EVENT_ID,
                lambda r: bytes([r[0], aw.MESG_EVENT_ID, r[1]])))),
            'period': lambda k: pcap(
                usb(lucky(k, aw.MESG_CHANNEL_MESG_PERIOD_ID,
                          lambda r: bytes([1]) + r[:2]), endpoint=0x01),
                *[rx(1, 1000 + n * 8192) for n in range(12)],
                times=[0.5] + [1.0 + n * 0.25 for n in range(12)]),
            'fec page': lambda k: pcap(
                host(aw.MESG_CHANNEL_ID_ID, [1, 0x34, 0x12, ap.FEC_DEVICE_TYPE, 5]),
                host(aw.MESG_ASSIGN_CHANNEL_ID, [1, 0, 0]),
                usb(lucky(k, aw.MESG_ACKNOWLEDGED_DATA_ID,
                          lambda r: bytes([1]) + r[:8]), endpoint=0x01)),
            'broadcast': lambda k: pcap(usb(lucky(
                k, aw.MESG_BROADCAST_DATA_ID, lambda r: r[:9]))),
        }
        for name, make in cases.items():
            with self.subTest(case=name):
                header, lines = self.assert_key_independent(make)
                self.assertIn('ambiguous_messages=1', header)

    def test_corrupt_len_byte_does_not_shrink_the_window(self):
        # A 0x46 whose LEN reads 1: the candidate claims 5 bytes and fails,
        # but the real key runs on, and a frame that checks by luck starts
        # past the claimed end.
        data = (bytes([0xA4, 0x01, aw.MESG_NETWORK_KEY_ID, 0x00]) + KEY8[:3]
                + aw.frame(aw.MESG_RESPONSE_EVENT_ID, bytes([1, 0xC7, 0xC8])))
        header, lines = self.decode(pcap(usb(data)))
        self.assertIn('bad_checksum_candidates=1', header)
        self.assertEqual(lines, ['     0.000  dev->host' + REDACTED_TAIL])
        self.assertEqual(leaks(header + '\n'.join(lines)), [])

    def test_failed_urb_keeps_a_key_frame_it_cut_tainted(self):
        # A 0x46 begun in a URB that then fails: the rest of the key arrives
        # in the next URB, and holds a frame that checks by luck.
        header, lines = self.decode(pcap(
            usb(NETKEY[:4]), usb(b'', status=1),
            usb(b'\xc1\xc2' + aw.frame(aw.MESG_RESPONSE_EVENT_ID,
                                        bytes([1, 0xC7, 0xC8])))))
        self.assertEqual(lines, ['     0.002  dev->host' + REDACTED_TAIL])
        self.assertEqual(leaks(header + '\n'.join(lines)), [])

    def test_failed_urb_without_a_key_frame_clears_the_taint(self):
        # A corrupt 0x7E leaves "a4 03" waiting; a failed URB discards it,
        # so the clean frame after it is no longer near any key candidate.
        header, lines = self.decode(pcap(
            usb(bytes([0xA4, 0x05, aw.MESG_SET_ENCRYPT_KEY_ID, 0x00, 0xC1, 0xC2,
                       0xC3, 0xC4, 0xA4, 0x03])),
            usb(b'\x00\x00', status=1), usb(PLAIN)))
        self.assertEqual(lines, ['     0.002  dev->host  RESPONSE_EVENT 004600'])

    def test_corrupt_non_key_candidate_taints_nothing(self):
        inner = aw.frame(aw.MESG_STARTUP_MESG_ID, b'\x01')
        lucky = bytes([0xA4, 0x05, aw.MESG_CHANNEL_ID_ID, 0, 1, 2, 3, 4]) + inner
        _, lines = self.decode(pcap(usb(lucky)))
        self.assertEqual(lines, ['     0.000  dev->host  STARTUP_MESG 01'])

    def test_taint_survives_a_urb_boundary(self):
        _, lines = self.decode(pcap(usb(LUCKY[:9]), usb(LUCKY[9:] + PLAIN)))
        self.assertEqual(lines[0], '     0.001  dev->host' + REDACTED_TAIL)
        self.assertEqual(leaks('\n'.join(lines)), [])

    def all_keys_pcap(self):
        packets = []
        for msg_id, body, _ in KEY_FRAMES:
            packets += [host(msg_id, body), dev(msg_id, body)]
        packets += [usb(LUCKY + PLAIN), usb(b'\xa4\xff\x00' + NETKEY)]
        return pcap(*packets)

    def test_out_file_and_stdout(self):
        stdout, stderr, body = self.main_text(self.all_keys_pcap(), '-o', '{out}')
        self.assertEqual(leaks(stdout + stderr + body), [])
        self.assertIn('NETWORK_KEY 00' + '..' * 8, body)
        self.assertNotIn('SENSITIVE', stdout + body)
        self.assertEqual(stderr, '')

    def test_default_stdout(self):
        stdout, stderr, _ = self.main_text(self.all_keys_pcap())
        self.assertEqual(leaks(stdout + stderr), [])
        self.assertFalse(stdout.startswith('#'))

    def test_summary(self):
        stdout, _, _ = self.main_text(self.all_keys_pcap(), '--summary')
        self.assertEqual(leaks(stdout), [])
        self.assertIn('1  host->dev RADIANT_PAIRING\n', stdout)

    def test_raw_is_marked_sensitive_and_unredacted(self):
        data = self.all_keys_pcap()
        stdout, stderr, _ = self.main_text(data, '--raw')
        self.assertEqual(stdout.splitlines()[0], dp.SENSITIVE_LINE)
        self.assertIn('may contain keys', stderr)
        self.assertIn(KEY16.hex(), stdout)
        self.assertIn('NETWORK_KEY 00' + KEY8.hex(), stdout)
        self.assertIn('raw ' + NETKEY.hex(), stdout)
        # Ambiguous frames show their bytes in --raw too.
        self.assertIn('BROADCAST_DATA c5c6', stdout)

        stdout, stderr, body = self.main_text(data, '--raw', '-o', '{out}')
        self.assertEqual(body.splitlines()[0], dp.SENSITIVE_LINE)
        # The count is of decoded lines, not the SENSITIVE header.
        self.assertIn(f'({len(body.splitlines()) - 1} lines)', stdout)
        self.assertIn('may contain keys', stderr)
        self.assertIn(KEY16.hex(), body)
        self.assertEqual(leaks(stdout), [])   # the header carries no bytes

    def test_non_key_frames_unchanged_and_still_parse(self):
        """CHANNEL_ID, CHANNEL_PERIOD and timestamped data decode exactly as
        in --raw, among key frames, and timing_from_lines() / phase() read
        them back."""
        packets, times = [], []
        for msg_id, body, _ in KEY_FRAMES:
            packets.append(host(msg_id, body))
            times.append(0.5 + len(times) / 1000)
        for ch in (2, 3):
            packets += [host(aw.MESG_CHANNEL_ID_ID, [ch, 0x34, 0x12, 11, 5]),
                        host(aw.MESG_CHANNEL_MESG_PERIOD_ID, [ch, 0x00, 0x20])]
            times += [0.6 + ch / 100, 0.6 + ch / 100 + 0.001]
        for n in range(12):
            if n == 5:
                continue                         # one missed slot on ch 3
            packets.append(rx(3, 1000 + n * 8192))
            times.append(1.0 + n * 0.25)
            packets.append(rx(2, 1200 + n * 8192, device_number=0x5678))
            times.append(1.0 + n * 0.25 + 0.001)
        data = pcap(*packets, times=times)
        _, redacted = self.decode(data)
        _, raw = self.decode(data, raw=True)
        key_names = {dp.MESSAGE_NAMES[m] for m, _, _ in KEY_FRAMES}
        raw_decoded = [l for l in raw if ' raw ' not in l]
        self.assertEqual(len(raw_decoded), len(redacted))
        for a, b in zip(redacted, raw_decoded):
            if a.split()[2] not in key_names:
                self.assertEqual(a, b)
        self.assertEqual(leaks('\n'.join(redacted)), [])
        timing = dp.timing_from_lines(redacted)
        self.assertEqual(timing.periods[3][0][1], 8192)
        self.assertEqual(timing.rx_frames[3], 11)
        rows, report = dp.phase(redacted, 3, 2)
        self.assertEqual([r[1] for r in rows].count(False), 1)
        self.assertIn('12 slots, 1 missed', report[0])


def _c_switch(text, start, case_re, value):
    """{case label -> value(return expression)} from the switch statement
    after `start` in C source `text`, up to its `default:` label."""
    body = text[text.index(start):]
    body = body[body.index('switch'):body.index('default:')]
    out, labels = {}, []
    for m in re.finditer(r'case\s+(' + case_re + r')\s*:|return\s+([^;]+);', body):
        if m.group(1):
            labels.append(m.group(1))
            continue
        got = value(' '.join(m.group(2).split()))
        for label in labels:
            out[label] = got
        labels = []
    return out


class KeyRuleTableTests(unittest.TestCase):
    """ant_key_msgs mirrors the firmware's and the shim's key rules: drift in
    either C switch fails here."""

    def test_matches_the_firmware_key_msg_keep(self):
        text = (REPO / 'apps/common/ant_serial_bridge.c').read_text(encoding='utf-8')

        def value(expr):
            if expr.isdigit():
                return int(expr), None
            m = re.fullmatch(r'\(len >= 1 && body\[0\] == RADIANT_WIRE_(\w+)\) '
                             r'\? (\d+) : KEY_MSG_NONE', expr)
            self.assertIsNotNone(m, expr)
            return int(m.group(2)), getattr(aw, m.group(1))

        table = _c_switch(text, 'static __noinline uint8_t key_msg_keep(',
                          r'RADIANT_WIRE_\w+', value)
        self.assertEqual({getattr(aw, k[len('RADIANT_WIRE_'):]): v
                          for k, v in table.items()}, akm.KEY_MSGS)

    def test_matches_the_shim_key_keep(self):
        text = (REPO / 'tools/zwift_shim/dsi_siusbxp.c').read_text(encoding='utf-8')

        def value(expr):
            if expr.isdigit():
                return int(expr), None
            m = re.fullmatch(r'f\[1\] >= 1 && f\[3\] == (0x[0-9A-Fa-f]+) \? (\d+) : -1',
                             expr)
            self.assertIsNotNone(m, expr)
            return int(m.group(2)), int(m.group(1), 16)

        table = _c_switch(text, 'static int key_keep(', r'0x[0-9A-Fa-f]+', value)
        self.assertEqual({int(k, 16): v for k, v in table.items()}, akm.KEY_MSGS)

    def test_key_msg_keep(self):
        self.assertIsNone(akm.key_msg_keep(aw.MESG_BROADCAST_DATA_ID, KEY8))
        self.assertIsNone(akm.key_msg_keep(aw.MESG_SET_ENCRYPT_INFO_ID, b''))
        self.assertIsNone(akm.key_msg_keep(aw.MESG_SET_ENCRYPT_INFO_ID, b'\x00\x01'))
        self.assertEqual(akm.key_msg_keep(aw.MESG_SET_ENCRYPT_INFO_ID, b'\x02\x01'), 1)
        self.assertEqual(akm.key_msg_keep(aw.MESG_RADIANT_SET_KEY_ID, b'\x01'), 1)
        self.assertEqual(akm.key_msg_keep(aw.MESG_RADIANT_PAIRING_ID, KEY8), 0)


if __name__ == '__main__':
    unittest.main()
