/* SPDX-License-Identifier: Apache-2.0 */
/* The RAM loader's stage 2, linked to run where an image's console `L` puts
 * it (phy62xx_loader.ld). Code and constants only: no data, no zeroed data. */
INCLUDE phy62xx_loader.ld

MEMORY
{
	win (rwx) : ORIGIN = 0x1ffffa00, LENGTH = 0x200
}

ENTRY(s2_entry)

SECTIONS
{
	.text : {
		KEEP(*(.vec))
		*(.text .text.*)
		*(.rodata .rodata.*)
		. = ALIGN(4);
	} > win
	.data : { *(.data .data.* .bss .bss.* COMMON) } > win
	ASSERT(SIZEOF(.data) == 0, "stage2: no variables outside the stack")
	ASSERT(ADDR(.text) == phy62xx_loader_window, "stage2.ld and phy62xx_loader.ld disagree")
	ASSERT(SIZEOF(.text) <= PHY62XX_LOADER_SIZE, "stage2: larger than the window")
	/DISCARD/ : { *(.ARM.*) *(.comment) }
}
