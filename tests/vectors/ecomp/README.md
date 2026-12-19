# Equipment Component Service reference vectors

Byte-exact vectors for the v1 bytes of the Equipment Component Service:
the common model and the dropper and suspension in
[radiant-actuator.md](../../../docs/radiant-actuator.md) Part 3, the brake,
aero element, tire actuator and fan in
[radiant-future-components.md](../../../docs/radiant-future-components.md),
strength in [radiant-strength.md](../../../docs/radiant-strength.md) and the
gear changer in [radiant-shifting.md](../../../docs/radiant-shifting.md).
Firmware tests (Phase 3) decode and encode them; a vector that disagrees
with its document is a bug in one of the two.

| File | Kind | Device type | Checked by |
|---|---|---|---|
| `common.json` | 0 (the common model) | `0x73` (the type used in `B0`) | `tools/check_ecomp_vectors.py` |
| `dropper.json` | 1 | `0x73` | the same |
| `suspension.json` | 2 | `0x74` | the same |
| `brake.json` | 3 | `0x63` | the same |
| `aero.json` | 4 | `0x64` | the same |
| `tire.json` | 5 | `0x65` | the same |
| `fan.json` | 8 | `0x62` | the same |
| `strength.json` | 6 | `0x66` | `tools/test_ecomp_vectors.py` (Phase 1b) |
| `shifting.json` | 7 | `0x67` | the same |

Run, with the NCS toolchain's Python:

    C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe tools\check_ecomp_vectors.py

It checks the schema of every file here, re-encodes every vector of the
Phase 1a files from its fields and recomputes every key and tag, and
re-encodes the common pages and Status records of the Phase 1b files.
`tools/test_ecomp_vectors.py` checks the Phase 1b kind bytes and that every
page the `docs/device-profiles.md` map gives a kind has a vector.

## Schema

One JSON object per file:

```json
{
  "kind": 1,
  "device_type": "0x73",
  "spec": "docs/radiant-actuator.md",
  "vectors": [
    {
      "name": "page 2: height 125.0 mm of 170.0 mm",
      "section": "§24.2",
      "page": 2,
      "fields": { "seq": 3, "height": 1250, "travel": 1700,
                  "release_count": 41, "decision_reason": 255 },
      "hex": "0203E204A40629FF"
    }
  ]
}
```

- **Top level.** `kind` is the component kind (0 for the common model),
  `device_type` the type as `"0xNN"`, `spec` the normative document, relative
  to the repository root.
- **Each vector** has `name`, `section` (where in `spec` the bytes are
  defined), `fields` and `hex`, and **exactly one** of:
  - `"page": N`: a RadiANT page. `hex` is a whole number of 8-byte packets
    and byte 0 is N. Page 32 is 24 bytes (a 3-packet burst); a tagged page
    33 is 16 bytes (page, then the tag packet); every other page is 8.
  - `"gatt": "name"`: a GATT value, named as the specification names the
    characteristic (`"Control Point"`, `"Control Point response"`,
    `"Equipment Component Status"`, `"Seatpost Data"`, ...). An optional
    `"mtu"` (default 23) says at which ATT_MTU a notification was built.
  - `"crypto": "name"`: a derived value with no page of its own: `K_open`,
    `K_sess`, `key id`, `B0`; and, from section 28, `K_slot` (from a
    stand-in DH output and the two public keys), `K_p1`, `broadcast root
    wrap` (the 30-byte root set, with `generation`, `w`, and the
    `session_id`, `counter` and `slot` of the `Request Control` it answers,
    which are under its MAC but not on the air) and `X_AUTH
    window tag, component` (`pages` lists the W page 1 packets; byte 7 of
    each must be the previous window's tag byte, from `previous_pages`, or
    `0x00` in the first window).
- **Section 28** (pairing and page 1 `X_AUTH`) in `common.json`: pages 60 and 61 carry
  `"frame"`: `"beacon"`, `"key"` (with `index` and `pubkey`), `"result"` or
  `"root"` (index 0-4, with the fields of `broadcast root wrap`), and page 49
  subpage 3.
- **`fields`** are the values in the units of the specification. Names are
  lower case with underscores. Phase 1b's files also use dotted names
  (`group.field`) and lists named `groups` or `records`; the schema accepts
  any JSON value, and each checker knows its own files' field names. A
  sentinel is written as its number (255, 65535), not as a word.
- **`hex`** is upper-case hexadecimal, two digits per byte, no spaces or
  separators.
- **`rounding`** (fan page 1 only, optional): `{"target": %, "steps": N
  (0 for a continuous fan), "lowest": % or null}`. The checker computes the
  requested speed from it by the rounding rule of radiant-future-components.md
  section 12.3 and compares, so the vector cannot simply echo the field.

## The test key

Every tagged vector uses these values, which are for tests only and must
never be provisioned in a device:

| Item | Value |
|---|---|
| `K_slot` | `000102030405060708090A0B0C0D0E0F` |
| Session id | `0xA1B2C3D4` |
| Component device number | `0x1234` |
| Device type in `B0` | `0x73` |

The derivations are those of `radiant_sec` (AES-128 CMAC, and the
SP 800-108 counter-mode KDF of `radiant_sec_kdf()`), computed here by
`tools/radiant_crypto.py`:

- `K_open = CMAC(0^128, "RADIANT-act-open")` (16 ASCII bytes);
- `K_sess = CMAC(K_slot, 0x01 || "act" || 0x00 || session_id[4 LE] ||
  devnum[2 LE] || 0x00 0x80)`;
- key id = bytes 0-3 of `CMAC(K_slot, "id")`;
- `B0` = `0x08`, direction, device type, device number (LE), session id
  (LE), slot, counter (LE), age field (LE, 2 bytes);
- a command tag = bytes 0-7 of `CMAC(K_sess, B0 || burst bytes 0-15)`; a
  response tag = bytes 0-7 of `CMAC(K_sess, B0 || the 8 page bytes)` with
  direction 1 and age 0; an `ri` tag = bytes 0-3 of
  `CMAC(K_sess, B0 || page 35 bytes 0-3)` with the 4-bit age code as the
  age field.

A tagged page vector carries `k_slot`, `session_id`, `devnum` and
`device_type` among its fields, and for page 32 the command `body` (opcode
and parameters, as the Control Point carries them) as hex.

The scenario traces of future-components section 6 (timed inputs, outcomes
and bytes on both bindings) are in [traces/](traces/README.md), replayed by
`tools/ec_trace_runner.py`.
