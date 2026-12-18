/* SPDX-License-Identifier: Apache-2.0 */
/*
 * phy62xx.ld - a PHY62xx (PHY6222/6252) image that runs wholly from SRAM.
 *
 * The boot ROM copies each segment of the flash image to its load address
 * and starts the first one: two words, [stack top, entry], as .vectors
 * below. Running from SRAM keeps the flash cache out of the radio's timing.
 *
 * 0x1fff0000  the jump table the ROM dispatches interrupts through (.jt)
 * 0x1fff0400  the ROM's configuration table (zeroed at start, as the SDK
 *             does), then the ROM's own data up to 0x1fff1838
 * 0x1fff1838  this image: code, constants, data, zeroed data
 *   ...
 * 0x20000000  the top of SRAM: the stack grows down from here into what
 *             the image leaves, at least PHY62XX_STACK_MIN (the SDK's own
 *             layout uses SRAM to its top the same way). Interrupts share
 *             it; phy62xx_stack_unused() reports what was never touched.
 *
 * The ROM's functions are named in a second, generated linker script from
 * the SDK's misc/bb_rom_sym_m0.gcc, every one as PROVIDE(): it only names
 * what this image uses and does not define itself (CMakeLists.txt).
 */

MEMORY
{
	jt  (rw)  : ORIGIN = 0x1fff0000, LENGTH = 0x400
	ram (rwx) : ORIGIN = 0x1fff1838, LENGTH = 0x20000000 - 0x1fff1838
}

ENTRY(phy62xx_start)

SECTIONS
{
	.jt : { KEEP(*(.jt)) } > jt

	.text : {
		KEEP(*(.vectors))
		*(.text .text.*)
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} > ram

	.data : {
		*(.data .data.*)
		. = ALIGN(4);
	} > ram

	.bss (NOLOAD) : {
		_sbss = .;
		*(.bss .bss.* COMMON)
		. = ALIGN(4);
		_ebss = .;
	} > ram

	_stack_top = 0x20000000;
	PHY62XX_STACK_MIN = 2048;
	ASSERT(_ebss + PHY62XX_STACK_MIN <= _stack_top,
	       "phy62xx.ld: less than PHY62XX_STACK_MIN of SRAM is left for the stack")

	/DISCARD/ : { *(.ARM.*) *(.comment) }
}
