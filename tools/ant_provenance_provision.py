#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Issue DEVELOPMENT provenance certificates. NOT FOR PRODUCTION.

    python tools/ant_provenance_provision.py issue --device-pub <hex>
        --serial N [--batch "demo batch"] [--model M] [--hw-rev R]
        [--profiles 0x03] [--equipment 1] [--assurance 0]
        [--issue-date YYYY-MM-DD]
    # Development 0x77 scale certificate (demo batch grants profile bit 2):
    python tools/ant_provenance_provision.py issue --device-pub <hex>
        --serial N --equipment 4 --profiles 0x04
    python tools/ant_provenance_provision.py reissue --cert <hex> --batch NAME
        [--issue-date YYYY-MM-DD]
    python tools/ant_provenance_provision.py revoke --signer NAME --sequence N
        --issued T --entry KIND:EFFECTIVE:HEX [--entry ...]
    python tools/ant_provenance_provision.py rollover --outgoing NAME
        --successor NAME --not-before T --not-after T
    python tools/ant_provenance_provision.py keys

Every issuer here is a named development key from
tools/ant_provenance_fixtures.py whose PRIVATE KEY IS PUBLISHED. The default
issuer is the RadiANT demo batch under the demo root, which competition mode
rejects whatever the certificate claims. A certificate printed here is the
120-byte hex a device takes with `prov cert <hex>` (device shell, later
package); `--device-pub` takes the 33-byte compressed key `provenance pubkey`
prints, or a 65-byte uncompressed / 64-byte X||Y key, validated either way.

A real manufacturer issues from its own production records of (serial,
device public key) with keys this repository never sees. Reissue is how a
batch compromise is recovered (12.1.12): same device key, new batch.
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_fixtures as fx  # noqa: E402
import radiant_p256 as p256  # noqa: E402

BANNER = "WARNING: " + fx.NOT_FOR_PRODUCTION
ISSUER_NAMES = (fx.Fixtures.DEMO_BATCH, fx.Fixtures.B1, fx.Fixtures.B2,
                fx.Fixtures.B3)
ROOT_NAMES = (fx.Fixtures.DEMO_ROOT, fx.Fixtures.ROOT_A, fx.Fixtures.ROOT_S)


class UsageError(Exception):
    pass


def _hex(text: str) -> bytes:
    try:
        return bytes.fromhex("".join(text.split()))
    except ValueError as exc:
        raise UsageError("not hex: %r" % text[:40]) from exc


def device_key(text: str) -> bytes:
    """Any SEC 1 encoding of a valid point, returned compressed."""
    data = _hex(text)
    try:
        if len(data) == pv.COMPRESSED_LEN:
            point = p256.decode_compressed(data)
        elif len(data) == p256.UNCOMPRESSED_LEN:
            point = p256.decode_uncompressed(data)
        elif len(data) == pv.RAW_LEN:
            point = p256.decode_raw(data)
        else:
            raise UsageError("a device key is 33, 64 or 65 bytes")
    except p256.InvalidPointError as exc:
        raise UsageError("device key is not a valid P-256 point: %s" % exc)
    return p256.encode_compressed(point)


def issue_date(text: str | None) -> int:
    if text is None:
        return (datetime.datetime.now(datetime.timezone.utc).date()
                - datetime.date(2000, 1, 1)).days
    try:
        y, m, d = (int(x) for x in text.split("-"))
        return (datetime.date(y, m, d) - datetime.date(2000, 1, 1)).days
    except ValueError as exc:
        raise UsageError("issue date is YYYY-MM-DD") from exc


def _issuer(name: str, allowed) -> str:
    if name not in allowed:
        raise UsageError("issuer %r is not a development key; one of %s"
                         % (name, ", ".join(allowed)))
    return name


def issue(args) -> dict:
    batch_name = _issuer(args.batch, ISSUER_NAMES)
    batch = {fx.Fixtures.DEMO_BATCH: lambda f: f.demo_batch,
             fx.Fixtures.B1: lambda f: f.b1, fx.Fixtures.B2: lambda f: f.b2,
             fx.Fixtures.B3: lambda f: f.b3}[batch_name](fx.build())
    try:
        cert = pv.Certificate(
            assurance=args.assurance, issuer_key_id=pv.key_id(
                batch.public_key),
            manufacturer_id=batch.manufacturer_id, model=args.model,
            hw_revision=args.hw_rev, profiles=args.profiles,
            serial=args.serial, issue_date=issue_date(args.issue_date),
            equipment_type=args.equipment,
            public_key=device_key(args.device_pub)).signed_by(
                fx.scalar(batch_name))
    except (pv.MalformedError, TypeError) as exc:
        raise UsageError(str(exc)) from exc
    return describe(cert, batch_name)


def reissue(args) -> dict:
    try:
        old = pv.Certificate.decode(_hex(args.cert))
    except pv.MalformedError as exc:
        raise UsageError(str(exc)) from exc
    args.device_pub = old.public_key.hex()
    for name in ("model", "profiles", "serial", "assurance"):
        setattr(args, name, getattr(old, name))
    args.hw_rev = old.hw_revision
    args.equipment = old.equipment_type
    out = issue(args)
    out["replaces_cert_hash"] = old.hash().hex()
    return out


def describe(cert: pv.Certificate, issuer: str) -> dict:
    return {"warning": fx.NOT_FOR_PRODUCTION, "issuer": issuer,
            "cert": cert.encode().hex(), "cert_hash": cert.hash().hex(),
            "key_fingerprint": pv.key_fingerprint(cert.public_key).hex(),
            "device_shell": "prov cert %s" % cert.encode().hex()}


def revoke(args) -> dict:
    signer = _issuer(args.signer, ROOT_NAMES)
    entries = []
    for text in args.entry:
        parts = text.split(":")
        if len(parts) != 3:
            raise UsageError("entry is KIND:EFFECTIVE:HEX, got %r" % text)
        try:
            kind, eff = int(parts[0], 0), int(parts[1], 0)
        except ValueError as exc:
            raise UsageError("entry kind and effective time are integers "
                             "(%r)" % text) from exc
        ident = _hex(parts[2])
        # No silent padding: kinds 3 and 4 take the 8-byte key id (the 24
        # zero bytes are added here, explicitly), every other kind exactly
        # 32 bytes.
        if kind in (pv.REVOKE_BATCH_KEY_ID, pv.REVOKE_ROOT_KEY_ID):
            if len(ident) != 8:
                raise UsageError("a kind %d identifier is an 8-byte key id"
                                 % kind)
            ident += bytes(24)
        elif len(ident) != 32:
            raise UsageError("a kind %d identifier is 32 bytes, got %d"
                             % (kind, len(ident)))
        try:
            entries.append(pv.RevocationEntry(kind, eff, ident))
        except (pv.MalformedError, TypeError) as exc:
            raise UsageError("entry %r: %s" % (text, exc)) from exc
    try:
        lst = fx.revocation_list(signer, args.sequence, args.issued, entries)
    except (pv.MalformedError, TypeError) as exc:
        raise UsageError(str(exc)) from exc
    return {"warning": fx.NOT_FOR_PRODUCTION, "signer": signer,
            "list": lst.encode().hex()}


def rollover(args) -> dict:
    out_name = _issuer(args.outgoing, ROOT_NAMES)
    succ = _issuer(args.successor, ROOT_NAMES)
    try:
        ro = pv.Rollover(fx.MFR, pv.key_id(fx.public(out_name)),
                         fx.public(succ), args.not_before,
                         args.not_after).signed_by(fx.scalar(out_name))
    except pv.MalformedError as exc:
        raise UsageError(str(exc)) from exc
    return {"warning": fx.NOT_FOR_PRODUCTION, "rollover": ro.encode().hex()}


def keys(_args) -> dict:
    return {"warning": fx.NOT_FOR_PRODUCTION,
            "derivation": "d = SHA-256(%r || name) mod (n - 1) + 1"
                          % fx.SEED.decode("ascii"),
            "keys": {name: {"public": fx.public(name).hex(),
                            "key_id": pv.key_id(fx.public(name)).hex(),
                            "private": "%064x" % fx.scalar(name)}
                     for name in ROOT_NAMES + ISSUER_NAMES}}


def parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=BANNER)
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("issue", help="issue a device certificate")
    p.add_argument("--device-pub", required=True, dest="device_pub")
    p.add_argument("--serial", type=lambda s: int(s, 0), required=True)
    p.add_argument("--batch", default=fx.Fixtures.DEMO_BATCH)
    p.add_argument("--model", type=lambda s: int(s, 0), default=0)
    p.add_argument("--hw-rev", type=lambda s: int(s, 0), default=0,
                   dest="hw_rev")
    p.add_argument("--profiles", type=lambda s: int(s, 0), default=0x03)
    p.add_argument("--equipment", type=lambda s: int(s, 0),
                   default=pv.CLASS_TRAINER)
    p.add_argument("--assurance", type=lambda s: int(s, 0), default=0)
    p.add_argument("--issue-date", dest="issue_date")
    p = sub.add_parser("reissue", help="reissue a certificate, same key")
    p.add_argument("--cert", required=True)
    p.add_argument("--batch", required=True)
    p.add_argument("--issue-date", dest="issue_date")
    p = sub.add_parser("revoke", help="sign a development revocation list")
    p.add_argument("--signer", required=True)
    p.add_argument("--sequence", type=int, required=True)
    p.add_argument("--issued", type=int, required=True)
    p.add_argument("--entry", action="append", required=True)
    p = sub.add_parser("rollover", help="sign a development root rollover")
    p.add_argument("--outgoing", required=True)
    p.add_argument("--successor", required=True)
    p.add_argument("--not-before", type=int, required=True, dest="not_before")
    p.add_argument("--not-after", type=int, required=True, dest="not_after")
    sub.add_parser("keys", help="print the development keys (all published)")
    return ap


COMMANDS = {"issue": issue, "reissue": reissue, "revoke": revoke,
            "rollover": rollover, "keys": keys}


def main(argv=None) -> int:
    try:
        args = parser().parse_args(argv)
    except SystemExit as exc:
        return 2 if exc.code else 0
    print(BANNER, file=sys.stderr)
    try:
        out = COMMANDS[args.command](args)
    except UsageError as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2
    except Exception as exc:  # noqa: BLE001 - any surprise is exit 2
        print("error: unexpected %s: %s" % (type(exc).__name__, exc),
              file=sys.stderr)
        return 2
    print(json.dumps(out, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
