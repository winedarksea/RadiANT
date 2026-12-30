/* SPDX-License-Identifier: Apache-2.0 */
/*
 * radiant_port_stack.h - how much of a painted stack was never used.
 *
 * For a bare-metal port whose stack grows down towards its variables with
 * nothing between them. The start code fills the stack with a word; what still
 * holds it was not written since.
 */

#ifndef RADIANT_PORT_STACK_H_
#define RADIANT_PORT_STACK_H_

#include <stdbool.h>
#include <stdint.h>

/* A main loop looks at this many words at the stack's end. If one is not paint any
 * more, the stack may have run over the variables below it, and the port resets
 * the chip. More than one, because a function may leave parts of its frame
 * unwritten: 64 bytes in a row of them still pass unseen. */
#define RADIANT_PORT_STACK_GUARD 16u

/* The words from `low` up that still hold `paint`; at most `words` are looked at. */
static inline uint32_t radiant_port_stack_painted(const uint32_t *low, uint32_t words,
						  uint32_t paint)
{
	const volatile uint32_t *p = low;
	uint32_t n = 0u;

	while (n < words && p[n] == paint) {
		n++;
	}
	return n;
}

/* Whether the port must reset the chip: less of the guard than all of it is still
 * `painted`, and the image has run for `grace` or longer (in the unit of `ran`). */
static inline bool radiant_port_stack_spent(uint32_t painted, uint32_t ran, uint32_t grace)
{
	return painted < RADIANT_PORT_STACK_GUARD && ran >= grace;
}

#endif /* RADIANT_PORT_STACK_H_ */
