# gotchas.md: superseded wording

Checked by: nothing — treat as narrative.

Each section below is a passage of
`docs/gotchas.md` as of commit a6f18c68, moved here unchanged when the page
was put in present tense. The current entries are in
[the gotchas page](../../gotchas.md).

---

## The page header: moved out of README.md

Lines 5-12 of `docs/gotchas.md` at a6f18c68.

Moved verbatim out of `README.md`: no entry is condensed, reordered or
rewritten, because each one cost real time to find and the value is in the
specificity. Add to the end rather than editing what is here. One post-move
correction has been made — the Partition Manager entry named
`pm_static_adafruit_feather_nrf52840.yml`, a file that no longer exists, and
now names `pm_static_nrf52840_uf2_sdv6.yml`, which `sysbuild.cmake` actually
selects for both the Feather and the Pro Micro. Filename only; the prose around
it is untouched.

---

## The LED heartbeat

Lines 76-76 of `docs/gotchas.md` at a6f18c68.

- **"The LED stopped" now takes longer to establish than it used to.** The

---

## Zwift's device-wide 0x47

Lines 107-111 of `docs/gotchas.md` at a6f18c68.

  which.** Zwift calls `ANT_SetTransmitPower`, the device-wide `0x47`, while
  setting a search up. The bridge implemented only the per-channel `0x60` and
  answered `0x47` with `INVALID_MESSAGE`. That was masked by the checksum bug
  above - the message never reached `dispatch()` to be rejected - but it would
  have stalled the search on its own once framing was fixed. What the host

---

## The USB 3.0 noise floor

Lines 130-131 of `docs/gotchas.md` at a6f18c68.

  This was invisible until Phase 3 of the RF work, and it is now measurable
  without any equipment. A `core` build logs a `noise rf=... floor=... busy=...`

---

## USB endpoint order

Lines 159-164 of `docs/gotchas.md` at a6f18c68.

  This firmware declared OUT first until 2026-08-22, so a positional host wrote
  its commands into the IN pipe and polled the OUT pipe: it enumerated, claimed
  the interface, and then read nothing, forever. **That is indistinguishable
  from a dead dongle from the outside**, and it is what an ANT stick looks like
  on Android when the ANT+ USB service grants permission and then surfaces no
  sensors. The order is now IN, then OUT, in both transports -

---

## The nRF5340 DK as an endpoint

Lines 193-201 of `docs/gotchas.md` at a6f18c68.

- **The nRF5340 DK is a full ANT+ endpoint now, on the network core, and the
  older "it cannot be one" notes are stale.** Three reasons used to be given
  and only one of them survives. `RADIANT_BACKEND_NRF`'s `depends on` now
  admits `SOC_COMPATIBLE_NRF53X`, and the "address-arithmetic `#if` chain has
  no nRF53 branch" claim was mostly wrong to begin with: the endpoint layer is
  gated on `DPPIC_PRESENT`, fast ramp-up on `RADIO_MODECNF0_RU_Msk` and the PHY
  on `RADIO_MODE_MODE_Nrf_1Mbit`, all MDK feature tests, all satisfied on this
  core, so only the per-series timing constants actually needed a branch. What
  does survive is the split: **RADIO is a `cpunet` peripheral and USB device is
