/* SPDX-License-Identifier: Apache-2.0 */
/*
 * apps/remote, CONFIG_REMOTE_MULTI: what a pod with several pairings has besides
 * main.c, which runs them (rm_multi.h): its routes, and what it learned about its gear
 * changers, in the settings record "rm/route".
 *
 * Provenance: this project's own specification; nothing here derives from
 * sdk-ant or an ANT+ document.
 */
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "rm_app.h"

LOG_MODULE_DECLARE(remote, CONFIG_REMOTE_LOG_LEVEL);

#if defined(CONFIG_REMOTE_SETTINGS)
static struct rm_route_record stored;
static bool stored_have;

int rm_route_set(size_t len, settings_read_cb read_cb, void *cb_arg)
{
	if (len != sizeof(stored)) {
		return -EINVAL;
	}
	stored_have = read_cb(cb_arg, &stored, sizeof(stored)) == (ssize_t)sizeof(stored);
	return stored_have ? 0 : -EIO;
}

const struct rm_route_record *rm_route_stored(void)
{
	return stored_have ? &stored : NULL;
}
#endif

void rm_route_persist(void *user, const struct rm_route_record *r)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMOTE_SETTINGS)
	int rc = settings_save_one("rm/route", r, sizeof(*r));

	if (rc != 0) {
		LOG_ERR("settings: route write failed (%d)", rc);
	}
#else
	ARG_UNUSED(r);
#endif
}
