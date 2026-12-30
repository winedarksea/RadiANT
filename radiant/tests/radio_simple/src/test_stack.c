/* SPDX-License-Identifier: Apache-2.0 */
/* radiant_port_stack.h: how a bare-metal port sees that its stack was used up. */

#include <stdint.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_port_stack.h>

#define PAINT 0x5AA55AA5u
#define WORDS 64u
#define GUARD RADIANT_PORT_STACK_GUARD

/* [0] is the last variable under the stack, stack[0] the stack's lowest word. */
static uint32_t ram[1u + WORDS];
static uint32_t *const stack = &ram[1];

static void before(void *f)
{
	ARG_UNUSED(f);
	ram[0] = 0u;
	for (uint32_t i = 0u; i < WORDS; i++) {
		stack[i] = PAINT;
	}
}

static uint32_t guard(void)
{
	return radiant_port_stack_painted(stack, GUARD, PAINT);
}

/* Used down to the guard and no further: nothing to report. */
ZTEST(port_stack, test_guard_whole)
{
	for (uint32_t i = GUARD; i < WORDS; i++) {
		stack[i] = i;
	}
	zassert_equal(guard(), GUARD);
	zassert_equal(radiant_port_stack_painted(stack, WORDS, PAINT), GUARD);
}

/* Any one word of the guard is enough: a frame need not write all of its own. */
ZTEST(port_stack, test_any_word_of_the_guard)
{
	for (uint32_t i = 0u; i < GUARD; i++) {
		before(NULL);
		stack[i] = 0u;
		zassert_not_equal(guard(), GUARD, "word %u", i);
	}
}

/* A reset needs both: a guard written to, and the grace over. */
ZTEST(port_stack, test_spent_after_the_grace)
{
	zassert_false(radiant_port_stack_spent(guard(), 0u, 0u));
	zassert_false(radiant_port_stack_spent(guard(), 1000u, 100u));
	stack[GUARD] = 0u;
	zassert_false(radiant_port_stack_spent(guard(), 1000u, 100u));
	stack[GUARD - 1u] = 0u;
	zassert_true(radiant_port_stack_spent(guard(), 0u, 0u));
	zassert_false(radiant_port_stack_spent(guard(), 99u, 100u));
	zassert_true(radiant_port_stack_spent(guard(), 100u, 100u));
	zassert_true(radiant_port_stack_spent(guard(), UINT32_MAX, 100u));
}

/* Never looks outside the words it was given. */
ZTEST(port_stack, test_stays_inside)
{
	zassert_equal(radiant_port_stack_painted(stack, WORDS, PAINT), WORDS);
	zassert_equal(radiant_port_stack_painted(stack, 0u, PAINT), 0u);
	ram[0] = PAINT;
	stack[0] = 0u;
	zassert_equal(radiant_port_stack_painted(stack, WORDS, PAINT), 0u);
}

ZTEST_SUITE(port_stack, NULL, NULL, before, NULL, NULL);
