/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx_loader.ld - where the RAM loader's stage 2 runs (loader/README.md).
 * Included by phy62xx.ld (the image that takes it, console `L`) and by
 * stage2.ld (the stage 2 itself), so the two cannot disagree.
 *
 * 512 bytes in the middle of the 2 KB of stack that phy62xx.ld guarantees
 * every image (PHY62XX_STACK_MIN): nothing is reserved for it. The image
 * takes the stage 2 only once its radio is quiet, from its main loop, when
 * its live frames are a few hundred bytes at the top of the stack, 1 KB
 * above the window. The images that stage 2 loads end below the window: their
 * .text and .data must, by the same 2 KB floor.
 */
phy62xx_loader_window = 0x1ffffa00;
PHY62XX_LOADER_SIZE = 0x200;
