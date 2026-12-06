#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The published development keys: GENERATED, public keys only.

    python tools/ant_provenance_devkeys.py            rewrite the table
    python tools/ant_provenance_devkeys.py --check    exit 1 if it is stale

docs/radiant-provenance-spec.md 12.1.3 rule 6: competition mode refuses every chain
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

GENERATORS = ("ant_provenance_fixtures", "ant_provenance_session",
              "gen_provenance_examples", "gen_provenance_vectors",
              "gen_provenance_set2",
              "test_radiant_p256")

# BEGIN GENERATED TABLE
DEVELOPMENT_KEYS_HEX = {
    "0206e266ce591355a7f55f5ebebed9ea0947309837c7f7c200c234d846cf2a4447":
        'gen_provenance_examples: example device-ephemeral',
    "020c020bfd41ed5c4ccdd27988633ccc1f763fdbb5379002257190206c411afd7a":
        'ant_provenance_session: session device-ephemeral-1',
    "020cbe41fd44ab8877ec44cdc18a368073fd9d01b36a59d1cbd230a54098afa214":
        'ant_provenance_session: session device-ephemeral-13',
    "02150d45f65a19a0aed4b67bcf36d1bcfc9ab078f28ab6ca0fcd08cf9b9d5652ce":
        'gen_provenance_examples: example root',
    "021852d60ed10593c780c792845e6ff40af10d8453f0180065ed625a9c81f2cc7b":
        'ant_provenance_fixtures: test device 5',
    "021a1fccc41cb1a372cdad22fb7c65058bebde602e31bd081753ae6b2031238a54":
        'ant_provenance_fixtures: test device 6',
    "0220b0a66836e91a9216de807669b569fca69f0cc20957736c44ce7d07fc581721":
        'ant_provenance_session: session verifier-13',
    "0224277c33f450462dcb3d4801d57b9ced05188f16c28eda873258048cd1607e0d":
        'test_radiant_p256: cavp cdh 3 dIUT',
    "022c27d2411c0549e4b7174cda838af5c947718c757d723cf2b8bbdf74d37be6af":
        'ant_provenance_fixtures: test batch B2',
    "022f6d2a583e62645d4b592a63d628cfa8ad100f0e4b0de10e6bfacca20f2af28e":
        'ant_provenance_session: session verifier-11',
    "024b4d5e716ee75fdb4f025a9c3cb82868aa4e358a3f4b715e4f35108eb4bab956":
        'ant_provenance_fixtures: demo root',
    "024ba55d00a1579ab7fecbbe14169bc68806d24942b1c3ab21dedc9e7274f36500":
        'ant_provenance_session: session verifier-4',
    "0257972de24c8ba0c42d89f8fde9b3aa746cf098a582fc4c97da70d7f58c77d287":
        'ant_provenance_session: session verifier-15',
    "0258b0efe9598617b1f7867668d505a83e5fa95d7a940d7ece02c9010487efc9f3":
        'ant_provenance_session: session device-ephemeral-3',
    "025b6bd2f1c4b9d95574b0985e5f1cb5d0a92178094d006cbebed03981f494efde":
        'ant_provenance_session: session verifier-10',
    "025e508fb3f0f028ced75a85f6bb2ac8aa329e5b3be21264b4420ad467274f299a":
        'ant_provenance_session: session device-ephemeral-9',
    "025ecbe4d1a6330a44c8f7ef951d4bf165e6c6b721efada985fb41661bc6e7fd6c":
        'test_radiant_p256: wycheproof ecdh 315',
    "0261b2f96cc518ab167b78ef61f0d0c3b0e5246ec01947d15267ab875d5a41e5d8":
        'gen_provenance_vectors: vector verifier-ephemeral-0',
    "0268fd2d68f977eb9535728608e856651e7180a8f024019d5d405d6eb5f3b948a1":
        'test_radiant_p256: wycheproof ecdh 349',
    "026c48308923ca2f958d7200faaef49079c82334457c6876d50e65eb64e63fd1c8":
        'ant_provenance_session: session device-ephemeral-15',
    "02701c1f6db97e47140b3915d7baf29ce28d9720c847b064b926a6da2821f475b7":
        'ant_provenance_session: session verifier-8',
    "0274618cbaaf69ff590f5fb58551ce4a948b5c7251d40e595a18b1ba6bbee6ada5":
        'test_radiant_p256: wycheproof ecdh 4',
    "0277099e779704fbceda14be61bac3b0d43e2f89aada9dcd54a15263d328131f85":
        'gen_provenance_examples: example verifier-ephemeral',
    "027b84896e314ca9ec70b3ed90631ac7c0a463e004e89f7160cdb1da413094d6ff":
        'ant_provenance_session: session verifier-5',
    "027f0adc546cc307cbecfc5073bbc6df431973a037bb27ae0288470e659e7acf6b":
        'ant_provenance_session: session device-ephemeral-0',
    "027fc63d769a068320bc6cb5f2303ff55b55d3aaf0abfd89b627fa3da5c393a875":
        'ant_provenance_fixtures: test batch B3',
    "02819abad54707440fcf91608ea1e06307305c319fa763e00ce52ade980b872df1":
        'ant_provenance_fixtures: demo batch',
    "02843ff9ed9c2fe5f3a539e1de6aaea7862f04b3cd482dd00500e693ef97304355":
        'gen_provenance_vectors: vector treadmill-device',
    "0285b4c39594ca687d6fd10385e4e549d18738e3e24163be32c816ca0914777957":
        'ant_provenance_fixtures: test root A',
    "028a2639b7028fa2e912a1f99dbcdd6b938a8e3f69ddb7a2a18d3420b5fd8a1562":
        'ant_provenance_session: session verifier-0',
    "02901f6734607b386946ad8827bfbced48cfbe57dbd9f2c85c03f5002081e1e193":
        'gen_provenance_vectors: vector verifier-ephemeral-1',
    "029a24482ee68c21dc83f3e4999e814562fde21e096f1c26f42d31f0ee0bdecd21":
        'ant_provenance_fixtures: test device 3',
    "029a30a68c37782c6104332b9da4518aa1008fc0a1adadc308e071cb8fdc7e8540":
        'ant_provenance_session: session device-ephemeral-2',
    "029aed02730f4b6925bf2c817cc2fe4240b4bf7fff2494ffff2ca644acdc662135":
        'ant_provenance_fixtures: test device 2',
    "029dd648f53f9d129a78808e420737245b6c6841ddaf6fc0bd1f89ad9bcaa7e464":
        'ant_provenance_session: session device-ephemeral-11',
    "02a25305a57a1a89dc52b421c3c5cc814f35db84e0cba5ff00a69275077ff3f2e9":
        'gen_provenance_examples: example device',
    "02a8c5fdce8b62c5ada598f141adb3b26cf254c280b2857a63d2ad783a73115f6b":
        'test_radiant_p256: cavp cdh 4 dIUT',
    "02af2fcd8b56bd5d9418612bccf14637629d6bab4b3877be7a05a0e2658e0319de":
        'ant_provenance_session: session device-ephemeral-12',
    "02b7c268d7623a85eea6fe62b78b075a2104189623b4cf5e88f78f9ee2071b7ab6":
        'ant_provenance_fixtures: demo device 1',
    "02c271208e4d514669917956e5c700a076b6ac3dbdc2a30d81a0f7cc0cca056381":
        'ant_provenance_session: session device-ephemeral-8',
    "02c445aa4d74ae9394a45fee65e3c815631ce23fdbfae2971f86616148ec348525":
        'ant_provenance_session: session verifier-14',
    "02cbb62eb41f34766a82ebee8580ea9f86a676c6929d4a8bfe6cad337b68dc9889":
        'gen_provenance_vectors: vector root',
    "02d7797b212e3c453032db656cbe48fdf961cf9a4ffd8dc2e1c97a76c7dc37938d":
        'gen_provenance_vectors: vector device',
    "02d9f2b79c172845bfdb560bbb01447ca5ecc0470a09513b6126902c6b4f8d1051":
        'test_radiant_p256: cavp cdh 2 dIUT',
    "02e352dc71201304429102f41a127375a3e4dd39196b1efa7a4372774815474dad":
        'ant_provenance_session: session verifier-9',
    "02e53599178707f47847e05c32ac483585c51adf06041aad8359891159cc504de1":
        'gen_provenance_examples: example rollover-successor',
    "02ec723a893fc1e7ff83d9a346ae75253fecf17aece9716c1b1a7e8619bf0bd2f8":
        'ant_provenance_session: session verifier-12',
    "02ec8f0b1856f51113988469d14e9f8c09795b83812024785c92faf6d9c35acd5b":
        'test_radiant_p256: wycheproof ecdh 351',
    "030468ae7706221e5990f7484d34fbec5a99050179a6c11817bbed4aed962998ff":
        'test_radiant_p256: wycheproof ecdh 228',
    "030627dc28201d19a32cac2c447f3918794a3558ac97ec2d52924e1966d32de293":
        'ant_provenance_session: session device-ephemeral-5',
    "03119f2f047902782ab0c9e27a54aff5eb9b964829ca99c06b02ddba95b0a3f6d0":
        'test_radiant_p256: cavp cdh 1 dIUT',
    "03161441c1ee85e0cdb9ffc3ebf29fde518898fd2709b36e31e2e034f1f803b90d":
        'test_radiant_p256: wycheproof ecdh 350',
    "031c007ceecf215608677a287f8e70ba6ed5c0465844bd88c9e35171312f3468a6":
        'test_radiant_p256: wycheproof ecdh 330',
    "031f11e7b24015c9ed389b1235af568544a1e639f1d3abd958bc4e044c88dfc7fa":
        'ant_provenance_session: session verifier-6',
    "03278791d661ac51101664f1408846bab2e11d66eef2871f21687ee3db027c3a3e":
        'ant_provenance_session: session device-ephemeral-10',
    "033682a87cf9811eccdfad1ba4a9c79c2e7b6dba1d676c57c1696ce6dfa45f711f":
        'ant_provenance_fixtures: test batch B1',
    "0347061d68b312568127fed35362002c67668f7ee2c6683808f3bc2819693c0390":
        'ant_provenance_session: session device-ephemeral-4',
    "0347f67de35e5cb432b057e8a0d0ff622eb698b34bc9ffe52351193663cc6e7274":
        'test_radiant_p256: wycheproof ecdh 332',
    "0356f0bd99341af2258962c5338d2930f6cc26ed43d4566711e26ebe2cd0c6effc":
        'gen_provenance_examples: example batch',
    "03583968aac78b22034f51530f5840aeabf4b1a759026327b44960bb701ffc96cc":
        'ant_provenance_session: session device-ephemeral-14',
    "03603e209896e1657d46880d82ba3d1de92799655622bc3d7164ab1f9956f92494":
        'test_radiant_p256: wycheproof ecdh 352',
    "036087d2cbec3e7f7bdf7be7b5c6426248598cfb2e1234ee2ccc5194619aa39ca6":
        'ant_provenance_session: session verifier-1',
    "0360fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb6":
        'test_radiant_p256: rfc6979 x',
    "036c620171e417d030ac09b1cb4687e470341040bed31f8d7682df4d456b80164a":
        'ant_provenance_session: session verifier-3',
    "037334f70e7a13f7bccb5e021f6d355787c5cf2e004d488a0780165fea53e2999b":
        'gen_provenance_vectors: vector device-ephemeral-0',
    "0377a19687f8aa7a1bb61aa3689ca7b262ccf7cd5a2db3550472c08e8634def5f1":
        'ant_provenance_session: session verifier-7',
    "037c379c5cae7d435f5180bcff4db21dd62a29be1b221bf0524488e1d2efc627db":
        'ant_provenance_session: session device-ephemeral-7',
    "03867ebe47a1f9d89b764d098577e56782c680a003b1a84f53326e6cb4ac1d786a":
        'ant_provenance_session: session verifier-2',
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
    "03fec0abcb814022507aafb7a4bc831447261c46f34e37af0cb6fee0a01a52b9c1":
        'ant_provenance_session: session device-ephemeral-6',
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
