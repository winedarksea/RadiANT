# Spike ride (stock receivers), 2026-11-28

Short ride agreed with the owner: 8 segments x 40 s (`spike ride seglen 40`),
21:43:56 to 21:49:16 host time. Zwift free ride, activity discarded at the end
(the owner's call, to limit exposure of the account); judged on the owner's
account of the screens, the sniffer and the head unit's file.

## Setup

| Role | Board | Image |
|---|---|---|
| Trainer (DUT) | nRF54L15 DK 001057737173, console COM3 | S-B `ride` (`C:\wt_pvSB\build\pvsb_ride`, sha256 89ea20c2…) |
| Sniffer | nRF5340 DK 001050006310, net core, COM5 | `pvs_snf46` (f112c747…) |
| Zwift receiver | Garmin USB-m stick (serial 006) | stock |
| Head unit | Garmin Edge 1040 | stock, power meter #4246 only |
| Off the bus | TI LaunchXL unplugged; Pro Micro in its bootloader, later unplugged by the owner | |

Zwift: power source, controllable and cadence = FE-C trainer #4244.

The Pro Micro was the first choice of DUT (`ride_pm`, run sheet SB section
10). Its first build stopped at `HFXO did not start (-1)`: the USB_NEXT CDC
console holds the HF clock through the clock driver's onoff manager before
`main()`, and `clock_control_on()` then answers -EPERM. `radiant_radio_nrf.c`
now falls back to the onoff manager on -EPERM (non-low-power path only).
The fixed image then seemed to drop back to the UF2 bootloader. That was wrong:
`CURRENT.UF2` showed the flash still held the first build (37/694 blocks
matched the fixed one), so the two `scripts\flash_uf2.ps1` copies made after a
1200-baud touch never took. A plain `cmd /c copy /b <uf2> F:\` worked at once,
and with it the Pro Micro ride image boots, opens both masters and arms the
ride (checked after the ride, then the Pro Micro was restored to its dongle
image `caa2640f`, `ant_probe` PASS). Under time pressure the ride had already
moved to the L15.

Files (`C:\wt_pvS\build\ride_20261128`): `console.txt` (DUT console with host
times), `sniff.log` / `sniff.antcap`, `sniff.json` (`analyse.py ride-sniff`),
`2026-11-28-21-37-33.fit` (Edge), `fit.json` (`analyse.py ride-fit`),
`console_hfxo_fail.txt` (the Pro Micro boot log).

## Results

Device counts (`SPIKE SEG`) and the sniffer census agree in every segment.

| Seg | Load | 0x0B 0xF5 share | 0x0B max power gap | 0x11 0xF5 share | b2b | Edge (0x0B) dropouts / held |
|---|---|---|---|---|---|---|
| 1 | off | 0 | 0.75 s | 0 | 0 | 0 / 0 |
| 2 | 12.5 % on 0x0B | **11.9 %** (19/160) | 0.75 s | 0 | 0 | 0 / 0 |
| 3 | off | 0 | 0.75 s | 0 | 0 | 0 / 0 |
| 4 | 12.5 % on 0x11 slot 3 | 0 | 0.75 s | **0 (none sent)** | 0 | 0 / 0 |
| 5 | off | 0 | 0.75 s | 0 | 0 | 0 / 0 |
| 6 | 1 in 4 on 0x0B | **24.4 %** (39/160) | **1.00 s** | 0 | 0 | 0 / 0 |
| 7 | every slot 3 on 0x11 | 0 | 0.75 s | **0 (none sent)** | 0 | 0 / 0 |
| 8 | off | 0 | 0.75 s | 0 | 0 | 0 / 0 |

Owner: nothing odd on either screen (no power drop or freeze, no cadence jump,
no sensor-lost or trainer-connection message).

### Findings for the decision gate

1. **FE-C slot 3 is fully taken by page 71 under Zwift.** Zwift sends a
   command about every 1.3 s; page 71 (0x47) went out at 0.72 to 0.75 Hz in
   every segment, and with "page 71 first" the provenance hook never got slot 3:
   zero 0xF5 on 0x11 in segments 4 and 7 (device `prov=0`, sniffer 0.0 %).
   With a real controlling receiver the FE-C channel as designed carries **no**
   provenance. Either provenance needs slots other than slot 3, or page 71's
   repeat must yield to it (the three-way fairness the spike did not build), or
   provenance rides on 0x0B only.
2. **0x0B at 12.5 % and 25 %: the head unit was unaffected.** Shares on target,
   no back-to-back provenance pages, no dropouts or held values in the Edge's
   1 s record.
3. **Power-page gap at 1 in 4:** the longest 0x0B power-page gap went from
   0.75 s (off) to 1.00 s in segment 6, which fails the sheet's "no longer than
   the off segments" criterion literally. The Edge recorded every second
   anyway; 1.00 s is the expected worst case for one-in-four plus the 80/81
   common pages.
4. FE-C missed slots: 2 in segment 5 (an off segment), 0 elsewhere.

Not covered by this ride: Zwift's handling of FE-C provenance pages (none were
sent), Zwift's own .fit (discarded), segment lengths of 5 min.
