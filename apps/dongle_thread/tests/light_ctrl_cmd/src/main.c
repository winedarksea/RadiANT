/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Provenance: original work, against apps/dongle_thread/src/light_ctrl_cmd.h.
 *
 * Covers: the commands and their trailing whitespace; mode bounds and
 * malformed numbers; " all" on mode/off only; join's uuid;
 * "sync on|off", exact; topics for this bridge only, lower-case hex only, exact
 * length; the op names the result payload uses.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "light_ctrl_cmd.h"

static int parse(const char *s, struct light_ctrl_req *r)
{
	return light_ctrl_parse(s, strlen(s), r);
}

ZTEST(light_ctrl_cmd, test_commands)
{
	struct light_ctrl_req r;

	zassert_equal(parse("connect", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_CONNECT);
	zassert_equal(parse("off\r\n", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_OFF);
	zassert_equal(parse("disconnect ", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_DISCONNECT);
	zassert_equal(parse("mode 6", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_MODE);
	zassert_equal(r.mode, 6u);
	zassert_equal(parse("mode 63\n", &r), 0);
	zassert_equal(r.mode, 63u);
	zassert_equal(r.op, LIGHT_CTRL_OP_MODE);
	zassert_false(r.all);
	zassert_equal(parse("mode 7 all", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_MODE);
	zassert_equal(r.mode, 7u);
	zassert_true(r.all);
	zassert_equal(parse("off all\n", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_OFF);
	zassert_true(r.all);
	zassert_equal(parse("off", &r), 0);
	zassert_false(r.all, "cleared by each parse");
	zassert_equal(parse("join 0123456789abcdef", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_JOIN);
	zassert_equal(r.main_uuid, 0x0123456789abcdefull);
	zassert_equal(parse("sync off", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_SYNC);
	zassert_false(r.sync_on);
	zassert_equal(parse("sync on\r\n", &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_SYNC);
	zassert_true(r.sync_on);
	zassert_false(r.all);
	zassert_equal(parse("off", &r), 0);
	zassert_false(r.sync_on, "cleared by each parse");
}

ZTEST(light_ctrl_cmd, test_malformed)
{
	static const char *const bad[] = {
		"", "Connect", "connectx", "mode", "mode ", "mode 0", "mode 64",
		"mode 6x", "mode -1", "mode 006", " off", "on",
		"connect all", "disconnect all", "mode all", "all", "off  all",
		"join", "join 0123456789abcde", "join 0123456789ABCDEF",
		"join 0123456789abcdef0", "join 0123456789abcdef all",
		"sync", "sync ", "sync of", "sync offf", "sync On", "sync  on", "Sync on",
		"sync 1", "sync on all", "sync off all", "syncon", " sync on",
	};
	struct light_ctrl_req r;

	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		zassert_equal(parse(bad[i], &r), -EINVAL, "\"%s\"", bad[i]);
	}
	zassert_equal(light_ctrl_parse(NULL, 0u, &r), -EINVAL);
	/* Not NUL-terminated: only `len` bytes count. */
	zassert_equal(light_ctrl_parse("offset", 3u, &r), 0);
	zassert_equal(r.op, LIGHT_CTRL_OP_OFF);
}

ZTEST(light_ctrl_cmd, test_topics)
{
	static const char ok[] = "radiant/radiant0/0123456789abcdef/light/set";
	uint64_t uuid = 0u;
	char t[64];

	zassert_equal(light_ctrl_topic_uuid(ok, strlen(ok), "radiant0", &uuid), 0);
	zassert_equal(uuid, 0x0123456789abcdefull);
	zassert_equal(light_ctrl_topic_uuid(ok, strlen(ok), "radiant1", &uuid), -EINVAL,
		      "another bridge");
	strcpy(t, ok);
	t[17] = 'A'; /* the sink writes lower case */
	zassert_equal(light_ctrl_topic_uuid(t, strlen(t), "radiant0", &uuid), -EINVAL);
	zassert_equal(light_ctrl_topic_uuid(ok, strlen(ok) - 1u, "radiant0", &uuid), -EINVAL);
	strcpy(t, "radiant/radiant0/0123456789abcdef/light/get");
	zassert_equal(light_ctrl_topic_uuid(t, strlen(t), "radiant0", &uuid), -EINVAL);
	strcpy(t, "radiant/radiant0/0123456789abcde/light/set");
	zassert_equal(light_ctrl_topic_uuid(t, strlen(t), "radiant0", &uuid), -EINVAL);
}

ZTEST(light_ctrl_cmd, test_op_names)
{
	zassert_str_equal(light_ctrl_op_name(LIGHT_CTRL_OP_CONNECT), "connect");
	zassert_str_equal(light_ctrl_op_name(LIGHT_CTRL_OP_MODE), "mode");
	zassert_str_equal(light_ctrl_op_name(LIGHT_CTRL_OP_OFF), "off");
	zassert_str_equal(light_ctrl_op_name(LIGHT_CTRL_OP_DISCONNECT), "disconnect");
	zassert_str_equal(light_ctrl_op_name(LIGHT_CTRL_OP_JOIN), "join");
	zassert_str_equal(light_ctrl_op_name(LIGHT_CTRL_OP_SYNC), "sync");
	zassert_str_equal(light_ctrl_op_name(0u), "?");
}

ZTEST_SUITE(light_ctrl_cmd, NULL, NULL, NULL, NULL, NULL);
