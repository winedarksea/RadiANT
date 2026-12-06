# hrm-reference-design.md: superseded wording

Checked by: nothing — treat as narrative.

Each section below is a passage of
`docs/hrm-reference-design.md` as of commit a6f18c68, moved here unchanged when
the reference was put in present tense. Relative links are repointed to
resolve from this directory; nothing else is edited. The current text is in
[the heart-rate node reference](../../hrm-reference-design.md).

---

## What it is not: the strap origin

Lines 28-41 of `docs/hrm-reference-design.md` at a6f18c68.

- **It is not a bench instrument any more, but it was one.** It began as
  `strap/`, written to give the BLE coexistence work (P8/P9) a node whose ANT+
  side is a master — a dongle, being a slave, cannot stand in, because a master
  owns its slot phase. Everything about the intervals in §3 comes from that
  origin and is load-bearing, not vestigial.
- **It is not Garmin-compatible beyond ANT+.** The BLE half is the standard SIG
  service, not Garmin's proprietary Multi-Link/GFDI, and there is no running
  dynamics. See `docs/evidence/notes/ble-running-dynamics-notes.md`.
- **It carries no RadiANT extension pages.** The compat layer is linked and
  inert: `radiant_profile_hr_set_compat()` is never called, so on the air this is a plain
  ANT+ 0x78 sensor. That was a P8b requirement — a strap used to measure BLE
  coexistence must broadcast exactly what a commercial strap broadcasts — and it
  is also the right default for a reference design.

---

## The drift guards

Lines 89-89 of `docs/hrm-reference-design.md` at a6f18c68.

Three things now stand between that and a repeat, and none of them is a comment:

---

## BLE notifications

Lines 197-198 of `docs/hrm-reference-design.md` at a6f18c68.

only what a successful notification carried is removed — so BLE no longer
depends on whether the driver reports beats, rates or both. The pending buffer

---

## The timer node

Lines 305-306 of `docs/hrm-reference-design.md` at a6f18c68.

   (The bus fault this paragraph used to blame on a disabled TIMER was a wrong
   hardcoded address, 0x400F0000, not the node's status.)

---

## The BLE name budget

Lines 367-372 of `docs/hrm-reference-design.md` at a6f18c68.

   `9 + N ≤ 31` and **N ≤ 22**. `src/hrm_ble.c` used to claim "~24" from memory
   and was wrong. Over the budget, `bt_le_adv_start()` returns `-EINVAL`, and
   `main.c` calls `(void)hrm_ble_start()` — so an over-long product name ships a
   node that transmits ANT+ perfectly and **never advertises**, with the only
   evidence a log line on a board with no console attached. There is now a
   `BUILD_ASSERT`. The appearance (833) goes in the scan response, so it costs

---

## Contact support

Lines 414-415 of `docs/hrm-reference-design.md` at a6f18c68.

    HRS did exactly that, which is one reason this application no longer uses
    it.

---

## Identity: the gap before ADR 0020

Lines 438-444 of `docs/hrm-reference-design.md` at a6f18c68.

This section used to record a gap: nothing in `apps/` called
`radiant_node_ident_provision()`, so every board ran on the Kconfig number and items 3
and 4 were unachievable. It listed three shapes for closing it — a bench-only
`PROVISION_ON_FIRST_BOOT`, a one-shot provisioning image, a factory programmer
step — and asked for an ADR.

[ADR 0020](../../decisions.md#adr-0020) chose a fourth:

---

## The drift check as first run

Lines 490-492 of `docs/hrm-reference-design.md` at a6f18c68.

2. **A 60 s bench hold counting beats over BLE** — the measurement that found
   it (by counting notifications, when they were per beat; now by counting
   RR-Intervals, since notifications are 1 Hz). §7.

---

## The beat-count hold

Lines 523-527 of `docs/hrm-reference-design.md` at a6f18c68.

- **The beat-count hold.** 60 s connected, count the RR-Intervals the HRS
  notifications carry: expect 72 at the default rate, in 60 notifications (one a
  second). This is check 2 of §6; it found the drift bug when notifications were
  per beat and were counted directly (the 2026-11-22 run below predates the 1 Hz
  notification and counted 72 notifications a minute).

---

## ANT+ and BLE together

Lines 542-548 of `docs/hrm-reference-design.md` at a6f18c68.

- **ANT+ and BLE together, 2026-11-22** (`archive/benchmarks/2026-11-22-hrm-dual/`).
  The default `ble.conf` image, A/B/A of 600 s legs (advertising / connected /
  advertising) against a same-window control on a second receiver: ANT+ loss
  above the control was +5.30, +5.63 and +6.20 points, so a held connection at
  the 1 s interval cost nothing measurable. 72 notifications in every 60 s
  window. Use one receiver per transmitter: two HR channels at 8070 counts on
  one stick collide with each other and measure the stick.

---

## The MPSL gate's BLE arm

Lines 590-597 of `docs/hrm-reference-design.md` at a6f18c68.

- **The MPSL gate's BLE arm is the less-measured one.** `radiant-bridge.md`
  records that bug 22's `elastic_skew_us` removal "has only been measured against
  OpenThread". One on-air A/B/A (§7, 2026-11-22) found a held 1 s connection
  no worse than advertising alone. Not separated: the ~5-6 points the node
  loses above the control in every leg, which mixes advertising events that
  outrank ANT+ with the link to that receiver. A phone requesting a short
  interval (the `le_param_req` rewrite) was not exercised; the Windows central
  sets its interval directly.
