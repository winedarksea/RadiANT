#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate and check the frozen class-4 host vectors.

    python tools/gen_weight_vectors.py
    python tools/gen_weight_vectors.py --check
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
from types import SimpleNamespace

import ant_provenance as pv
import ant_provenance_model as model
import ant_provenance_weight as weight
import ant_provenance_weight_verify as verifier
import gen_provenance_vectors as base_vectors

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "tools" / "vectors" / "provenance" / "weight-scale"
NONCE = bytes.fromhex("00112233445566778899aabbccddeeff")
SERVING = pv.ChannelId(0x1234, 0x77, 5)
FW = pv.FirmwareId(1, 4, 0, 1, 0x26120101)


class VectorTrust:
    now = 100
    competition = False
    policy = SimpleNamespace(classes=(pv.CLASS_WEIGHT_SCALE,))
    def check_chain(self, cert, race_time, **kwargs):
        return SimpleNamespace(accepted=True, reasons=())


def fixture():
    root_d = base_vectors.vector_key("root")
    batch_d = base_vectors.vector_key("batch")
    device_d = base_vectors.vector_key("device")
    batch = pv.Certificate(0, pv.key_id(pv.compressed_of(root_d)), 300, 0,
        0, 4, 1, 1, 0, pv.compressed_of(batch_d), batch=True).signed_by(root_d)
    cert = pv.Certificate(0, pv.key_id(batch.public_key), 300, 1, 1, 4, 2,
        1, pv.CLASS_WEIGHT_SCALE, pv.compressed_of(device_d)).signed_by(batch_d)
    ident = model.DeviceIdentity(device_d, cert, SERVING, pv.NO_SIBLING, FW, 8)
    return ident, cert


def vectors():
    ident, cert = fixture()
    outputs = []
    for name, stable_at, request_at, weight_centi, tare, unload, counter in (
        ("fresh-positive", 6410, 6600, 7500, False, False, 1),
        ("fresh-loaded-tare", 6410, 6600, 7500, True, False, 1),
        ("stale-reading", 6410, 10000, 7500, False, False, 1),
        ("held-reading-counter-reuse", 6410, 6610, 7500, False, False, 1),
        ("unloaded-new-reading", 6610, 6800, 7500, False, True, 2),
    ):
        scale = weight.WeightScaleModel(ident, wake_window=3000,
            calibration_method=1, calibration_age=0, resolution=1,
            empty_threshold=5)
        scale.zero(6000)
        scale.step_on(weight_centi, stable_at - 10)
        if tare:
            # A tare under load, then the reading it shifts.
            scale.zero(stable_at - 5)
        scale.set_stable(True, stable_at)
        if unload:
            scale.step_off(stable_at + 2)
            scale.step_on(weight_centi, stable_at + 3)
            scale.set_stable(True, stable_at + 4)
        scale.weighing_counter = counter
        scale.wake(request_at - 1)
        obj = scale.request_statement(NONCE, request_at)
        policy = weight.WeightPolicy()
        receipt = verifier.verify_weigh_in(cert, obj, trust=VectorTrust(),
            nonce=NONCE, serving=SERVING, policy=policy, now_us=1_800_000_000,
            unix_s=100)
        frames = scale.statement_frames(obj)
        outputs.append({"name": name, "nonce": NONCE.hex(),
            "object_hex": obj.hex(), "frames_hex": [f.hex() for f in frames],
            "frame_count": len(frames), "receipt": receipt.to_obj(),
            "transfer_10s_c64": scale.transfer_timing(start_at=request_at,
                                                        frame_count=len(frames))})
    content = (json.dumps({"schema": "radiant-weight-vectors/1",
                           "layout": "manifest[31:54]=weight settings",
                           "vectors": outputs}, sort_keys=True, indent=2) + "\n")
    digest = hashlib.sha256(content.encode()).hexdigest()
    return content, digest


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    content, digest = vectors()
    vector_file = OUT / "weight-scale.json"
    frozen_file = OUT / "FROZEN"
    frozen = digest + "  weight-scale.json\n"
    if args.check:
        if not vector_file.exists() or vector_file.read_text(encoding="utf-8") != content:
            raise SystemExit("weight-scale vector file is stale; regenerate it")
        if not frozen_file.exists() or frozen_file.read_text(encoding="utf-8") != frozen:
            raise SystemExit("weight-scale FROZEN digest is stale")
    else:
        vector_file.write_text(content, encoding="utf-8", newline="\n")
        frozen_file.write_text(frozen, encoding="ascii", newline="\n")
    print(digest)


if __name__ == "__main__":
    main()
