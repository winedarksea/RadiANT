# nRF52832, nRF52810 and nRF52805 on the nRF52 DK, 2026-12-16

Checked by: nothing re-runs this record. The builds behind it are rows in
`scripts/build_all.ps1` and the CI build matrix, which compile them and put
nothing on air.

It checks the nRF backend on Nordic's nRF52 DK (PCA10040, an nRF52832). The
nRF52810 and nRF52805 were checked **in emulation**: the smaller part's build
running on the DK's nRF52832. Neither chip was on the bench.

## In short

- **nRF52832: passes** transmit, receive, acknowledged data both ways, two sensors
  of one type, and transmit power.
- **nRF52810 and nRF52805, in emulation: pass** the shorter transmit, receive and
  two-way tests.
- **No transmit was refused by the radio, sent late or missed** in any of these runs.
- **An NFC tag works beside RadiANT on the nRF52832**, after a fix this bench led to.
- **The bike light and the speed and cadence sensor both run on the nRF52832 with
  Bluetooth enabled.**

## Rig

- nRF52 DK under test, with an nRF54L15 DK as the control: it runs the same sample in
  the same window. A Garmin USB-m stick is the far end.
- One room with other 2.4 GHz traffic. Loss moves by several points between
  runs, so **compare each row only with its own control**.

## Loss

| Build | Direction | nRF52 DK | nRF54L15 DK, same window |
|---|---|---|---|
| nRF52832 | Transmit, 10 min | 10.09 % | 12.69 % |
| nRF52832 | Receive, 5 min | 8.03 % | 7.70 % |
| nRF52810 | Transmit | 5.74 % | 6.69 % |
| nRF52810 | Receive, two runs | 8.29 %, 8.41 % | 8.09 %, 13.80 % |
| nRF52805 | Transmit | 9.17 % | 14.12 % |
| nRF52805 | Receive | 6.41 % | 11.02 % |

Two heart-rate sensors received at once for 280 s: 3.96 % lost on each by the nRF52832,
7.29 % and 7.39 % by the Garmin stick.

An early receive comparison put the nRF52832 about 3.5 points behind. The control was
running a dongle image with `CONFIG_RADIANT_CRC_REPAIR=y`, which the sample does not
set. The table uses the same sample on both boards.

## Acknowledged data

| Build | Role | nRF52 DK | nRF54L15 DK |
|---|---|---|---|
| nRF52832 | Slave sending | 274 of 300 | 264 of 300 |
| nRF52832 | Master sending | 88 of 100, 127 of 150, 102 of 120 | 123 of 150, 125 of 150 |
| nRF52810 | Receiving from the stick | 76 of 80 | not run |
| nRF52810 | Sending to the stick | 60 of 69 | 45 of 69 |
| nRF52805 | Receiving from the stick | 78 of 82 | not run |
| nRF52805 | Sending to the stick | 60 of 69 | 45 of 69 |

- No duplicates, and no transfer left stuck.
- **One nRF52832 master run printed no result.** Its output was not kept, so the cause is
  unknown. It did not happen again in 12 runs.
- At a period of 8192 counts both boards failed for 5 to 15 seconds at a time, consistent
  with another 4 Hz transmitter drifting across the slot. At 8070 it was gone.

## Transmit power

Going from 0 dBm to the +4 dBm maximum raised the received level from -50.9 to
-45.8 dBm, the same on a second run.

## NFC tag beside RadiANT

The heart-rate transmitter with a Nordic Type 2 tag, RadiANT on TIMER3, and a phone
lifted on and off the antenna.

Two things stop the pair from working:

1. **TIMER4.** Nordic's library claims it outside devicetree. The build now stops
   with the overlay to use.
2. **The HFXO.** RadiANT took it with `clock_control_on()`; the library asks for it
   through the onoff manager when a field arrives. The clock driver lets only one of the
   two control it.

| After RadiANT starts | First request | Later requests |
|---|---|---|
| Before the fix | Refused, -1 (`-EPERM`) | Refused, -5 (`-EIO`) |
| After the fix | Granted | Granted |

These requests came from a test image making the library's own call, with no phone.
With a phone, the old image detected taps only until RadiANT started (seen on the
board's LED, not logged). The fixed image logged:

| Phase | Fields detected | Tag reads |
|---|---|---|
| Tag only, 60 s | 8 | 7 |
| RadiANT started, no channel, 20 s | 4 | 4 |
| Transmitting, about 2 min | 4 | 3 |

The phone's own screen was not checked. Loss measured before the fix, with the tag
on and no phone, was 9.80 % against the control's 11.88 %. Loss during taps was not
measured. The fix applies only to builds with Nordic's tag library.

## Applications with Bluetooth, nRF52832

| Application | Result | Flash | RAM |
|---|---|---|---|
| Bike light | 6.81 % loss; connect, two mode changes and disconnect confirmed over ANT+ | 120 932 B | 44 672 B |
| Speed and cadence | 8.33 % loss, values continuous; Bluetooth advertising seen, no connection made | 187 032 B | 39 336 B |

## Not checked

- Power draw, or the low-power option on air.
- Real nRF52810 or nRF52805 chips, and their antennas, crystals or smaller packages.
- `Ble_1Mbit`, the nRF52811 and nRF52820, and runs longer than 10 minutes.
