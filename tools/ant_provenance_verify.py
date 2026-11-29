#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verify a provenance certificate chain, statement, rollover or revocation
list, and print a JSON receipt (docs/radiant-security.md 12.1, 12.2.9).

    python tools/ant_provenance_verify.py [options] cert <hex>
    python tools/ant_provenance_verify.py [options] statement --cert <hex>
        --subtype plain|open|close --serving DEV:TYPE:TT --object <hex>
        (--nonce <hex> | --verifier-pub <hex> --context-hash <hex>
         | --open-hash <hex>)
    python tools/ant_provenance_verify.py [options] rollover <hex>
    python tools/ant_provenance_verify.py [options] revocations <file>...

Options (before the command):

    --mode demo|competition   default demo. Competition requires --policy and
                              takes no trust from the registry.
    --policy FILE             the platform's policy (docs/provenance-registry.md)
    --registry DIR            registry directory, repeatable; default
                              registry/provenance. Batch certificates and
                              revocation lists come from here in both modes.
    --revocations FILE        extra revocation list (hex text), repeatable
    --state FILE              revocation state: lists applied and when first
                              applied (read, then rewritten)
    --race-time T             server race time, unix seconds (default: now)
    --now T                   verifier clock, unix seconds (default: now)

Exit status: 0 accepted (for `cert` and `statement` in competition mode, also
eligible under the policy), 1 rejected or ineligible, 2 usage or a bad
policy/registry file.

Demo mode reports a chain through the RadiANT demo root as "valid development
signature". Nothing is eligible in demo mode. The demo root's private key is
published; competition mode rejects every chain, list and rollover through
it, whatever manufacturer id or assurance level it claims.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_provenance_trust as trust  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
DEFAULT_REGISTRY = REPO / "registry" / "provenance"
SUBTYPES = {"plain": pv.STATEMENT_PLAIN, "open": pv.STATEMENT_OPEN,
            "close": pv.STATEMENT_CLOSE}


class UsageError(Exception):
    pass


def hexarg(text: str) -> bytes:
    text = "".join(text.split())
    try:
        return bytes.fromhex(text)
    except ValueError as exc:
        raise UsageError("not hex: %r" % text[:40]) from exc


def hexfile(path: str) -> bytes:
    try:
        return hexarg(Path(path).read_text(encoding="utf-8"))
    except OSError as exc:
        raise UsageError(str(exc)) from exc


def channel(text: str) -> pv.ChannelId:
    try:
        dev, typ, tt = (int(x, 0) for x in text.split(":"))
        return pv.ChannelId(dev, typ, tt)
    except (ValueError, pv.MalformedError) as exc:
        raise UsageError("channel is DEV:TYPE:TT, got %r" % text) from exc


def build_context(args) -> trust.TrustContext:
    policy = trust.Policy.load(args.policy) if args.policy else None
    registry = trust.Registry.load(*(args.registry or [DEFAULT_REGISTRY]))
    ctx = trust.TrustContext(args.mode, policy=policy, registry=registry)
    if args.state and Path(args.state).exists():
        ctx.revocations.restore(trust.load_json(args.state))
    ctx.apply_registry_revocations(args.now)
    ctx.apply_revocations([hexfile(p) for p in args.revocations or ()],
                          args.now)
    return ctx


def save_state(ctx, args):
    if args.state:
        Path(args.state).write_text(
            json.dumps(ctx.revocations.to_obj(), indent=2) + "\n",
            encoding="utf-8")


def run(ctx: trust.TrustContext, args) -> tuple:
    """(exit status, receipt dict)."""
    if args.command == "cert":
        chain = ctx.check_chain(hexarg(args.cert), args.race_time)
        elig = ctx.eligibility(chain) if chain.accepted else None
        ok = chain.accepted and (args.mode == trust.MODE_DEMO or not elig)
        return (0 if ok else 1), ctx.receipt(chain=chain, eligibility=elig)
    if args.command == "statement":
        serving = channel(args.serving)
        cert = hexarg(args.cert)
        held = {}
        if args.nonce:
            held["nonce"] = hexarg(args.nonce)
        if args.verifier_pub:
            held["verifier_pub_xy"] = hexarg(args.verifier_pub)
        if args.context_hash:
            held["context_hash"] = hexarg(args.context_hash)
        if args.open_hash:
            held["open_hash"] = hexarg(args.open_hash)
        try:
            st = trust.check_statement(cert, serving, SUBTYPES[args.subtype],
                                       hexarg(args.object), **held)
        except TypeError as exc:
            raise UsageError(str(exc)) from exc
        chain = ctx.check_chain(cert, args.race_time, serving=serving,
                                sibling=(st.statement.manifest.sibling
                                         if st.statement else None))
        elig = ctx.eligibility(chain, st) \
            if chain.accepted and st.valid else None
        ok = chain.accepted and st.valid and \
            (args.mode == trust.MODE_DEMO or not elig)
        return (0 if ok else 1), ctx.receipt(chain=chain, statement=st,
                                             eligibility=elig)
    if args.command == "rollover":
        ro = ctx.check_rollover(hexarg(args.rollover), args.now)
        return (0 if ro.accepted else 1), ctx.receipt(rollover=ro)
    if args.command == "revocations":
        outcomes = ctx.apply_revocations([hexfile(p) for p in args.files],
                                         args.now)
        receipt = ctx.receipt()
        receipt["outcomes"] = [{"file": f, "status": o.status,
                                "reasons": list(o.reasons),
                                "reported": list(o.reported)}
                               for f, o in zip(args.files, outcomes)]
        return (0 if all(o.accepted for o in outcomes) else 1), receipt
    raise UsageError("no command")


def parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Verify RadiANT provenance objects (development tool).")
    ap.add_argument("--mode", choices=trust.MODES, default=trust.MODE_DEMO)
    ap.add_argument("--policy")
    ap.add_argument("--registry", action="append")
    ap.add_argument("--revocations", action="append")
    ap.add_argument("--state")
    ap.add_argument("--race-time", type=int, dest="race_time")
    ap.add_argument("--now", type=int)
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("cert", help="check a device certificate's chain")
    p.add_argument("cert")
    p = sub.add_parser("statement", help="check a statement and its chain")
    p.add_argument("--cert", required=True)
    p.add_argument("--subtype", choices=sorted(SUBTYPES), required=True)
    p.add_argument("--serving", required=True)
    p.add_argument("--object", required=True)
    p.add_argument("--nonce")
    p.add_argument("--verifier-pub", dest="verifier_pub")
    p.add_argument("--context-hash", dest="context_hash")
    p.add_argument("--open-hash", dest="open_hash")
    p = sub.add_parser("rollover", help="check a root rollover")
    p.add_argument("rollover")
    p = sub.add_parser("revocations", help="check and apply revocation lists")
    p.add_argument("files", nargs="+")
    return ap


def main(argv=None) -> int:
    args = parser().parse_args(argv)
    now = int(time.time())
    if args.now is None:
        args.now = now
    if args.race_time is None:
        args.race_time = now
    try:
        ctx = build_context(args)
        status, receipt = run(ctx, args)
    except (UsageError, trust.TrustConfigError) as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2
    print(json.dumps(receipt, indent=2))
    save_state(ctx, args)
    return status


if __name__ == "__main__":
    sys.exit(main())
