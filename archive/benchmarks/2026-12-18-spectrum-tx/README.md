# spectrum_tx decode check, 2026-12-18

The nRF54L15 DK ran `radiant/samples/spectrum_tx` in each modulation
(`Nrf_1Mbit`, then `Ble_1Mbit`). A Garmin USB-m stick (serial ending 006)
decoded its frames for every RF channel and payload.

| File | What |
|---|---|
| `scripts/decode_check.py` | Sets `rf`/`pay`/`start` on the board's shell, opens a 16 Hz slave for #0x5EC7 type 0x60, counts decoded broadcasts in 4 s, checks their payload, and reads `stats` |
| `decode_nrf1m.txt` | `Nrf_1Mbit` build (`build/stl15`) |
| `decode_ble1m.txt` | `Ble_1Mbit` build (`build/stl15b`) |

Summary in [radiant/samples/spectrum_tx/README.md](../../../radiant/samples/spectrum_tx/README.md#checked-on-air).
