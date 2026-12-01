#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Optional BLE carriage helpers for provenance Milestone 3.

Objects and request bodies remain the §12 logical objects. The small BLE
envelopes here replace ANT's 8-byte frame headers and are deliberately
independent of the verifier's trust and race policy.
"""
from __future__ import annotations

from dataclasses import dataclass

SERVICE_UUID = "8f3c2e10-6b5a-4d8f-9c72-1e4a6b3d0000"
REQUEST_UUID = "8f3c2e10-6b5a-4d8f-9c72-1e4a6b3d0001"
OBJECT_UUID = "8f3c2e10-6b5a-4d8f-9c72-1e4a6b3d0002"
BLE_KIND_SESSION = 3
BLE_KIND_CLOSE = 4  # BLE remap; the §12 logical close kind remains 3
BLE_REQUEST_HEADER_LEN = 4
BLE_OBJECT_HEADER_LEN = 4


def _u8(value: int, name: str) -> int:
    if not isinstance(value, int) or not 0 <= value <= 255:
        raise ValueError(f"{name} must be a byte")
    return value


def fragment_request(op: int, body: bytes, mtu: int = 23,
                     transfer_id: int = 0) -> list[bytes]:
    """Return [op, tid, index, count, data] writes, safe at the default MTU."""
    _u8(op, "op")
    _u8(transfer_id, "transfer id")
    body = bytes(body)
    chunk = mtu - 3 - BLE_REQUEST_HEADER_LEN
    if chunk < 1:
        raise ValueError("ATT MTU is too small")
    count = max(1, (len(body) + chunk - 1) // chunk)
    if count > 255:
        raise ValueError("request needs too many fragments")
    return [bytes((op, transfer_id, i, count)) + body[i*chunk:(i+1)*chunk]
            for i in range(count)]


def fragment_object(kind: int, transfer_id: int,
                    obj: bytes, mtu: int = 23) -> list[bytes]:
    """Fragment one logical §12 object for notifications (MTU-7 data bytes)."""
    for v, n in ((kind, "kind"), (transfer_id, "transfer id")):
        _u8(v, n)
    obj = bytes(obj)
    chunk = mtu - 3 - BLE_OBJECT_HEADER_LEN
    if chunk < 1:
        raise ValueError("ATT MTU is too small")
    count = max(1, (len(obj) + chunk - 1) // chunk)
    if count > 255:
        raise ValueError("object needs too many fragments")
    return [bytes((kind, transfer_id, i, count)) +
            obj[i*chunk:(i+1)*chunk] for i in range(count)]


def join_object(notifications) -> tuple[int, int, bytes]:
    """Validate and join [kind, tid, index, count, data] notifications."""
    if not notifications:
        raise ValueError("no notifications")
    decoded = [bytes(n) for n in notifications]
    kind, tid, _, count = decoded[0][:4]
    if not count or len(decoded) != count:
        raise ValueError("incomplete BLE object")
    pieces = {}
    for n in decoded:
        if len(n) < 4 or n[:2] != bytes((kind, tid)) or n[3] != count:
            raise ValueError("mixed BLE object fragments")
        i = n[2]
        if i >= count or (i in pieces and pieces[i] != n[4:]):
            raise ValueError("invalid or conflicting BLE fragment")
        pieces[i] = n[4:]
    if set(pieces) != set(range(count)):
        raise ValueError("missing BLE object fragment")
    return kind, tid, b"".join(pieces[i] for i in range(count))


@dataclass(frozen=True)
class Checkpoint:
    """BLE checkpoint semantic tuple: slot,T,tick,epoch,accumulator,CMAC64."""
    slot: int
    t_code: int
    tick: int
    epoch: int
    accumulator: int
    tag: bytes

    def encode(self) -> bytes:
        if self.slot not in (0, 1) or self.t_code not in range(4):
            raise ValueError("invalid slot or T code")
        if not 0 <= self.tick <= 0xffffffff or not 0 <= self.epoch <= 0xffff:
            raise ValueError("tick or epoch out of range")
        if not 0 <= self.accumulator <= 0xffffffff or len(self.tag) != 8:
            raise ValueError("accumulator or 64-bit tag has wrong size")
        return (bytes((self.slot, self.t_code)) + self.tick.to_bytes(4, "little") +
                self.epoch.to_bytes(2, "little") +
                self.accumulator.to_bytes(4, "little") + bytes(self.tag))

    @classmethod
    def decode(cls, payload: bytes) -> Checkpoint:
        p = bytes(payload)
        if len(p) != 20:
            raise ValueError("BLE checkpoint must be 20 bytes")
        return cls(p[0], p[1], int.from_bytes(p[2:6], "little"),
                   int.from_bytes(p[6:8], "little"),
                   int.from_bytes(p[8:12], "little"), p[12:20])
