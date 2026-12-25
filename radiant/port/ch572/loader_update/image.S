/* SPDX-License-Identifier: Apache-2.0 */
	.section .rodata.loader, "a", @progbits
	.align 2
	.global new_loader
new_loader:
	.incbin LOADER_BIN
	.balign 4, 0xff
	.global new_loader_end
new_loader_end:
