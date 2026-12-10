# 8 networks and RadiANT-native keys on air (ADR 0029), 2026-12-09

Master 887c5553, release-row images from
`build/worktree_archive_20261209/wt_net8_ff6b0e06/`:

- **Pro Micro** `EE6986854FD72803`: `radiant_dongle_promicro.uf2`, flashed by
  USB reboot. This is the device under test (nRF core backend).
- **LaunchXL** `L1100TY2`: `radiant_dongle_cc26x2r1_launchxl.hex`, flashed by
  `flash_ti.ps1`, ANT on COM3 at 57600. This is the second RadiANT board
  (cc26xx backend).
- **Garmin USB-m** serial 006 (`AJK2.05RAF`) is the reference.

All checks use `net8_hw.py` (this folder), run from the NCS Python. The `link`
setup is a master with device 0x2929 type 0x78 and a wildcard slave, both at
period 8192 on RF 66, on network 6.

## Results

| Check | Result |
|---|---|
| `ant_probe` capabilities | Pro Micro 32 ch / **8 net** (was 3 before the flash); LaunchXL 32 / 8; Garmin 8 / 8 |
| Channel status, a slave assigned on nets 0..7 | Pro Micro: net bits `00 01 10 11 00 01 10 11`, network mod 4 as documented; **net 6 reads `10`**. Garmin: `00` on **every** network (status 0x01), so it does not report the network in bits 3:2 at all, at least for an unkeyed slave |
| ANT+ key, Garmin → Pro Micro (control) | 52 of ~60 broadcasts in 15 s, first at 0.25 s (room loss floor) |
| Key K = `1122334455667788`, Garmin → Pro Micro | **0** in 20 s |
| Key K, Pro Micro → Garmin | **0** in 20 s |
| ANT+ key, LaunchXL → Pro Micro (control) | 59 / ~60 |
| Key K, LaunchXL → Pro Micro | **80 / ~80**, first at 0.25 s |
| Key K, Pro Micro → LaunchXL | **81 / ~80** (the first broadcasts land before the timed window starts) |
| Key K on the master, `e8e432681d5647c5` on the slave | **0** in 20 s |

The native address interoperates across both backends and isolates different
keys. As ADR 0029 says, it does not reach Garmin devices on the same key. The
K-to-LaunchXL rows prove the Pro Micro really transmits on K, so the Garmin
zeros are non-interop and not a dead master.

The conformance transcripts were re-recorded on both boards; see
`archive/captures/serial/README.md`.

## Not run

- The Zwift smoke test. Its single re-init of the sweep is unit-tested and not
  visible on the wire.
- MULTI_ADDR discovery timing (the option is opt-in and default off).
- The 0xF6 native_keys field: health counters are off in the release rows.
  It is unit-tested.
