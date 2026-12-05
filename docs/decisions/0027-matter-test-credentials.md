# 0027 — The hobby release commissions with the test DAC and the default passcode

Date: 2026-12-04
Status: accepted (owner decision, 2026-12-04)

## Context

The first published Matter image of `apps/dongle_thread` will target the Seeed
XIAO nRF54LM20A; the nRF54L15 DK stands in until NCS has a board for it. It is
built with `CONFIG_CHIP_FACTORY_DATA_NONE=y` (`matter.conf`): there is no
factory-data partition. CHIP then falls back to two built-in values:

- the **test Device Attestation Certificate** (DAC), which chains to a test
  Product Attestation Authority (PAA) that is not in the CSA's Distributed
  Compliance Ledger, under the test vendor and product IDs;
- the **default setup passcode 20202021** (`CHIP_DEVICE_CONFIG_USE_TEST_SETUP_PIN_CODE`)
  and the default discriminator, so every unit has the same QR code and
  manual pairing code.

A shipping Matter product replaces both with per-device factory data: a DAC
signed under the vendor's own PAI, and a random passcode printed on a label or
shown on a display. This release has neither.

## Decision

**The hobby release accepts the test DAC and the default passcode, on
purpose.** The choice is made visible rather than hidden:

- `CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS=y` marks every image that has
  them. It is derived from `CHIP_FACTORY_DATA_NONE` (`def_bool`), not set by a
  fragment, so it cannot be left off;
- the image warns on every boot: "test DAC and default passcode";
- the release check (`.github/actions/assert-kconfig`, `release-check: "true"`)
  refuses an image with that symbol, or with `CHIP_FACTORY_DATA_NONE=y` or
  `CHIP_FACTORY_DATA_USE_DEFAULT_CERTS=y` (the CHIP choices behind it, checked
  directly so the check does not trust the derivation), unless the row says
  `accept_test_matter_credentials: "true"`, with a comment pointing here. A row
  cannot inherit the acceptance by accident;
- `apps/dongle_thread/README.md` tells the user.

## Why

**There is nowhere to show a per-device code.** The target has no display and
no label printing. Its USB port carries the ANT serial protocol, and there is
no USB console a user could open to read a code. A random passcode generated
on first boot would therefore be unreadable, and the unit could not be
commissioned at all. Per-device factory data written at build time would need
every user to run CHIP's factory-data generator and flash a second partition,
and to keep the resulting secret. That is a lot of process to protect against
the narrow exposure below.

**The exposure is a window, not a standing hole.** The passcode is only usable
while the bridge advertises for commissioning, which it does for 15 minutes
(`CHIP_BLE_ADVERTISING_DURATION`) and only while its fabric table is empty:
on first boot, and after the last fabric is removed or the unit is factory
reset. Once a controller has commissioned it, the window is closed. A further
administrator can only be added through a commissioning window that an
existing administrator opens. The enhanced method, which controllers use for
multi-admin sharing, then carries a fresh passcode chosen by that
administrator; only the basic method would reuse the default one. So the attack is to be within BLE range during
those 15 minutes and finish commissioning before the owner does. The owner
notices, because their own commissioning then fails, and can factory reset.

**What is at stake is small.** The bridge exposes sensors only: occupancy,
temperature, humidity, pressure and an ANT+ discovery switch. It has no lock,
door or alarm endpoint. Those values are unauthenticated ANT+ anyway
(`docs/radiant-bridge.md` §10.1c), so a hijacked bridge tells an attacker
nothing they could not receive over the air themselves.

**The test DAC proves nothing, and nothing relies on it.** Attestation answers
"is this a genuine certified product?". This one is neither certified nor
sold. A real DAC under a test VID would not change that answer.

## What controllers do with it

The bench evidence is narrow and is stated as such:

- **CHIP's own controllers** (CHIP Tool, and the `home-assistant-chip-core`
  Python controller that the 2026-12-01 bench run used) commission it once
  they are told to trust the test PAA.
  This is the documented bench path in `apps/dongle_thread/README.md`.
- **Home Assistant** uses the same CHIP controller code through its Matter
  Server. Whether a stock install trusts the test PAA, or needs a setting
  changed, has **not been verified** on this bridge. The phone app hands the
  BLE step to the platform's commissioning flow, so the two rows below apply
  to it as well.
- **Apple Home** is reported to show an "Uncertified Accessory" prompt for
  test-attested devices and to offer to add it anyway. **Not verified** on this
  bridge.
- **Google Home** is documented to refuse uncertified devices unless the
  test vendor and product IDs are registered in the Google Home Developer
  Console against the user's account. **Not verified** on this bridge.

Each "not verified" is a check for the LM20A bench sitting, before the first
binary is published. The README must say what a user will see, so these
answers belong in it once they are measured.

## What would change this decision

Any of these reopens it:

- **An actuator endpoint.** A lock, a door, an alarm or a relay makes a
  hijacked bridge dangerous. Then per-device credentials come first.
- **A way to show a code.** A display, a printed label, or a console a user can
  actually open (for example a USB CDC console beside the ANT interface).
  Then the passcode becomes per-device, generated on first boot.
- **Distribution beyond hobbyists**, such as selling units, or certification.
  Both need real factory data under a real vendor ID anyway.
- **A major controller refusing test-attested devices outright**, which
  would make the release unusable rather than merely uncertified.
- **A reported hijack** during the commissioning window.

## Consequences

- Every published Matter image has the same onboarding code. Users are told
  this and are told to commission promptly after first power-up or reset.
- The release check has a named opt-in. When the decision is reversed, delete
  the `accept_test_matter_credentials` line, and the check enforces the
  reversal with no further change.
- The MQTT image is unaffected: it carries no Matter credentials, and its
  Thread credentials come from the user's own `network.conf` (source-only,
  2026-12-04).
