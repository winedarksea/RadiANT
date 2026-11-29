#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The published development keys: GENERATED, public keys only.

    python tools/ant_provenance_devkeys.py            rewrite the table
    python tools/ant_provenance_devkeys.py --check    exit 1 if it is stale

docs/radiant-security.md 12.1.3 rule 6: competition mode refuses every chain
in which any key equals a key whose PRIVATE part this repository publishes,
and the verifier keeps one table of them. This module is that table. It is
built from every module in GENERATORS, each of which exposes
`published_public_keys()` -> {compressed public key: name}. It holds public
keys only, so the verifier (tools/ant_provenance_trust.py) imports it and
never imports a module that holds private keys.

A NEW MODULE THAT PUBLISHES P-256 PRIVATE KEYS (a fixture, an example or a
vector generator, a test with private-key vectors) MUST BE ADDED TO
GENERATORS and expose `published_public_keys()`, then this file
regenerated. tools/test_ant_provenance_trust.py sweeps tools/ for modules
that define private-key constants and fails on one that is not registered,
and CI runs `--check`.
"""

from __future__ import annotations

import argparse
import importlib
import os
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

GENERATORS = ("ant_provenance_fixtures", "gen_provenance_examples",
              "gen_provenance_vectors", "gen_provenance_set2",
              "test_radiant_p256")

# BEGIN GENERATED TABLE
DEVELOPMENT_KEYS_HEX = {
    "0206e266ce591355a7f55f5ebebed9ea0947309837c7f7c200c234d846cf2a4447":
        'gen_provenance_examples: example device-ephemeral',
    "02150d45f65a19a0aed4b67bcf36d1bcfc9ab078f28ab6ca0fcd08cf9b9d5652ce":
        'gen_provenance_examples: example root',
    "021852d60ed10593c780c792845e6ff40af10d8453f0180065ed625a9c81f2cc7b":
        'ant_provenance_fixtures: test device 5',
    "021a1fccc41cb1a372cdad22fb7c65058bebde602e31bd081753ae6b2031238a54":
        'ant_provenance_fixtures: test device 6',
    "0224277c33f450462dcb3d4801d57b9ced05188f16c28eda873258048cd1607e0d":
        'test_radiant_p256: cavp cdh 3 dIUT',
    "022c27d2411c0549e4b7174cda838af5c947718c757d723cf2b8bbdf74d37be6af":
        'ant_provenance_fixtures: test batch B2',
    "024b4d5e716ee75fdb4f025a9c3cb82868aa4e358a3f4b715e4f35108eb4bab956":
        'ant_provenance_fixtures: demo root',
    "025ecbe4d1a6330a44c8f7ef951d4bf165e6c6b721efada985fb41661bc6e7fd6c":
        'test_radiant_p256: wycheproof ecdh 315',
    "0261b2f96cc518ab167b78ef61f0d0c3b0e5246ec01947d15267ab875d5a41e5d8":
        'gen_provenance_vectors: vector verifier-ephemeral-0',
    "0268fd2d68f977eb9535728608e856651e7180a8f024019d5d405d6eb5f3b948a1":
        'test_radiant_p256: wycheproof ecdh 349',
    "0274618cbaaf69ff590f5fb58551ce4a948b5c7251d40e595a18b1ba6bbee6ada5":
        'test_radiant_p256: wycheproof ecdh 4',
    "0277099e779704fbceda14be61bac3b0d43e2f89aada9dcd54a15263d328131f85":
        'gen_provenance_examples: example verifier-ephemeral',
    "027fc63d769a068320bc6cb5f2303ff55b55d3aaf0abfd89b627fa3da5c393a875":
        'ant_provenance_fixtures: test batch B3',
    "02819abad54707440fcf91608ea1e06307305c319fa763e00ce52ade980b872df1":
        'ant_provenance_fixtures: demo batch',
    "02843ff9ed9c2fe5f3a539e1de6aaea7862f04b3cd482dd00500e693ef97304355":
        'gen_provenance_vectors: vector treadmill-device',
    "0285b4c39594ca687d6fd10385e4e549d18738e3e24163be32c816ca0914777957":
        'ant_provenance_fixtures: test root A',
    "02901f6734607b386946ad8827bfbced48cfbe57dbd9f2c85c03f5002081e1e193":
        'gen_provenance_vectors: vector verifier-ephemeral-1',
    "029a24482ee68c21dc83f3e4999e814562fde21e096f1c26f42d31f0ee0bdecd21":
        'ant_provenance_fixtures: test device 3',
    "029aed02730f4b6925bf2c817cc2fe4240b4bf7fff2494ffff2ca644acdc662135":
        'ant_provenance_fixtures: test device 2',
    "02a25305a57a1a89dc52b421c3c5cc814f35db84e0cba5ff00a69275077ff3f2e9":
        'gen_provenance_examples: example device',
    "02a8c5fdce8b62c5ada598f141adb3b26cf254c280b2857a63d2ad783a73115f6b":
        'test_radiant_p256: cavp cdh 4 dIUT',
    "02b7c268d7623a85eea6fe62b78b075a2104189623b4cf5e88f78f9ee2071b7ab6":
        'ant_provenance_fixtures: demo device 1',
    "02cbb62eb41f34766a82ebee8580ea9f86a676c6929d4a8bfe6cad337b68dc9889":
        'gen_provenance_vectors: vector root',
    "02d7797b212e3c453032db656cbe48fdf961cf9a4ffd8dc2e1c97a76c7dc37938d":
        'gen_provenance_vectors: vector device',
    "02d9f2b79c172845bfdb560bbb01447ca5ecc0470a09513b6126902c6b4f8d1051":
        'test_radiant_p256: cavp cdh 2 dIUT',
    "02e53599178707f47847e05c32ac483585c51adf06041aad8359891159cc504de1":
        'gen_provenance_examples: example rollover-successor',
    "02ec8f0b1856f51113988469d14e9f8c09795b83812024785c92faf6d9c35acd5b":
        'test_radiant_p256: wycheproof ecdh 351',
    "030468ae7706221e5990f7484d34fbec5a99050179a6c11817bbed4aed962998ff":
        'test_radiant_p256: wycheproof ecdh 228',
    "03119f2f047902782ab0c9e27a54aff5eb9b964829ca99c06b02ddba95b0a3f6d0":
        'test_radiant_p256: cavp cdh 1 dIUT',
    "03161441c1ee85e0cdb9ffc3ebf29fde518898fd2709b36e31e2e034f1f803b90d":
        'test_radiant_p256: wycheproof ecdh 350',
    "031c007ceecf215608677a287f8e70ba6ed5c0465844bd88c9e35171312f3468a6":
        'test_radiant_p256: wycheproof ecdh 330',
    "033682a87cf9811eccdfad1ba4a9c79c2e7b6dba1d676c57c1696ce6dfa45f711f":
        'ant_provenance_fixtures: test batch B1',
    "0347f67de35e5cb432b057e8a0d0ff622eb698b34bc9ffe52351193663cc6e7274":
        'test_radiant_p256: wycheproof ecdh 332',
    "0356f0bd99341af2258962c5338d2930f6cc26ed43d4566711e26ebe2cd0c6effc":
        'gen_provenance_examples: example batch',
    "03603e209896e1657d46880d82ba3d1de92799655622bc3d7164ab1f9956f92494":
        'test_radiant_p256: wycheproof ecdh 352',
    "0360fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb6":
        'test_radiant_p256: rfc6979 x',
    "037334f70e7a13f7bccb5e021f6d355787c5cf2e004d488a0780165fea53e2999b":
        'gen_provenance_vectors: vector device-ephemeral-0',
    "038d69c9863dc75633816e7255a072ed373ae3a554916001a77fcfe380f8ed211e":
        'gen_provenance_vectors: vector device-ephemeral-1',
    "0390ccbd26d4f5cea434b96395365691f8dc1a5399386e2404caedf252ac4c596c":
        'gen_provenance_examples: example treadmill-device',
    "0399b9c4a7f20b51bba53748437e98f3091943c6927fdd84216ba540a78eeee5aa":
        'ant_provenance_fixtures: test device 1',
    "03a586dc4a092a20b8b60aadca8b0eec2e67ed84768bdc4b848a0c55e6e35cf41e":
        'ant_provenance_fixtures: test device 4',
    "03a8cb50783207e551085667a3272ea699286134f82dbce0fe8f7e9d44a7cee933":
        'ant_provenance_fixtures: test root S',
    "03b59cc7671dd6a6b836e2cd9396ef5618b2ff3e8192dd7c9d36c27cb56ff91661":
        'test_radiant_p256: wycheproof ecdh 1',
    "03dfb99c85d4889b89c5f3837e4a4c5e4e372328e24547e50d12deca7c6e53b4ad":
        'gen_provenance_vectors: vector batch',
    "03ead218590119e8876b29146ff89ca61770c4edbbf97d38ce385ed281d8a6b230":
        'test_radiant_p256: cavp cdh 0 dIUT',
}
# END GENERATED TABLE


def build() -> dict:
    """{compressed key hex: name} from every registered generator."""
    out = {}
    for module in GENERATORS:
        for key, name in importlib.import_module(
                module).published_public_keys().items():
            out.setdefault(bytes(key).hex(), "%s: %s" % (module, name))
    return dict(sorted(out.items()))


def render(table: dict) -> str:
    lines = ["DEVELOPMENT_KEYS_HEX = {"]
    for key, name in table.items():
        lines.append("    \"%s\":" % key)
        lines.append("        %r," % name)
    lines.append("}")
    return "\n".join(lines)


def _source() -> str:
    return Path(__file__).read_bytes().decode("utf-8").replace("\r\n", "\n")


def regenerated() -> str:
    text = _source()
    head, rest = text.split("# BEGIN GENERATED TABLE\n", 1)
    _old, tail = rest.split("# END GENERATED TABLE\n", 1)
    return (head + "# BEGIN GENERATED TABLE\n" + render(build()) + "\n"
            + "# END GENERATED TABLE\n" + tail)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args(argv)
    new = regenerated()
    if args.check:
        if new != _source():
            print("stale: tools/ant_provenance_devkeys.py (run python "
                  "tools/ant_provenance_devkeys.py)")
            return 1
        return 0
    Path(__file__).write_bytes(new.encode("utf-8"))
    print("wrote tools/ant_provenance_devkeys.py (%d keys)" % len(build()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
