#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate tools/vectors/provenance/examples.md from tools/ant_provenance.py.

    python tools/gen_provenance_examples.py            write the file
    python tools/gen_provenance_examples.py --check    exit 1 if it is stale

Every byte in the output comes from the codec and fixed development keys, and
every signature is RFC 6979 deterministic, so the file is reproducible
byte for byte. `--check` regenerates and compares (line endings normalised,
so a CRLF checkout does not report false drift).

The worked examples of docs/radiant-provenance-spec.md section 12. The prose is
normative; an example that disagrees with it is a bug here. A value that is
provisional (ADR 0026, section 12.5) and decides an example's content is
printed with the example as an explicit input.
"""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import radiant_p256 as p256  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUTPUT = os.path.join(REPO, "tools", "vectors", "provenance", "examples.md")


def example_key(name: str) -> int:
    """A fixed development scalar. NOT the RadiANT demo root, and never a key
    anything trusts: the examples' private keys are printed below."""
    digest = p256.sha256(b"RadiANT pv1 example key: " + name.encode("ascii"))
    return int.from_bytes(digest, "big") % (p256.N - 1) + 1


# Every key whose private scalar examples.md prints. The verifier refuses all
# of them in competition mode (ant_provenance_trust.DEVELOPMENT_KEYS; this
# module is registered in its KEY_PUBLISHING_GENERATORS).
EXAMPLE_KEY_NAMES = ("root", "batch", "device", "verifier-ephemeral",
                     "device-ephemeral", "rollover-successor",
                     "treadmill-device")


def published_public_keys() -> dict:
    """{compressed public key: name} for every key this generator
    publishes."""
    return {pv.compressed_of(example_key(n)): "example " + n
            for n in EXAMPLE_KEY_NAMES}


def hx(data: bytes) -> str:
    return data.hex()


class Doc:
    def __init__(self):
        self.lines = []

    def __call__(self, text: str = ""):
        self.lines.append(text)

    def hexblock(self, label: str, data: bytes, width: int = 32):
        self("%s (%d bytes):" % (label, len(data)))
        self()
        self("```")
        for i in range(0, len(data), width):
            self(hx(data[i:i + width]))
        if not data:
            self("(empty)")
        self("```")
        self()

    def frames(self, label: str, frames):
        self("%s (%d frames, 8 bytes each):" % (label, len(frames)))
        self()
        self("```")
        for i, frame in enumerate(frames):
            self("%2d  %s" % (i, " ".join("%02x" % b for b in frame)))
        self("```")
        self()

    def inputs(self, rows):
        self("| Input | Value |")
        self("|---|---|")
        for name, value in rows:
            self("| %s | %s |" % (name, value))
        self()

    def text(self) -> str:
        return "\n".join(self.lines).rstrip("\n") + "\n"


def power_settings(epoch=1, first_affected_tick=0, dev_norm=3):
    return pv.SettingsRecord(
        reported_kind=0, left_gain=pv.GAIN_UNITY,
        right_gain=pv.GAIN_UNAVAILABLE, crank_length=pv.CRANK_UNAVAILABLE,
        field_status=(pv.STATUS_FACTORY, pv.STATUS_UNAVAILABLE,
                      pv.STATUS_UNAVAILABLE, 0),
        auto_zero_supported=1, auto_zero_on=1, cal_method=2, cal_over_air=0,
        cal_age=0x8001, dev_norm=dev_norm, dev_norm_threshold=8,
        epoch_ref_dev_norm=2, epoch=epoch,
        first_affected_tick=first_affected_tick, cls=pv.CLASS_TRAINER)


def treadmill_settings():
    return pv.SettingsRecord(
        reported_kind=0, left_gain=pv.GAIN_UNITY,
        right_gain=pv.GAIN_UNAVAILABLE, crank_length=pv.CRANK_UNAVAILABLE,
        field_status=(pv.STATUS_FACTORY, pv.STATUS_UNAVAILABLE,
                      pv.STATUS_UNAVAILABLE, 0),
        auto_zero_supported=0, auto_zero_on=0, cal_method=1, cal_over_air=0,
        cal_age=pv.CAL_AGE_UNAVAILABLE, dev_norm=pv.DEV_NORM_UNAVAILABLE,
        dev_norm_threshold=0, epoch_ref_dev_norm=pv.DEV_NORM_UNAVAILABLE,
        epoch=0, first_affected_tick=0, cls=pv.CLASS_TREADMILL)


FIRMWARE = pv.FirmwareId(1, 4, 0, 1, 0x26112801)
SERVING = pv.ChannelId(0x1234, 0x0B, 0x05)
SIBLING = pv.ChannelId(0x1234, 0x11, 0x05)


def manifest(tick, accumulator, counter, vouch=0, settings=None, boot=7):
    return pv.Manifest(cls=pv.CLASS_TRAINER, vouch=vouch, source=1,
                       upstream=0, boot_counter=boot,
                       statement_counter=counter, firmware=FIRMWARE,
                       tick=tick, accumulator=accumulator, sibling=SIBLING,
                       settings=settings or power_settings())


def build() -> str:
    d = Doc()
    d("# Provenance worked examples (generated)")
    d()
    d("<!-- Generated by tools/gen_provenance_examples.py from "
      "tools/ant_provenance.py. Do not edit; regenerate. -->")
    d()
    d("**FROZEN with vector set 1 (package 4a-model): a change to any byte "
      "needs the owner; `tools/vectors/provenance/set1/FROZEN` holds this "
      "file's SHA-256.** Generated "
      "from `docs/radiant-security.md` section 12 by the codec in "
      "`tools/ant_provenance.py`; the prose is normative and an example that "
      "disagrees with it is a bug. All integers in objects, MAC inputs and "
      "carriage frames are little-endian (ruling R3); keys and signatures are big-endian SEC 1. Signatures are "
      "RFC 6979 deterministic. Hex is lower case.")
    d()
    d("Every private key below is a **development example key** derived as "
      "`SHA-256(\"RadiANT pv1 example key: \" || name) mod (n - 1) + 1`. "
      "None is the RadiANT demo root and nothing trusts any of them.")
    d()

    # ── Keys and labels ────────────────────────────────────────────────────
    keys = {name: example_key(name) for name in EXAMPLE_KEY_NAMES}
    d("## 1. Example keys")
    d()
    d("| Key | Private scalar | Compressed public key | key_id |")
    d("|---|---|---|---|")
    for name, scalar in keys.items():
        pub = pv.compressed_of(scalar)
        d("| %s | `%064x` | `%s` | `%s` |" % (name, scalar, hx(pub),
                                             hx(pv.key_id(pub))))
    d()

    d("## 2. Domain labels (12.1.2)")
    d()
    d("| Name | 32 bytes |")
    d("|---|---|")
    for name, value in pv.LABELS.items():
        d("| `%s` | `%s` |" % (name, hx(value)))
    d()

    # ── Certificate chain ─────────────────────────────────────────────────
    root_pub = pv.compressed_of(keys["root"])
    batch = pv.Certificate(
        assurance=0, issuer_key_id=pv.key_id(root_pub), manufacturer_id=255,
        model=0, hw_revision=0, profiles=0b011, serial=1, issue_date=9828,
        equipment_type=0, public_key=pv.compressed_of(keys["batch"]),
        batch=True).signed_by(keys["root"])
    cert = pv.Certificate(
        assurance=0, issuer_key_id=pv.key_id(batch.public_key),
        manufacturer_id=255, model=0x0102, hw_revision=3, profiles=0b011,
        serial=0x00C0FFEE, issue_date=9828, equipment_type=pv.CLASS_TRAINER,
        public_key=pv.compressed_of(keys["device"])).signed_by(keys["batch"])
    assert batch.verify(root_pub) and cert.verify(batch.public_key)
    assert pv.Certificate.decode(cert.encode()) == cert
    assert pv.Certificate.decode(batch.encode(), batch=True) == batch
    chash = pv.cert_hash(cert.encode())

    d("## 3. Certificate chain (12.1.3)")
    d()
    d("Root (development manufacturer id 255) signs the batch under "
      "`label_batch`; the batch key signs the device certificate under "
      "`label_cert`. Batch: assurance maximum 0, any model (0), any equipment "
      "type (0), profiles `0x0B` and `0x11`. Device: trainer, model 0x0102, "
      "serial 0x00C0FFEE, issued day 9828 (2026-11-28).")
    d()
    d.hexblock("Batch certificate, signed bytes", batch.tbs())
    d.hexblock("Batch certificate", batch.encode())
    d.hexblock("batch_hash", pv.batch_hash(batch.encode()))
    d.hexblock("Device certificate, signed bytes", cert.tbs())
    d.hexblock("Device certificate", cert.encode())
    d.hexblock("cert_hash = SHA-256(label_cert || cert[0..55])", chash)
    d.hexblock("key_fingerprint (device)", pv.key_fingerprint(cert.public_key))
    d.hexblock("key_id (device)", pv.key_id(cert.public_key))

    # ── Manifests ─────────────────────────────────────────────────────────
    d("## 4. Manifests and settings records (12.1.5)")
    d()
    d("Serving channel `%s` (Bicycle Power, device 0x1234, transmission type "
      "5); sibling `%s` (FE-C, same device)."
      % (hx(SERVING.encode()), hx(SIBLING.encode())))
    d()
    m_plain = manifest(tick=1000, accumulator=123456, counter=1)
    assert pv.Manifest.decode(m_plain.encode()) == m_plain
    d("Power class, trainer, measured source (1), vouch 0, boot 7, statement "
      "counter 1 (the first signed object since boot, R41), tick 1000, 123,456 J, epoch 1 from tick 0; left gain unity, "
      "right gain and crank length unavailable; auto-zero supported and on, "
      "last calibration spindown one boot ago; `dev_norm` 3, threshold 8, "
      "epoch reference 2.")
    d()
    d.hexblock("Settings record", m_plain.settings.encode())
    d.hexblock("Manifest", m_plain.encode())
    m_tread = pv.Manifest(cls=pv.CLASS_TREADMILL, vouch=0, source=9,
                          upstream=0, boot_counter=7, statement_counter=1,
                          firmware=FIRMWARE, tick=1000, accumulator=250000,
                          sibling=pv.NO_SIBLING, settings=treadmill_settings())
    assert pv.Manifest.decode(m_tread.encode()) == m_tread
    d("Time and distance class (treadmill), belt measured (9), no sibling, "
      "2,500 m (250,000 cm), calibration age unavailable, `dev_norm` "
      "unavailable.")
    d()
    d.hexblock("Treadmill manifest", m_tread.encode())

    # ── Plain statements ──────────────────────────────────────────────────
    nonce = p256.sha256(b"example GET_STATEMENT nonce")[:16]
    d("## 5. Plain statements (12.1.6)")
    d()
    d.hexblock("GET_STATEMENT nonce (example input)", nonce)
    d("Each negative example in this file (here, in section 6 and in section "
      "9) is an **alternative** to its positive object, not a second object "
      "from the same boot: it carries the same statement counter, and a "
      "verifier holding both from one device key and boot rejects both as a "
      "device fault (12.1.5).")
    d()
    plain_objects = {}
    for title, vouch in (("Positive (vouch 0, `label_stmt`)", 0),
                         ("Negative (vouch bit 0, simulated source, "
                          "`label_stmt_neg`)", 0x01)):
        m = manifest(tick=1000, accumulator=123456, counter=1, vouch=vouch)
        tbs = pv.tbs_plain(chash, SERVING, nonce, m)
        stmt = pv.PlainStatement(m, pv.sign(keys["device"], tbs))
        assert pv.verify(cert.public_key, tbs, stmt.signature)
        assert pv.PlainStatement.decode(stmt.encode()) == stmt
        plain_objects[vouch] = stmt
        d("### %s" % title)
        d()
        d.hexblock("TBS_plain", tbs)
        d.hexblock("statement_hash", pv.statement_hash(tbs))
        d.hexblock("Object (manifest || signature)", stmt.encode())

    tcert = pv.Certificate(
        assurance=0, issuer_key_id=pv.key_id(batch.public_key),
        manufacturer_id=255, model=0x0201, hw_revision=1, profiles=0b010,
        serial=0x00BE1700, issue_date=9828, equipment_type=pv.CLASS_TREADMILL,
        public_key=pv.compressed_of(keys["treadmill-device"])).signed_by(
            keys["batch"])
    assert tcert.verify(batch.public_key)
    t_serving = pv.ChannelId(0x0777, 0x11, 0x05)
    t_tbs = pv.tbs_plain(pv.cert_hash(tcert.encode()), t_serving, nonce,
                         m_tread)
    t_stmt = pv.PlainStatement(m_tread, pv.sign(keys["treadmill-device"],
                                                t_tbs))
    assert pv.verify(tcert.public_key, t_tbs, t_stmt.signature)
    assert pv.PlainStatement.decode(t_stmt.encode()) == t_stmt
    d("### Treadmill (time and distance class), positive")
    d()
    d("A separate device certificate (equipment type 3, FE-C only, serial "
      "0x00BE1700, key `treadmill-device`) under the same batch; serving "
      "channel `%s` (FE-C, device 0x0777)." % hx(t_serving.encode()))
    d()
    d.hexblock("Treadmill device certificate", tcert.encode())
    d.hexblock("TBS_plain", t_tbs)
    d.hexblock("Object (manifest || signature)", t_stmt.encode())

    # ── Session open ──────────────────────────────────────────────────────
    d("## 6. Session open (12.1.6, 12.1.7)")
    d()
    verifier_xy = pv.raw_of(keys["verifier-ephemeral"])
    eph_pub = pv.compressed_of(keys["device-ephemeral"])
    ctx_channel = pv.Channel(SERVING.devnum, SERVING.devtype, SERVING.txtype)
    ctx_nonce = p256.sha256(b"example context nonce")[:16]
    ctx_args = (ctx_channel, "entrant-1", ctx_nonce, "race-2026-11-29",
                1795000000000)
    ctx_preimage = pv.context_preimage(*ctx_args)
    ctx = pv.context_hash(*ctx_args)
    assert ctx == p256.sha256(ctx_preimage)[:15]
    requested, floor_t_code, budget = 3, 0, 0.5625
    granted = max(requested, floor_t_code)
    assert 1 / 2 ** (granted + 1) <= budget
    d("The granted T depends on provisional values (12.1.10 admission, "
      "12.3.12); they are inputs to this example, not defaults it implies:")
    d()
    d.inputs([("serving carriage", "`0x0B`"),
              ("requested T", "code 3 (16 s)"),
              ("floor T (provisional)", "2 s, code 0"),
              ("checkpoint budget (provisional)", "0.5625 pages/s"),
              ("other open sessions", "none"),
              ("granted T", "code %d (%d s)" % (granted,
                                                 pv.T_CODE_SECONDS[granted])),
              ("slot", "0")])
    d("The context hash is the 12.4.5 reference: SHA-256 over the RFC 8785 "
      "(JCS) preimage, first 15 bytes (ruling R1: keys sorted at every level, "
      "no whitespace, raw UTF-8, the nonce in lower-case hex). The device "
      "never interprets it. Inputs: the serving channel, entrant "
      "`entrant-1`, race `race-2026-11-29`, server time 1795000000000 ms, "
      "nonce = SHA-256(\"example context nonce\")[0..15].")
    d()
    d("Preimage (%d bytes of UTF-8):" % len(ctx_preimage))
    d()
    d("```")
    d(ctx_preimage.decode("utf-8"))
    d("```")
    d()
    d.hexblock("Verifier ephemeral key, X || Y", verifier_xy)
    d.hexblock("Context hash = SHA-256(preimage)[0..14]", ctx)
    m_open = manifest(tick=1001, accumulator=124000, counter=2)
    tbs_o = pv.tbs_open(chash, SERVING, verifier_xy, ctx, m_open, eph_pub,
                        0, granted)
    opening = pv.OpeningStatement(m_open, eph_pub, 0, granted,
                                  pv.sign(keys["device"], tbs_o))
    assert pv.verify(cert.public_key, tbs_o, opening.signature)
    assert pv.OpeningStatement.decode(opening.encode()) == opening
    open_hash = pv.statement_hash(tbs_o)
    d.hexblock("TBS_open", tbs_o)
    d.hexblock("open_hash = statement_hash(TBS_open)", open_hash)
    d.hexblock("Object (manifest || device_eph_pub || session_byte || "
               "signature)", opening.encode())

    m_open_neg = manifest(tick=1001, accumulator=124000, counter=2, vouch=0x01)
    tbs_on = pv.tbs_open(chash, SERVING, verifier_xy, ctx, m_open_neg,
                         eph_pub, 0, granted)
    sig_on = pv.sign(keys["device"], tbs_on)
    assert pv.verify(cert.public_key, tbs_on, sig_on)
    d("### The same open from a simulated source (vouch bit 0, "
      "`label_stmt_neg`)")
    d()
    d("An alternative to the positive open, never both (12.1.5). Same "
      "inputs; only the manifest's vouch byte differs, so the label "
      "and the signature change. The session keys below are the positive "
      "open's.")
    d()
    d.hexblock("TBS_open (negative)", tbs_on)
    d.hexblock("Object (negative)",
               pv.OpeningStatement(m_open_neg, eph_pub, 0, granted,
                                   sig_on).encode())

    z_dev = pv.ecdh_device(keys["device-ephemeral"], verifier_xy)
    z_ver = pv.ecdh_verifier(keys["verifier-ephemeral"], eph_pub)
    assert z_dev == z_ver
    sk = pv.derive_session_keys(z_dev, open_hash)
    d("### Derived keys")
    d()
    d.hexblock("Z = ECDH x-coordinate", sk.z)
    d.hexblock("PRK = HKDF-Extract(label_kdf, Z)", sk.prk)
    d.hexblock("OKM = HKDF-Expand(PRK, open_hash, 32)", sk.okm)
    d.hexblock("K_d2v = OKM[0..15]", sk.k_d2v)
    d.hexblock("K_v2d = OKM[16..31]", sk.k_v2d)

    # ── Session pages ─────────────────────────────────────────────────────
    d("## 7. Checkpoints and notices (12.1.9, 12.3.7), slot 0, under K_d2v")
    d()
    d("One session in order: the start notice and first checkpoint, a "
      "state change, the answers to the control frames of section 8 "
      "(keepalive 1, set T 2 granted, set T 3 refused, close 4), then three "
      "alternative endings that would replace the close. Each row: the MAC "
      "input, the full 128-bit tag, and the page `0xF5` (the tag's first "
      "four bytes in bytes [4..7]).")
    d()
    # Admission decides both set T answers (12.1.10); its inputs are printed.
    other_code = 1
    load_granted = 1 / 2 ** (2 + 1) + 1 / 2 ** (other_code + 1)
    load_refused = 1 / 2 ** (0 + 1) + 1 / 2 ** (other_code + 1)
    assert load_granted <= budget < load_refused
    d("The set T answers depend on admission (provisional); its inputs:")
    d()
    d.inputs([("checkpoint budget (provisional)", "0.5625 pages/s"),
              ("other open session during both set T requests",
               "slot 1 at T code 1 (4 s, 0.25 pages/s)"),
              ("set T counter 2, code 2", "load 0.125 + 0.25 = 0.375: granted"),
              ("set T counter 3, code 0", "load 0.5 + 0.25 = 0.75 > 0.5625: "
               "refused")])
    first_tick = 1008
    dt_echo = 1009 * 128 + 37
    dt_close = 1060 * 128 + 90
    pages = [
        ("Checkpoint, tick 1008, T code 3 (index 126), 125,800 J, epoch 1",
         pv.CheckpointInput(0, first_tick, 3, 125800, 1)),
        ("Start notice: counter 0, granted T code 3, effective tick 1008",
         pv.TChangeInput(0, first_tick, 3, 0, 0, 0)),
        ("State notice: epoch 2 from tick 1011",
         pv.StateInput(0, 1011, 2)),
        ("T-change notice, granted: counter 2, T code 2, effective tick 1016",
         pv.TChangeInput(0, 1016, 2, 0, 0, 2)),
        ("T-change notice, refused: set T counter 3 (asked code 0), "
         "granted T = current code 2",
         pv.TChangeInput(0, 1020, 2, 1, 0, 3)),
        ("Time echo: keepalive counter 1, device time %d" % dt_echo,
         pv.EchoInput(0, 1, dt_echo)),
        ("Time echo: close counter 4, device time %d" % dt_close,
         pv.EchoInput(0, 4, dt_close)),
        ("Final page: close counter 4, device time %d, 131,072 J, epoch 2"
         % dt_close, pv.FinalInput(0, 4, dt_close, 131072, 2)),
        ("Alternative ending, instead of the close: terminal notice, F_dev "
         "reached (end_reason 1), last tick 1056",
         pv.TChangeInput(0, 1056, 2, 0, pv.END_F_DEV, pv.COUNTER_TERMINAL)),
        ("Alternative ending: terminal notice, idle timeout (end_reason 2)",
         pv.TChangeInput(0, 1056, 2, 0, pv.END_IDLE, pv.COUNTER_TERMINAL)),
        ("Alternative ending: terminal notice, 8 h lifetime (end_reason 3)",
         pv.TChangeInput(0, 1056, 2, 0, pv.END_LIFETIME,
                         pv.COUNTER_TERMINAL)),
    ]
    d("| Message | MAC input | Full tag | Page `0xF5` |")
    d("|---|---|---|---|")
    for title, mac in pages:
        assert pv.decode_mac_input(mac.encode()) == mac
        page = pv.session_page(sk.k_d2v, mac)
        pv.decode_session_page(page)
        d("| %s | `%s` | `%s` | `%s` |" % (title, hx(mac.encode()),
                                           hx(pv.full_tag(sk.k_d2v, mac)),
                                           hx(page)))
    d()

    # ── Session control ───────────────────────────────────────────────────
    d("## 8. Session control (12.1.10, 12.3.3), slot 0, under K_v2d")
    d()
    d("Each row: the control MAC input, its full tag, and the SESSION_CTL "
      "request frame (op 5) with the transfer id shown.")
    d()
    controls = [
        ("Keepalive, counter 1", pv.ControlInput(pv.SUBOP_KEEPALIVE, 0, 0, 1),
         4),
        ("Set T to code 2, counter 2", pv.ControlInput(pv.SUBOP_SET_T, 0, 2, 2),
         5),
        ("Set T to code 0, counter 3 (refused)",
         pv.ControlInput(pv.SUBOP_SET_T, 0, 0, 3), 6),
        ("Close, counter 4", pv.ControlInput(pv.SUBOP_CLOSE, 0, 0, 4), 7),
        ("Release (rule 7: a close frame), counter 5",
         pv.ControlInput(pv.SUBOP_CLOSE, 0, 0, 5), 8),
    ]
    d("| Frame | Transfer id | MAC input | Full tag | Request frame |")
    d("|---|---|---|---|---|")
    for title, ctl, tid in controls:
        payload = pv.SessionCtl.build(sk.k_v2d, ctl).payload()
        (frame,) = pv.split_request(pv.OP_SESSION_CTL, tid, payload)
        assert pv.join_request([frame]) == (pv.OP_SESSION_CTL, tid, payload)
        d("| %s | %d | `%s` | `%s` | `%s` |"
          % (title, tid, hx(ctl.encode()), hx(pv.full_tag(sk.k_v2d, ctl)),
             hx(frame)))
    d()

    # ── Close ─────────────────────────────────────────────────────────────
    d("## 9. Signed close (12.1.11)")
    d()
    d("Accepted at device time %d (tick %d); the manifest is the state at "
      "acceptance (epoch 2 from tick 1011). Vouch since open 0, so "
      "`label_close`." % (dt_close, dt_close >> 7))
    d()
    m_close = manifest(tick=dt_close >> 7, accumulator=131072, counter=3,
                       settings=power_settings(epoch=2,
                                               first_affected_tick=1011))
    tail = pv.CloseTail(0, dt_close, 1, 5, 0, 0)
    tbs_c = pv.tbs_close(chash, SERVING, open_hash, m_close, tail)
    close = pv.CloseStatement(m_close, tail, pv.sign(keys["device"], tbs_c))
    assert pv.verify(cert.public_key, tbs_c, close.signature)
    assert pv.CloseStatement.decode(close.encode()) == close
    d.hexblock("close_tail", tail.encode())
    d.hexblock("TBS_close", tbs_c)
    d.hexblock("statement_hash(TBS_close)", pv.statement_hash(tbs_c))
    d.hexblock("Object (manifest || close_tail || signature)", close.encode())
    tail_neg = pv.CloseTail(0, dt_close, 1, 5, 0, 0x08)
    tbs_cn = pv.tbs_close(chash, SERVING, open_hash, m_close, tail_neg)
    close_neg = pv.CloseStatement(m_close, tail_neg,
                                  pv.sign(keys["device"], tbs_cn))
    assert pv.verify(cert.public_key, tbs_cn, close_neg.signature)
    assert tbs_cn[:32] == pv.LABELS["label_close_neg"]
    d("### Negative close: vouch bit 3 set and cleared since open")
    d()
    d("An alternative to the positive close, never both (12.1.5). Same "
      "acceptance, but a calibration out of range was reported and "
      "recovered during the session: the manifest's vouch is 0 and vouch "
      "since open is 0x08, so `label_close_neg`.")
    d()
    d.hexblock("close_tail", tail_neg.encode())
    d.hexblock("TBS_close", tbs_cn)
    d.hexblock("Object", close_neg.encode())

    # ── Carriage sequences ────────────────────────────────────────────────
    d("## 10. Request and response frame sequences (12.3.2 to 12.3.5)")
    d()
    d("One transfer toggle is shared by object kinds 0, 1 and 3; it is 0 "
      "after boot and flips for each new object, never for a RESEND (ruling "
      "R13). The objects below are the device's first four after boot, in "
      "this order: certificate 0, plain statement 1, opening statement 0, "
      "close 1. Padding is `0x00`.")
    d()
    toggle = pv.TransferToggle()
    t_cert, t_plain, t_open, t_close = (toggle.next_object()
                                        for _ in range(4))
    assert (t_cert, t_plain, t_open, t_close) == (0, 1, 0, 1)

    d("### GET_CERT (the probe), transfer id 1, and the certificate")
    d()
    d.frames("Request", pv.split_request(pv.OP_GET_CERT, 1,
                                         pv.get_cert_payload()))
    cert_frames = pv.split_object(pv.KIND_CERT, t_cert, 0x00, cert.encode())
    assert pv.join_object(cert_frames) == (0, t_cert, 0, cert.encode())
    d.frames("Response (kind 0)", cert_frames)

    d("### GET_STATEMENT, transfer id 2, and the plain statement")
    d()
    d.frames("Request", pv.split_request(pv.OP_GET_STATEMENT, 2,
                                         pv.get_statement_payload(nonce)))
    plain = plain_objects[0]
    st_frames = pv.split_object(pv.KIND_STATEMENT, t_plain, pv.STATEMENT_PLAIN,
                                plain.encode())
    assert pv.join_object(st_frames)[3] == plain.encode()
    d.frames("Response (kind 1, subtype 0)", st_frames)

    d("### Retransmission: RESEND for frames 3 and 7, transfer id 3")
    d()
    resend = pv.Resend(pv.KIND_STATEMENT, t_plain, 0, (1 << 3) | (1 << 7))
    d.frames("Request", pv.split_request(pv.OP_RESEND, 3, resend.payload()))
    d.frames("Re-sent frames, in index order",
             [st_frames[i] for i in resend.frames_of(len(st_frames))])

    d("### OPEN_SESSION, transfer id 9, and the opening statement")
    d()
    open_req = pv.OpenSession(verifier_xy, requested, ctx)
    open_frames = pv.split_request(pv.OP_OPEN_SESSION, 9, open_req.payload())
    op, tid, payload = pv.join_request(open_frames)
    assert pv.OpenSession.decode(payload) == open_req
    assert open_frames[15][3:8] == ctx[10:15]
    d.frames("Request (the last frame carries context-hash bytes 10..14)",
             open_frames)
    open_frames_out = pv.split_object(pv.KIND_STATEMENT, t_open,
                                      pv.STATEMENT_OPEN, opening.encode())
    d.frames("Response (kind 1, subtype 1)", open_frames_out)
    held = pv.Resend(pv.KIND_STATEMENT, t_open, 0, (1 << 0) | (1 << 25),
                     held_open=1)
    assert pv.Resend.decode(held.payload()) == held
    d("RESEND for frames 0 and 25 of slot 0's held opening statement, "
      "transfer id 10: kind 1 with H = 1 (byte [0] bit 3) and the slot bit "
      "naming slot 0 (ruling R43).")
    d()
    d.frames("Request", pv.split_request(pv.OP_RESEND, 10, held.payload()))
    d.frames("Re-sent frames, in index order",
             [open_frames_out[i] for i in held.frames_of(len(open_frames_out))])

    d("### The close object")
    d()
    d.frames("Response (kind 3, subtype 2)",
             pv.split_object(pv.KIND_CLOSE, t_close, pv.STATEMENT_CLOSE,
                             close.encode()))

    d("### Status frames (kind 2)")
    d()
    statuses = [
        ("BUSY, answering OPEN_SESSION transfer id 9",
         pv.StatusFrame(pv.STATUS_BUSY, 0x49, 0)),
        ("NOT_SUPPORTED detail 0 (unknown op 7, transfer id 1)",
         pv.StatusFrame(pv.STATUS_NOT_SUPPORTED, 0x71, 0)),
        ("NOT_SUPPORTED detail 1 (malformed GET_CERT, transfer id 1)",
         pv.StatusFrame(pv.STATUS_NOT_SUPPORTED, 0x11, 1)),
        ("NOT_SUPPORTED detail 2 (RESEND, object not held, transfer id 3)",
         pv.StatusFrame(pv.STATUS_NOT_SUPPORTED, 0x33, 2)),
        ("SLOTS_FULL (OPEN_SESSION, transfer id 9)",
         pv.StatusFrame(pv.STATUS_SLOTS_FULL, 0x49, 0)),
        ("RATE_LIMITED, retry in 9 s (GET_STATEMENT, transfer id 2)",
         pv.StatusFrame(pv.STATUS_RATE_LIMITED, 0x22, 9)),
    ]
    d("| Status | Frame |")
    d("|---|---|")
    for title, status in statuses:
        assert pv.StatusFrame.decode(status.encode()) == status
        d("| %s | `%s` |" % (title, hx(status.encode())))
    d()

    # ── Revocation and rollover ───────────────────────────────────────────
    d("## 11. Revocation list and root rollover (12.1.12)")
    d()
    entries = (
        pv.RevocationEntry(pv.REVOKE_FINGERPRINT, 1795000000,
                           pv.key_fingerprint(cert.public_key)),
        pv.RevocationEntry(pv.REVOKE_CERT_HASH, 1795000000, chash),
        pv.RevocationEntry(pv.REVOKE_BATCH_KEY_ID, 1795000000,
                           pv.key_id(batch.public_key) + bytes(24)),
        pv.RevocationEntry(pv.REVOKE_ROOT_KEY_ID, 1795000000,
                           pv.key_id(root_pub) + bytes(24)),
        pv.RevocationEntry(9, 1795000000, bytes(range(32))),
    )
    rl = pv.RevocationList(255, 1, 1794999000, pv.key_id(root_pub),
                           entries).signed_by(keys["root"])
    assert rl.verify(root_pub) and pv.RevocationList.decode(rl.encode()) == rl
    d("Manufacturer 255, sequence 1, issued 1794999000, signed by the "
      "example root; one entry of each kind 1 to 4 and one unknown kind (9), "
      "which a verifier skips and reports.")
    d()
    d.hexblock("Revocation list", rl.encode())
    succ = pv.compressed_of(keys["rollover-successor"])
    ro = pv.Rollover(255, pv.key_id(root_pub), succ, 1795000000,
                     1826536000).signed_by(keys["root"])
    assert ro.verify(root_pub) and pv.Rollover.decode(ro.encode()) == ro
    d.hexblock("Root rollover (successor = rollover-successor key)",
               ro.encode())

    # ── Host records ──────────────────────────────────────────────────────
    d("## 12. Host records (12.4), one JSON Lines record each")
    d()
    ch = pv.Channel(0x1234, 0x0B, 0x05)
    token = p256.sha256(b"example connection token")[:16]
    records = [
        pv.Hello("provenance", token, "example relay"),
        pv.Send(1, ch, open_frames[0]),
        pv.Sent(1, "acked", 1520),
        pv.Rx(0, ch, cert_frames[0], 1601),
        pv.Hello("legacy", token, "example relay"),
        pv.Page(0, ch, bytes([0x10, 0x01, 0xFF, 0x5A, 0x34, 0x12, 0xC8,
                              0x00]), 1602),
        pv.Feed(pv.REFERENCE_FEED, "accumulated", "entrant-1", 0),
        pv.Sample(0, 3600000, 250, 200, True, ch),
    ]
    d("```")
    for record in records:
        line = pv.format_record(record)
        assert pv.parse_record(line) == record
        d(line.rstrip("\n"))
    d("```")
    return d.text()


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true",
                        help="exit 1 if the file differs from a fresh build")
    parser.add_argument("--output", default=OUTPUT,
                        help="the file to write or check (default: %(default)s)")
    args = parser.parse_args(argv)
    text = build()
    if args.check:
        try:
            with open(args.output, "rb") as fh:
                current = fh.read().decode("utf-8").replace("\r\n", "\n")
        except FileNotFoundError:
            print("%s does not exist; run tools/gen_provenance_examples.py"
                  % args.output)
            return 1
        if current != text:
            print("%s is stale or hand-edited; regenerate it with "
                  "tools/gen_provenance_examples.py" % args.output)
            return 1
        print("%s is up to date" % args.output)
        return 0
    with open(args.output, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("wrote %s" % args.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
