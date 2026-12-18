set -e; cd "$(dirname "$0")"
S=${PHY62XX_SDK_DIR:?set PHY62XX_SDK_DIR}; G=${ARM_GCC_PREFIX:-arm-none-eabi-}; G=${G%-}
$G-gcc -mcpu=cortex-m0 -mthumb -Os -std=gnu11 -ffreestanding -nostdlib -nostartfiles -Wall -D__GCC -DARMCM0 -DPHY_MCU_TYPE=MCU_BUMBEE_M0 \
  -I$S/components/inc -I$S/components/arch/cm0 -I$S/misc -I$S/misc/CMSIS/include -I$S/misc/CMSIS/device/phyplus \
  -T stage2.ld stage2.c -o stage2.elf
$G-objcopy -O binary -j .low -j .hi stage2.elf stage2.bin; $G-size -A stage2.elf | head -6; ls -l stage2.bin
