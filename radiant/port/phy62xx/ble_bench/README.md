# ble_bench: when does this chip answer?

**Status:** both images build. Neither has been run.

A Bluetooth answer must start 150 µs after the packet before it ends, give or
take 2 µs. A radio that misses this cannot hold a connection. The Bluetooth
trainer ([`../trainer_ble/`](../trainer_ble/)) places its answers by times taken
from the maker's SDK, and only a second radio can say whether they are right.

Two boards measure it:

- **The PB-03F runs `ble_bench`**, two advertisers on channel 37 that take turns.
  `D2:41:44:52:00:01` answers as the trainer does: the radio's interrupt checks
  the packet, and the radio is started at a set time. For
  `D2:41:44:52:00:02` the radio answers by itself, in the mode the SDK calls RTX.
- **An nRF52 DK (nRF52832) runs [`timer/`](timer/)**. It sends a scan request to
  every advertiser it hears on that channel and times the answer with its 16 MHz
  timer. The radio's events drive that timer, so the processor's speed is not in
  the result. The timer is written for the nRF52832's registers: the nRF5340 and
  nRF54L15 kits cannot run it.

## Build

```sh
cmake -G Ninja -B build/ble_bench -DPHY62XX_SDK_DIR=<SDK> \
      -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
      -DARM_GCC_PREFIX=arm-none-eabi- radiant/port/phy62xx/ble_bench
cmake --build build/ble_bench
west build -b nrf52dk/nrf52832 -d build/ble_timer radiant/port/phy62xx/ble_bench/timer
```

## Run

The PB-03F needs an image in flash that has the RAM loader: a light with its
console, or the [ANT+ trainer](../README.md#the-trainers).

1. Flash `timer` to the nRF52 DK and open its console (115200). Every 5 s it
   prints a line for each advertiser: how often it was asked, how often it
   answered, and the shortest, mean and longest gap in µs.
2. **Check the ruler first.** An ordinary Bluetooth device nearby, or another
   board with a Zephyr Bluetooth sample that can be scanned, must read
   150 ± 2. If it does not, stop: the timer is wrong.
3. Load the bench, with the boards about a metre apart:

   ```sh
   python radiant/port/phy62xx/loader/ramload.py COM18 build/ble_bench/ble_bench.elf \
       --stage2 build/ble_bench/phy62xx_stage2.bin --watch 5
   ```

4. Read both rows after at least 1000 answers each. `ble_bench` prints its own
   side with `s`. `late` counts answers that were ready too late to send.
   `think` is the longest time an answer took to make, in quarter µs.

| What the rows show | What to do |
|---|---|
| `:01` has a steady gap that is not 150 | `I <n>` on the bench moves its answers by n quarter µs. Find the value that gives 150.0, and take n / 4 off `BLE_EXTRA_US` in [`../ble/ble_radio.h`](../ble/ble_radio.h). Not `BLE_SETTLE_US`: the radio is set to that one too, so a change of it cancels out |
| `:01` never answers, and `late` stays 0 | Its answers may be so far off that the timer misses them. It hears gaps from about 40 to 450 µs. Try `I -160` to `I 160` in steps of 40 |
| `:01` has a mean of 150, but gaps outside 148 to 152 | The software answer is not steady enough. Use the radio's own |
| `:02` has a steady gap | `H <us>` sets its interval register (54 at the start). This is the way out if `:01` fails |

**Pass:** at least 1000 answers of `:01`, none outside 148 to 152, `late` 0.
The trainer can then be tried with a phone. The timer reads the trainer too, as
one more row.

The gap is measured from the request's last bit to the answer's first. It rests
on two delays of the nRF52832's radio, 0.6 µs when sending and 9.4 µs when
receiving, which are the ones Zephyr's Bluetooth controller uses.
