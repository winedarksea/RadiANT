# A press on a light, and Peloton, with a Garmin Edge (2026-12-25)

Boards: nRF52832 DK (#23001, `apps/bike_light`, `light.conf;module.conf;light_bench.conf`) and PB-03F
(#23199, `radiant/port/phy62xx/light`, loaded into RAM), both from `wip/mod-press` for the runs "with the
change". The owner's Edge and Varia RTL515 (#59429, main light; it took a firmware update between the two sets
of runs). A Garmin ANT USB-m scanned 2457 MHz and heard the lights and the Edge's commands. Excerpts:
[frames.txt](../../../archive/benchmarks/2026-12-25-light-press/frames.txt).

## What tells the Edge of a press

The Edge was in its Auto light mode, in which it sends every light new modes by itself.

| Press on | Page 1's number | The Edge |
|---|---|---|
| RTL515 | `44` (the Edge's) to `63` | goes to Individual, stops sending modes |
| nRF52 DK, before | stays `2a` | stays in Auto; its next change overrode the press after 6 s |
| PB-03F, with the change | `d1` to `61` | goes to Individual; one command to each light 1.5 s later, then none in the 38 s watched |
| nRF52 DK, with the change | `6a` | goes to Individual |

The rule comes from `archive/captures/radio/2026-11-25-varia-c7-modes-garmin.antcap`: on every press the
RTL510, RTL515 and RearVue 820 step a counter of their own, `0x60` to `0x7F` and round again. RadiANT's light
now does the same (`RADIANT_LIGHT_LOCAL_SEQ`). One press on each light was seen with the change.

## Peloton

The Edge's light menu has overrides beside its network modes: solid, flash, off and Peloton. For Peloton it sends
every light mode 5, steady 20 %, with no other mark. Both RadiANT lights answered mode 5 and were steady and dim, as
was the RTL515, which reports mode 5 at 9 %. A RadiANT light has mode 5 only if it dims
(`CONFIG_BIKE_LIGHT_PWM`); what the Edge does with one that does not was not tried.

## Buttons

On the nRF52 DK, the real button gave each mode of the list in turn; held 3 s it switched the light off (System OFF),
and the next press woke it in the last mode. The Feather, with the finished image and its USB cable in, went off,
stayed off for 30 s and woke with a press. Plugging the cable into a Feather that is off on a battery was not tried: it had
no battery.
