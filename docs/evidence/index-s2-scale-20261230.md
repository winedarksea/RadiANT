# Garmin Index S2 scale: nothing heard on ANT, 2026-12-30

Checked by: nothing — treat as narrative.

The question was whether a Garmin Index S2 sends the ANT+ weight scale profile
(`0x77`), so that [our scale profile](../device-profiles.md) could be compared
with a real scale. **In three rounds, each with a weigh-in that gave a weight,
nothing from the scale was heard on 2457 or 2466 MHz with the published
keys.** There was nothing to compare, and the profile is unchanged.

## Why these two frequencies

2457 MHz is the ANT+ frequency. Garmin's
[specification page](https://www8.garmin.com/manuals/webhelp/GUID-0BADEBCF-960D-4961-856C-86B9204BC169/EN-US/GUID-A8F47A3C-13BE-4096-AB1D-1334309B1356.html)
lists 2412-2472 MHz, 2402-2480 MHz and 2466 MHz alone, without naming a radio
for any of them. That the last one is ANT is our inference. The manual does
not mention ANT.

## Set-up

Receive only: nothing was sent to the scale. Two receivers in Rx scan mode
with `tools/ant_record.py --scan`, the scale asked to be within about 1 m:

- Garmin USB-m `006`;
- Pro Micro `EE6986854FD72803`, RadiANT image 6153c1a6.

**Check of the receivers first.** One stick sent a 4 Hz test master and the
other recorded for 10 s, so about 40 messages were possible.

| Frequency and key | Garmin heard | Pro Micro heard |
|---|---|---|
| 2466 MHz, ANT-FS | 41 | 41 |
| 2466 MHz, public | 39 | 41 |
| 2466 MHz, ANT+ | 41 | 40 |
| 2457 MHz, ANT+ | 31 | 40 |

## Rounds

Each round recorded at least 30 s idle, then the owner tapped the scale awake,
stood on it until it showed a weight and stepped off, then about 2 minutes
more.

| Round | Garmin stick | Pro Micro | Length | From the scale |
|---|---|---|---|---|
| 1 | 2457 MHz, ANT+ | 2466 MHz, ANT-FS | 324 s | nothing |
| 2 | 2466 MHz, public | 2466 MHz, ANT+ | 349 s | nothing |
| 3 | 2466 MHz, ANT-FS | 2457 MHz, ANT+ | 441 s | nothing |

In round 1 the first try showed no weight and the second did; both are in the
recording. All four recordings on 2466 MHz are empty.

The two on 2457 MHz hold one device, type `0x67` number 14206, at about 96
messages per second: a RadiANT gear changer from another bench session, there
before the scale woke. Its longest gap was 84 ms (round 1) and 79 ms
(round 3), so both receivers were listening throughout. It could still have
hidden some of a scale's messages, but not a 4 Hz broadcast lasting seconds.

## What this does not show

- **Whether the S2 ever uses ANT.** Setup mode was not tried. The owner looked
  it up during the sitting and reports that the scale uses only Wi-Fi after
  setup, which fits; the source is not recorded here.
- **Whether it sends on a key we cannot listen on.** Garmin's developer
  network also uses 2466 MHz, its on-air address is unknown to us
  ([key table](../ant-radio-link.md)), and unpublished keys are out of bounds
  ([ADR 0029](../decisions.md#adr-0029)).
- **Anything about other scales.** One unit, one firmware (version not noted).

The raw recordings held no data from the scale and were deleted.
