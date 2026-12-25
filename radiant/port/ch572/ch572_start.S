/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CH572 start-up. The core stays in machine mode. Its hardware register
 * stacking is off, so handlers are GCC's plain __attribute__((interrupt)).
 */

#define CH572_APP_MAGIC 0x50504152 /* ch572_board.h */
#define CSR_CORECFGR 0xBC0 /* datasheet 3.4.2 */
#define CSR_INTSYSCR 0x804

	.section .init, "ax", @progbits
	.global _start
_start:
#ifdef CH572_IS_LOADER
	/* Whether to stay, before anything of an app's SRAM is touched. Uses only
	 * the stack, whose top part no app keeps anything in. */
	csrw mstatus, zero
	la sp, _stack_top
	call ch572_loader_decide
#else
	/* What the loader looks for, CH572_APP_MAGIC, 4 bytes in. */
	.option push
	.option norvc
	j 1f
	.option pop
	.word CH572_APP_MAGIC
1:
#endif
	/* A reset leaves interrupts off; make sure of it. */
	csrw mstatus, zero
	.option push
	.option norelax
	la gp, __global_pointer$
	.option pop
	la sp, _stack_top

	la a0, _ramcode_load
	la a1, _ramcode_start
	la a2, _ramcode_end
	jal t0, copy
	la a0, _data_load
	la a1, _data_start
	la a2, _data_end
	jal t0, copy

	la a1, _bss_start
	la a2, _bss_end
	li a3, 0
	jal t0, fill
	/* The stack, painted: ch572_stack_unused(). */
	la a1, _stack_low
	mv a2, sp
	li a3, 0x5AA55AA5
	jal t0, fill

	/* Prefetch, jump acceleration, the 128-byte instruction cache, and CSR
	 * 0x800 as the interrupt switch, which the SDK's macros use. WCH's own
	 * start-up leaves the cache off: a loop then costs 23 times as much. */
	li t1, 0x2D
	csrw CSR_CORECFGR, t1
	/* Nesting on, two levels; no hardware stacking. */
	li t1, 0x6
	csrw CSR_INTSYSCR, t1
	/* Vectored, the table holding addresses. */
	la t1, ch572_vectors
	ori t1, t1, 3
	csrw mtvec, t1
	/* Machine mode, interrupts on. */
	li t1, 0x1888
	csrw mstatus, t1
	call main
1:	j 1b

copy:
	bgeu a1, a2, 2f
	lw t1, 0(a0)
	sw t1, 0(a1)
	addi a0, a0, 4
	addi a1, a1, 4
	j copy
2:	jr t0

fill:
	bgeu a1, a2, 2f
	sw a3, 0(a1)
	addi a1, a1, 4
	j fill
2:	jr t0

	.macro vec name
	.weak \name
	.set \name, ch572_trap
	.word \name
	.endm

	.section .vector, "a", @progbits
	.align 2
	.global ch572_vectors
ch572_vectors:
	.word 0
	.word 0
	vec NMI_Handler
	.word ch572_trap        /* 3: exceptions */
	.word 0
	.word ch572_trap        /* 5: ecall, machine mode */
	.word 0
	.word 0
	.word ch572_trap        /* 8: ecall, user mode */
	.word ch572_trap        /* 9: breakpoint */
	.word 0
	.word 0
	vec SysTick_Handler     /* 12 */
	.word 0
	vec SWI_Handler         /* 14 */
	.word 0
	.word 0
	vec GPIOA_IRQHandler    /* 17 */
	.word 0
	vec SPI_IRQHandler      /* 19 */
	vec BB_IRQHandler       /* 20 */
	vec LLE_IRQHandler      /* 21 */
	vec USB_IRQHandler      /* 22 */
	.word 0
	vec TMR_IRQHandler      /* 24 */
	.word 0
	.word 0
	vec UART_IRQHandler     /* 27 */
	vec RTC_IRQHandler      /* 28 */
	vec CMP_IRQHandler      /* 29 */
	vec I2C_IRQHandler      /* 30 */
	vec PWMX_IRQHandler     /* 31 */
	.word 0
	vec KEYSCAN_IRQHandler  /* 33 */
	vec ENCODER_IRQHandler  /* 34 */
	vec WDOG_BAT_IRQHandler /* 35 */

	/* Anything unexpected: what and where, then a reset (ch572_board.c). */
	.section .text.ch572_trap, "ax", @progbits
	.global ch572_trap
ch572_trap:
	csrr a0, mcause
	csrr a1, mepc
	csrr a2, mtval
	mv a3, sp
	mv a4, ra
	la sp, _stack_top
	j ch572_fault
