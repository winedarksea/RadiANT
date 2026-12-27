# Security cost: the measurements behind section 5.6

Checked by: `.github/workflows/release.yml`, the step "Enabled build stays
inside its measured budget", which re-measures the security, pairing and compat
sizes on every release and carries the per-symbol breakdown of past growth.
Since 2026-12-26 the security and pairing text have a recorded figure in
`scripts/security_size.toml` in place of a ceiling. This file is the cost table
and its commentary as
[`../../radiant-security.md`](../../radiant-security.md) section 5.6 held them,
moved verbatim when that section was cut to the current ceilings. The figures
are records: each is what was measured on its date, and the ceilings named here
have moved or gone since (section 5.6 has the current rules).

## The section 5.6 cost table and ceilings

Measured on `adafruit_feather_nrf52840`, against the same `-DANT_RADIO=core`
build the CI job uses as its reference:

| | text | bss |
|---|---|---|
| `X_AUTH` + `X_CONF` + the `0xF1`–`0xF4` host surface | **+5084 B** | **+5277 B** |
| the same, after review D1-1 (2026-11-06, NCS v3.4.0) | **+5712 B** | **+6301 B** |
| the same, after the verified-only re-anchor and replay floor (2026-11-06, NCS v3.4.0) | **+5720 B** | **+6301 B** |
| the same, after the slot-index counter (TODO item 7, 2026-11-07, NCS v3.4.0) | **+5948 B** | **+6493 B** |
| X25519 and pairing, on top of that | **+2812 B** | +705 B |

The slot-index row was measured against a same-day baseline of the commit before
it, which reproduced +5720 B / +6301 B exactly, so the change's own cost is
**+228 B of text and +192 B of bss**. `radiant_sec_tx_transform` grew from 350 B
to 562 B: it now derives the slot from `t_sync`, applies a wrap of more than
one epoch, and keeps the last slot's bytes for a re-post. The context grew from
536 B to 560 B (+24 B, eight channels): the slot phase (8 B), the last slot's
index and bytes (12 B) and the wrap count, less the 2 B counter they replace,
rounded to the context's 8-byte alignment.

The re-anchor row was measured against a baseline rebuilt at `645eee8`, which
gave **+5560 B**, not the +5712 B recorded for D1-1. Nobody has looked into
the 152 B difference; the commits since D1-1 touch both images. Measured
against that same-day baseline, the fix's own cost is **+160 B of text and
0 B of bss**. `rx_close_window` grew
from 280 B to 488 B because it now does the re-anchor. `radiant_sec_pump` shrank
from 820 B to 752 B because the per-packet re-anchor is gone. The two new
context fields sit in alignment holes, so the context stays at 536 B.

The largest single contributors to text are `radiant_sec_pump` (752 B, the RX
policy engine), `radiant_sec_tx_transform` (562 B), `rx_close_window` (488 B),
`encrypt_block` (344 B) and the AES `sbox` (256 B of rodata). Nothing else
exceeds 250 B (`radiant_sec_cmac_final` is 248 B). The largest single contributor to bss is the ISR-to-pump queue
at 1536 B — `RADIANT_SEC_MAX_CHANNELS` × `RADIANT_SEC_W_MAX` entries.

The second row's bss is the price of a security fix, not drift. Review D1-1
found the drop policy releasing each window on its predecessor's verdict
(section 3.2); holding a window until its own verdict exists needs a second
window buffer per channel - a 536 B context instead of 408 B, so +1024 B at
eight channels. Its text was already 5508 B before the fix (growth since the
first row that nobody recorded); the fix itself is +204 B.

**This section used to claim a 4096 B ceiling, and the feature does not fit in
it.** That number was a starting figure with no measurement behind it, asserted
from the day the Kconfig symbol existed precisely so it would be watched as it
grew. It was watched, it grew, and at the end of the work it was 988 B short.

Raising a ceiling because you hit it is normally the exact failure the gate
exists to prevent, so the reasoning is written down rather than the number
quietly edited: the breakdown above is a block cipher, two modes, a KDF, a
windowing state machine and a serial surface, with no fat in it. The guess was
low; the code is not bloated. The ceilings are now 6144 B of text and 6144 B of
bss for the transforms (bss 7168 B since D1-1, keeping its 867 B of absolute
headroom; text 6656 B since the 2026-11-13 review fixes - the epoch
reservation and master refusal (items 1 and 2) and the `0xF8` window-verdict
event (item 3), which together could not fit the 32 B of headroom left at
f02125a; measurements in `release.yml`), and a
separate 3584 B of text for pairing (4096 B since the 2026-11-13 nonce
commitment, section 7.4: 3940 B measured, breakdown in `release.yml`) — measured
figures with about 20% headroom, and the per-symbol breakdown above is what the
next change gets compared against.

**RAM is now asserted too, and never was before.** "Costs nothing when disabled"
was only ever checked in flash, and this feature turns out to cost more bss than
text. On a 256 KB part that is affordable; a budget nobody checks is how it
stops being affordable.

**`CONFIG_RADIANT_SEC_COMPAT` gets its own budget from the day the symbol
exists**, which is the correction the paragraphs above bought applied to the
next feature rather than only recorded about the last one. Section 11.4's
primitives are three pure functions over the same CMAC seam:

| symbol | text |
|---|---|
| `radiant_sec_compat_tier2_tag` | 132 B |
| `radiant_sec_compat_tier1_tag` | 66 B |
| `radiant_sec_compat_nonce_block` | 30 B |
| **total** | **228 B**, ceiling 288 |

**The linked delta is 0 B today and the CI job says so out loud**, because
nothing calls these yet and the linker never pulls the archive member in. A
ceiling on the linked delta alone would therefore be a gate that cannot fail
until somebody writes a caller, so the compiled object is measured too and that
is the number the 288 B applies to. When the emit and verify entry points land
the ceiling moves — with a per-symbol breakdown and a measurement behind the new
figure, in this table, or it does not move.

## Descriptor authentication frame

**The descriptor authentication frame (section 5.3) costs a standard device
nothing it can see, and a sealed node about 1 KB.** Measured 2026-11-07, NCS
v3.4.0:

| | text | bss/data | time |
|---|---|---|---|
| `apps/hrm_ble`, `apps/treadmill` (nrf54l15dk, `CONFIG_RADIANT_SEC=y`), against the parent commit | **+20 B** | **0 B** | — |
| a sealed node: `radiant_profile_desc_encode_auth` 398, `radiant_profile_desc_auth_tag` 224, `radiant_profile_sched_init_auth` 250, `radiant_profile_sched_reseal` 92, `check_transforms` 38 | **+1002 B** | 0 B | 497 µs per seal (7 frames), 726 µs (16 frames) |
| a keyed receiver: `radiant_profile_desc_auth_tag` 224, `radiant_profile_desc_rx_take_auth` 202, `radiant_profile_desc_auth_find_epoch` 130, `radiant_profile_desc_auth_verify` 78 | **+634 B** | 0 B | one seal's worth per trial epoch, up to 17 |

The standard devices link none of the new symbols (`nm --defined-only`); the
+20 B is `radiant_profile_desc_frame_count()` learning the authentication frame (+8),
`radiant_profile_desc_encode()` (+10) and `radiant_profile_sched_init()` (+2). The shared
encoder body and the init tail are forced inline so the split itself costs the
standard path nothing; a sealed node carries those bodies twice instead, which
is most of `radiant_profile_desc_encode_auth`'s and `radiant_profile_sched_init_auth`'s size.
A sealed node's set lives in the 16-frame buffer every node already has, so
sealing costs no RAM; `radiant_profile_sched_reseal()` uses 128 B of stack for a
scratch copy. Sizes are from the `radiant/tests` image (nRF5340 application
core, `-Os`); the times are that core, 16 calls timed on the 32768 Hz kernel
counter, and include the KDF, the CMAC over at most 106 bytes and the
encoding. A node seals once per epoch change, not per cycle.

2026-11-23, the plain-set refusal (security review 2026-11-22): a keyed
receiver grows by **+34 B** — `radiant_profile_desc_rx_take_auth` +22 and
`radiant_profile_desc_may_decode_data` +12, both measured as a standalone
Cortex-M33 `-Os` object against the parent commit. The standard devices and
every dongle image still link neither symbol (`nm --defined-only`), so the
+20 B row and the dongle's security text gate are unchanged.
