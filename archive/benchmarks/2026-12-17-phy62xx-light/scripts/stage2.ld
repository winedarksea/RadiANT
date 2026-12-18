MEMORY
{
  low (rwx) : ORIGIN = 0x1fff1838, LENGTH = 0x4000
  hi  (rwx) : ORIGIN = 0x1fffe800, LENGTH = 0x800
}
ENTRY(s2_entry)
SECTIONS {
 .low : { KEEP(*(.vec)) *(.boot) . = ALIGN(4); } > low
 .hi : { _hi_vma = .; *(.text .text.* .rodata .rodata.* .data .data.*) . = ALIGN(4); _hi_end = .; } > hi AT> low
 _hi_lma = LOADADDR(.hi);
 .bss (NOLOAD) : { *(.bss .bss.* COMMON) } > hi
 /DISCARD/ : { *(.ARM.*) *(.comment) }
}
