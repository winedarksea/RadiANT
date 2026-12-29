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
 *             does), then the ROM's own data up to 0x1fff1838. An image that
 *             asks for it (PHY62XX_ROM_RAM) has zeroed data in the two
 *             parts only the ROM's Bluetooth link layer uses (README.md)
 * 0x1fff1838  this image: code, constants, data, zeroed data
 *   ...
 * 0x20000000  the top of SRAM: the stack grows down from here into what
 *             the image leaves, at least PHY62XX_STACK_MIN (the SDK's own
 *             layout uses SRAM to its top the same way). Interrupts share
 *             it; phy62xx_stack_unused() reports what was never touched.
 *
 * The RAM loader's window (loader/phy62xx_loader.ld) is 512 bytes inside
 * the stack's guaranteed 2 KB, used only while the image is quiet (`L`).
 *
 * The ROM's functions are named in a second, generated linker script from
 * the SDK's misc/bb_rom_sym_m0.gcc, every one as PROVIDE(): it only names
 * what this image uses and does not define itself (CMakeLists.txt).
 */

INCLUDE phy62xx_loader.ld

MEMORY
{
	jt  (rw)  : ORIGIN = 0x1fff0000, LENGTH = 0x400
	/* The ROM's Bluetooth link layer data (syncInfo to g_llResolvinglist, then
	 * g_llPduLen to the end), without g_pmCounters between them: ll_hw_*
	 * counts in that. */
	rom1 (rw) : ORIGIN = 0x1fff0b88, LENGTH = DEFINED(PHY62XX_ROM_RAM) ? 0x474 : 0
	rom2 (rw) : ORIGIN = 0x1fff1088, LENGTH = DEFINED(PHY62XX_ROM_RAM) ? 0x7b0 : 0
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

	/* With --enable-non-contiguous-regions a variable that does not fit one
	 * of these goes on to the next. The largest are named first, so that the
	 * small ones fill what is left (a name that is not there costs nothing). */
	.bss_rom1 (NOLOAD) : {
		_sbss_rom1 = .;
		*(.bss.g.lto_priv.* .bss.api_search)
		*(.bss .bss.* COMMON)
	} > rom1
	_ebss_rom1 = ALIGN(4);
	.bss_rom2 (NOLOAD) : {
		_sbss_rom2 = .;
		*(.bss.api_xfer .bss.s .bss.channels .bss.ring)
		*(.bss .bss.* COMMON)
	} > rom2
	_ebss_rom2 = ALIGN(4);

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
	/* The loader's window: above everything the image holds, with 1 KB of
	 * stack above it for the frames live while it is taken. */
	ASSERT(_ebss <= phy62xx_loader_window,
	       "phy62xx.ld: the image reaches the RAM loader's window")
	ASSERT(phy62xx_loader_window + PHY62XX_LOADER_SIZE + 1024 <= _stack_top,
	       "phy62xx.ld: less than 1 KB of stack above the RAM loader's window")

	/DISCARD/ : { *(.ARM.*) *(.comment) }
}
