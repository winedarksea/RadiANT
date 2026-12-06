#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Verify a provenance certificate chain, statement, rollover or revocation
list, and print a JSON receipt (docs/radiant-provenance-spec.md 12.1, 12.2.9).

    python tools/ant_provenance_verify.py --mode M [options] cert <hex>
    python tools/ant_provenance_verify.py --mode M [options] statement
        --cert <hex> --subtype plain|open|close --serving DEV:TYPE:TT
        --object <hex> (--nonce <hex> | --verifier-pub <hex>
        --context-hash <hex> | --open-hash <hex>)
    python tools/ant_provenance_verify.py --mode M [options] rollover <hex>
    python tools/ant_provenance_verify.py --mode M [options] revocations FILE...

Options (before the command):

    --mode demo|competition   required. Competition requires --policy and
                              takes no trust from the registry.
    --policy FILE             the platform's policy (docs/provenance-registry.md)
    --registry DIR            registry directory, repeatable; default
                              registry/provenance. Batch certificates and
                              revocation lists come from here in both modes.
    --revocations FILE        extra revocation list (hex text), repeatable
    --state FILE              existing revocation state (lists applied and
                              when first applied): read, then rewritten with
                              every list held. A missing file is an error.
    --new-state FILE          start a state file (refused if it exists).
                              Runs on one state file are serialized
                              through an OS lock on FILE.lock.
    --race-time T             server race time, unix seconds (default: now)
    --now T                   verifier clock, unix seconds (default: now)
    --development-fixture     TEST OPT-IN, recorded in the receipt: allows a
                              competition policy pinning development keys and
                              reports whether a chain would pass as a fixture
                              (fixture_would_accept). The chain is still
                              rejected and never eligible.

Exit status: 0 accepted (for `cert` and `statement` in competition mode, also
eligible under the policy), 1 rejected, ineligible, or a competition run in
which a --revocations list was not applied (a registry list that is not
applied fails only its manufacturer's chains), 2 usage, a bad policy,
registry or state file (including demo-mode state in competition), or any
unexpected error.

Demo mode reports every accepted chain as "valid development signature".
Nothing is eligible in demo mode.
"""

from __future__ import annotations

import argparse
import contextlib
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


def state_path(args):
    if args.state and args.new_state:
        raise UsageError("give --state or --new-state, not both")
    if args.state:
        if not Path(args.state).is_file():
            raise UsageError("--state %s does not exist (use --new-state to "
                             "start one)" % args.state)
        return Path(args.state)
    if args.new_state:
        if Path(args.new_state).exists():
            raise UsageError("--new-state %s already exists" % args.new_state)
        return Path(args.new_state)
    return None


@contextlib.contextmanager
def state_lock(target):
    """Hold an exclusive OS lock on `<target>.lock` (nothing when target is
    None), so concurrent --state runs cannot each read the state and write
    it back without the other's lists. The OS drops the lock when the
    process dies, so a crashed run never blocks a later one."""
    if target is None:
        yield
        return
    with open(str(target) + ".lock", "a+b") as f:
        if os.name == "nt":
            import msvcrt
            while True:  # LK_LOCK gives up after 10 s; wait as flock does
                try:
                    f.seek(0)
                    msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
                    break
                except OSError:
                    time.sleep(0.05)
            try:
                yield
            finally:
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
        else:
            import fcntl
            fcntl.flock(f.fileno(), fcntl.LOCK_EX)
            try:
                yield
            finally:
                fcntl.flock(f.fileno(), fcntl.LOCK_UN)


def build_context(args) -> trust.TrustContext:
    policy = trust.Policy.load(args.policy) if args.policy else None
    registry = trust.Registry.load(*(args.registry or [DEFAULT_REGISTRY]))
    ctx = trust.TrustContext(args.mode, policy=policy, registry=registry,
                             now=args.now,
                             development_fixture=args.development_fixture)
    if args.state:
        ctx.restore_state(trust.load_json(args.state))
    ctx.apply_registry_revocations()
    ctx.apply_revocations([hexfile(p) for p in args.revocations or ()])
    return ctx


def save_state(ctx, path):
    """Write the state durably: a temporary file, flushed to disk, then
    renamed over the state file, so a crash never leaves it half written."""
    if path is not None:
        tmp = Path(str(path) + ".tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            f.write(json.dumps(ctx.revocations.to_obj(), indent=2) + "\n")
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)


def run(ctx: trust.TrustContext, args) -> tuple:
    """(exit status, receipt dict)."""
    if args.command == "cert":
        chain = ctx.check_chain(hexarg(args.cert), args.race_time)
        receipt = ctx.receipt(chain=chain)
        ok = chain.accepted and (args.mode == trust.MODE_DEMO
                                 or receipt["eligible"])
    elif args.command == "statement":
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
        receipt = ctx.receipt(chain=chain, statement=st)
        ok = chain.accepted and st.valid and \
            (args.mode == trust.MODE_DEMO or receipt["eligible"])
    elif args.command == "rollover":
        ro = ctx.check_rollover(hexarg(args.rollover))
        receipt = ctx.receipt(rollover=ro)
        ok = ro.accepted
    elif args.command == "revocations":
        outcomes = ctx.apply_revocations([hexfile(p) for p in args.files])
        receipt = ctx.receipt()
        receipt["outcomes"] = [{"file": f, "status": o.status,
                                "reasons": list(o.reasons),
                                "reported": list(o.reported)}
                               for f, o in zip(args.files, outcomes)]
        ok = all(o.accepted for o in outcomes)
    else:
        raise UsageError("no command")
    run_failed = ctx.run_failed()
    return (0 if ok and not run_failed else 1), receipt


def parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        description="Verify RadiANT provenance objects (development tool).")
    ap.add_argument("--mode", choices=trust.MODES, required=True)
    ap.add_argument("--policy")
    ap.add_argument("--registry", action="append")
    ap.add_argument("--revocations", action="append")
    ap.add_argument("--state")
    ap.add_argument("--new-state", dest="new_state")
    ap.add_argument("--race-time", type=int, dest="race_time")
    ap.add_argument("--now", type=int)
    ap.add_argument("--development-fixture", action="store_true",
                    dest="development_fixture")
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
    try:
        args = parser().parse_args(argv)
    except SystemExit as exc:
        return 2 if exc.code else 0
    now = int(time.time())
    if args.now is None:
        args.now = now
    if args.race_time is None:
        args.race_time = now
    try:
        with state_lock(args.state or args.new_state):
            path = state_path(args)
            ctx = build_context(args)
            status, receipt = run(ctx, args)
            # The receipt is printed only once the state is durable.
            save_state(ctx, path)
        print(json.dumps(receipt, indent=2))
    except (UsageError, trust.TrustConfigError) as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 2
    except Exception as exc:  # noqa: BLE001 - any surprise is exit 2
        print("error: unexpected %s: %s" % (type(exc).__name__, exc),
              file=sys.stderr)
        return 2
    return status


if __name__ == "__main__":
    sys.exit(main())
