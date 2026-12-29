/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CH572 / CH570: 240 KB of code flash, run in place, and 12 KB of SRAM
 * (datasheet, tables 2-2 and 2-4). The interrupt table and `.highcode`, what
 * must run while the flash is not readable or be fast, are copied to SRAM.
 * The stack is all SRAM that is left, but for the fault record at the top,
 * which is in the same place in every image. The first 8 KB of flash are the
 * resident loader's: CH572_FLASH_BASE is 0 for it and 0x2000 for an app. The
 * last 4 KB are ch572_store.c's.
 */

ENTRY(_start)

MEMORY
{
	FLASH (rx)  : ORIGIN = CH572_FLASH_BASE, LENGTH = CH572_FLASH_LEN
	RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 12K
}

SECTIONS
{
	.text : {
		KEEP(*(.init))
		KEEP(*(.init.pad))
		*(.text .text.*)
		. = ALIGN(4);
		_ramonce_start = .;
		*(.ramonce)
		. = ALIGN(4);
		_ramonce_end = .;
		_flashcode_start = .;
		*(.flashcode)
		. = ALIGN(4);
		_flashcode_end = .;
		*libCH57xRF.a:rf_ip.o(.highcode)
		*(.rodata .rodata.*)
		*(.srodata .srodata.*)
		. = ALIGN(4);
	} >FLASH

	/* First in SRAM: the interrupt table wants 1 KB alignment. */
	.ramcode : {
		_ramcode_start = .;
		KEEP(*(.vector))
		*(.highcode .highcode.*)
		. = ALIGN(4);
		_ramcode_end = .;
	} >RAM AT>FLASH
	_ramcode_load = LOADADDR(.ramcode);

	.data : {
		. = ALIGN(4);
		_data_start = .;
		*(.data .data.*)
		PROVIDE(__global_pointer$ = . + 0x400);
		*(.sdata .sdata.*)
		. = ALIGN(4);
		_data_end = .;
	} >RAM AT>FLASH
	_data_load = LOADADDR(.data);

	.bss (NOLOAD) : {
		. = ALIGN(4);
		_bss_start = .;
		*(.sbss .sbss.*)
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		_bss_end = .;
	} >RAM

	/* Kept over a reset. */
	.noinit (NOLOAD) : {
		*(.noinit .noinit.*)
		. = ALIGN(16);
		_stack_low = .;
	} >RAM

	/* Code that runs once nothing uses the variables any more, and is copied
	 * over .bss then: off mode of a light with group sync (light/light_chip.c,
	 * light/sdk_highcode.h). Empty in every other image. NOCROSSREFS_TO, below,
	 * stops the link if that code names a variable it lies over. */
	.offcode _bss_start : {
		*(.offcode .offcode.*)
		. = ALIGN(4);
		_offcode_end = .;
	} AT>FLASH
	_offcode_load = LOADADDR(.offcode);

	_fault_record = ORIGIN(RAM) + LENGTH(RAM) - 32;
	_stack_top = _fault_record;

	/DISCARD/ : { *(.eh_frame) *(.eh_frame_hdr) }
}

NOCROSSREFS_TO(.bss .offcode)
ASSERT(ORIGIN(RAM) == ADDR(.ramcode), "the interrupt table is not at the start of SRAM")
ASSERT(_flashcode_end - _flashcode_start <= 400, "CH572_FLASH_ROOM")
ASSERT(_offcode_end <= _bss_end, "off mode's code is longer than .bss")
ASSERT(_ramonce_end - _ramonce_start <= 256, "ch572_board.c copies 256 bytes")
/* An image that has measured its own (ch572_stack_unused()) may ask for less. */
ASSERT(_stack_top - _stack_low >= (DEFINED(CH572_STACK_MIN) ? CH572_STACK_MIN : 2048),
       "too little SRAM left for the stack")
