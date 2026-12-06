# nRF54L15 DK first-time Matter onboarding, 2026-11-30 to 2026-12-01

Results and verdicts: [docs/evidence/matter/hardware-bringup.md](../../../docs/evidence/matter/hardware-bringup.md#nrf54l15-dk-first-time-matter-onboarding).
This file keeps what that table does not: the build identity, the rig, and the
log lines that a later run can be compared against. The generated `.config` is
not kept: `release.yml`'s Matter row asserts the same symbols on every build.

## Image

RadiANT `3d9617ec` plus the Matter onboarding configuration (`7d5f9036`),
NCS v3.4.0 `99553055`, CHIP `1206d45d`. Target `nrf54l15dk/nrf54l15/cpuapp`,
`thread.conf;matter.conf`, `matter_sysbuild.conf`, `-DANT_RADIO=core
-DRADIANT_BACKEND=nrf`. Linked at 848,872 B flash and 260,052 B RAM (99.2%).
HEX SHA-256 `eeac0db35f4feefa4749167a31c6ae674c0aa719161046ef4856d6f088a4f10d`.
Development attestation and passcode; setup payload `MT:Y.K9042C00KA0648G00`,
discriminator 3840.

## macOS commissioner (failed on the host side)

The Mac had no "Bluetooth Central Matter Client Developer Mode" profile.

```
CoreBluetooth write to FFF6: CBErrorDomain 8 "The specified UUID is not allowed for this operation."
Python CHIP controller:      PASESession timed out ... Expected message type was 33
Matter.framework:            MTRErrorDomain Code=9 "Transaction timed out."
DK:                          BLE connection established, then GAP connection terminated (reason 0x13) 0.8 s later
```

## Linux commissioner (passed)

Bluefin with `home-assistant-chip-core` 2025.7.0 over BlueZ, running in a bwrap
sandbox that needs `--ro-bind /run/dbus /run/dbus` for BlueZ. The BLE adapter was
an nRF52840 Dongle running NCS v3.4.0 `zephyr/samples/bluetooth/hci_usb`
(SoftDevice Controller multirole, `--no-sysbuild`, DFU through the Open DFU
bootloader with nrfutil 8.2.0 and nrf5sdk-tools 1.1.0). The border router was
Bluefin's OTBR container with the nRF5340 DK RCP over RTT, on network
`RadiANT-Test`, channel 25. The DK was reset with `nrfutil device reset`,
without an erase.

| Step | Timing |
|---|---|
| PASE over BLE only (BTP v4, 244 B fragments, GATT MTU 247) | 7.8 s. The first two BlueZ connects failed with `le-connection-abort-by-local` |
| Full commissioning, then recommissioning after RemoveFabric | 14.4 s, then 12.3 s |
| Mac to DK OMR address, routed through Bluefin | 4/4, 24–35 ms |

DK console, abridged:

```
[00:54:00.469] [FP]Added new fabric at index: 0x1
[00:54:01.066] Device Role: DETACHED
[00:54:02.745] Device Role: CHILD
[00:54:06.650] [SVR]Commissioning completed successfully
[00:54:06.718] BLE GAP connection terminated (reason 0x16)
-- reset, existing fabric --
[00:55:02.539] ANT+ USB Dongle + Thread starting
[00:55:02.765] Device Role: CHILD                (no BLE advertising)
[00:55:28.906] [SC]CASE matched destination ID: fabricIndex 1
-- RemoveFabric(1) --
[00:57:18.247] OpCreds: RemoveFabric successful
[00:00:01.038] ANT+ USB Dongle + Thread starting
[00:00:01.143] app: Matter bridge settings cleared by factory reset
[00:00:01.154] CHIPoBLE advertising started     (same setup payload, new BLE address)
```

Over CASE, endpoint 0 reported Root Node (`0x0016`) and OTA Requestor
(`0x0012`). Endpoint 1 reported Aggregator (`0x000E`) with an empty parts list,
since no ANT+ sensor was paired.
