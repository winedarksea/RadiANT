/* SPDX-License-Identifier: Apache-2.0 */
/* Provenance: clean-room. Latency samples and percentiles for the spike. */
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "act.h"

#define MAX_SAMPLES 4000u

static uint32_t samples[MAX_SAMPLES];   /* microseconds */
static uint32_t n_samples;
static uint32_t n_ok, n_lost, n_dup, n_late, n_badtag;
static struct k_spinlock lock;

void stats_reset(void)
{
	k_spinlock_key_t k = k_spin_lock(&lock);

	n_samples = n_ok = n_lost = n_dup = n_late = n_badtag = 0u;
	k_spin_unlock(&lock, k);
}

void stats_add(uint32_t lat_us)
{
	k_spinlock_key_t k = k_spin_lock(&lock);

	n_ok++;
	if (n_samples < MAX_SAMPLES) {
		samples[n_samples++] = lat_us;
	}
	k_spin_unlock(&lock, k);
}

void stats_lost(void)
{
	k_spinlock_key_t k = k_spin_lock(&lock);

	n_lost++;
	k_spin_unlock(&lock, k);
}

void stats_note(const char *what)
{
	k_spinlock_key_t k = k_spin_lock(&lock);

	if (strcmp(what, "dup") == 0) {
		n_dup++;
	} else if (strcmp(what, "late") == 0) {
		n_late++;
	} else {
		n_badtag++;
	}
	k_spin_unlock(&lock, k);
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return (x > y) - (x < y);
}

static uint32_t sorted[MAX_SAMPLES];

static uint32_t pct(uint32_t n, uint32_t p)
{
	/* nearest rank */
	uint32_t r = (p * n + 99u) / 100u;

	return sorted[(r == 0u) ? 0u : r - 1u];
}

void stats_print(const struct shell *sh)
{
	uint32_t n;
	uint64_t sum = 0u;

	k_spinlock_key_t k = k_spin_lock(&lock);

	n = n_samples;
	memcpy(sorted, samples, n * sizeof(sorted[0]));
	k_spin_unlock(&lock, k);
	qsort(sorted, n, sizeof(sorted[0]), cmp_u32);
	for (uint32_t i = 0; i < n; i++) {
		sum += sorted[i];
	}
	if (n == 0u) {
		shell_print(sh, "STATS ok=%u lost=%u dup=%u late=%u badtag=%u",
			    n_ok, n_lost, n_dup, n_late, n_badtag);
		return;
	}
	shell_print(sh, "STATS ok=%u lost=%u dup=%u late=%u badtag=%u "
		    "min=%u p50=%u p95=%u p99=%u max=%u mean=%u (us)",
		    n_ok, n_lost, n_dup, n_late, n_badtag, sorted[0], pct(n, 50),
		    pct(n, 95), pct(n, 99), sorted[n - 1u], (uint32_t)(sum / n));
}

void stats_dump(const struct shell *sh)
{
	uint32_t n = n_samples;

	shell_print(sh, "DUMP %u", n);
	for (uint32_t i = 0; i < n; i += 10u) {
		char line[128];
		int off = 0;

		for (uint32_t j = i; j < n && j < i + 10u; j++) {
			off += snprintk(&line[off], sizeof(line) - off, "%u,", samples[j]);
		}
		shell_print(sh, "D %s", line);
	}
	shell_print(sh, "DUMP END");
}
