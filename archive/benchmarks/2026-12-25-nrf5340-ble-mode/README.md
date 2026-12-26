# nRF5340 network core in `Ble_1Mbit`, a quick check (2026-12-25)

Behind the nRF5340 line of [ADR 0032](../../../docs/decisions.md#adr-0032). An nRF5340 DK sent a heart rate at 4 Hz, a
Garmin USB-m close by received it. Two images differed only in `CONFIG_RADIANT_NRF_TX_BLE_1MBIT` (`y`, `n`), flashed
in the order y, n, n, y. Script: `n53.py`, 60 s at each power; level 3 is 0 dBm, level 0 is -20 dBm.

| Run | 0 dBm, heard | -20 dBm, heard |
|---|---:|---:|
| y | 244 of 244 | 241 of 244 |
| n | 244 of 244 | 241 of 244 |
| n | 244 of 244 | 240 of 244 |
| y | 244 of 244 | 244 of 244 |

No message was recorded one by one, only these totals. Too few were lost to say which mode is better; the check shows
that a stock stick decodes the network core's frames in both.
