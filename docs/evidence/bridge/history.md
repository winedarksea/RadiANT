# The bridge reference: how the text got here

Checked by: nothing — treat as narrative. This is a record of how
[`../../radiant-bridge.md`](../../radiant-bridge.md) changed. The reference
states the current design; this file keeps passages it no longer carries, moved
here unchanged (relative link paths adjusted), so the reasons are not argued
again. Each section names the reference section it came from, as of commit
a6f18c68.

---

## From section 2: the structural rule, and how it was amended

[`radiant-telemetry.md`](../../radiant-telemetry.md) section 2 rule 3 used to read
"the Matter/Zigbee bridge runs **on the host or the gateway**, never over the
air." That conflated two separate things, and this document is why the
distinction now matters:

- **"Never over the air" is the invariant, and it is unchanged.** A Matter
  cluster ID, an attribute ID, a ZCL identifier or an MQTT topic string never
  appears in an ANT frame. A RadiANT field ID does, and something translates.
  This is what protects a Garmin head unit, and it is absolute.
- **"On the host or the gateway" was never the invariant.** It was a statement
  about where the translation happened to run in v1. A combo node running
  `radiant` + OpenThread on one chip translates in exactly the same place
  in the *logical* stack — above the profile decoder, below the network — and
  the fact that it is the same die changes nothing on the air.

The amended rule 3 separates them. Everything in this document sits strictly
above the profile decoder, and nothing in it may add a byte to an ANT frame.

## From section 12: why Matter is phase 4, and what was outstanding

**Phases 4 and 5 used to be the other way round, and that was an ordering
bug rather than a preference.** MQTT runs over Thread, and Matter commissioning
is how the device gets onto Thread (section 1) — so the old phase 4 could not
have been demonstrated without the old phase 5 already existing. The only way to
have shipped MQTT first would have been to build the out-of-band provisioning
path first, which is the escape hatch and not the product.

Putting Matter first also front-loads the flash ceiling, which is the second of
the two risks this ordering exists to retire early, and it means the first
demo is the zero-install one.

**Temperature, humidity and pressure add no phase, and that is the test of
§8.1.** They are three rows in a table phase 4 has to build anyway, reachable
from any `0x60` node whose descriptor announces them, so the Matter half costs a
table edit. The prediction held: the ANT+ side of §8.1a — the Environment `0x19`
adapter and the common page 84 decoder — was built afterwards, from the primary
documents, and needed **no** change to the type map beyond adding the pressure
row. What did change the map was a Matter conformance detail (pressure's kPa
resolution) and a Matter storage detail (constants on external-storage
attributes), not anything about the ANT decode.

**What remains outstanding in the Matter plane is the CHIP integration itself.**
`apps/dongle_thread/matter.conf` exists and builds `CONFIG_CHIP=y` beside
RadiANT, which is where the flash, RAM, `CONFIG_BT` and timeslot risks get
retired as a build.

> **Corrected 2026-08-15.** This paragraph used to say there was "no Matter
> source in that image", and listed three things as not built. **Two of the
> three are now false**: `bridge.zap` and `bridge.matter` **are** vendored at
> `apps/dongle_thread/src/matter/default_zap/`, and `radiant_matter.c` **is**
> compiled under `CONFIG_ANT_DONGLE_MATTER_MAP`. What genuinely remains is
> `radiant_matter_attr_write()` still being a `__weak` no-op that has never
> written an attribute, plus packages E4 (an ANT `BridgedDeviceDataProvider`),
> E5 (an occupancy `MatterBridgedDevice` type) and E6 (the CHIP event-loop
> handoff).

Everything §8.1 and §8.1a describe is the data model behind that seam, driven
directly by ztest. The nRF5340 as a second target is separately outstanding —
see §11 and `docs/backends.md`.
