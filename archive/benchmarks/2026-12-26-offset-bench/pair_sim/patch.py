"""patch.py <tree>: what the simulation of section 9 changed in radiant/tests/pair_eq: the lever's
control can be chosen, the rear prints when a shift starts, and it looks every 0.2 ms, not every 1."""
import sys
app=sys.argv[1]+"/"
def r(p,pairs):
    s=open(app+p,encoding="utf-8").read()
    for a,b in pairs:
        assert s.count(a)==1,(p,s.count(a),a)
        s=s.replace(a,b)
    open(app+p,"w",encoding="utf-8",newline="\n").write(s)
r("radiant/tests/pair_eq/src/lever.c",[
 ("	uint8_t control = 2u;           /* front harder, then easier */","	uint8_t control = (uint8_t)pair_env(\"PAIR_CTRL\", 2);"),
 ("				control = 3u;   /* the next one is *harder* */","				control = (uint8_t)pair_env(\"PAIR_CTRL\", 2) + 1u;"),
 ("		k_sleep(K_USEC(1000));","		k_sleep(K_USEC(200));"),
])
r("radiant/tests/pair_eq/src/node.c",[
 ("		uint64_t now = pair_now();\n		static uint8_t g_state, g_step;","""		uint64_t now = pair_now();
		static uint8_t g_state, g_step;
		{
			static struct radiant_act_shifting_p1 was1;
			struct radiant_act_shifting_p1 p1;
			uint8_t raw[8];

			radiant_act_shifting_page1_raw(&eq_lock()->core, raw);
			eq_unlock();
			radiant_act_shifting_p1_decode(raw, &p1);
			if ((p1.requested_gear != 0xFFu && p1.requested_gear != was1.requested_gear) ||
			    (p1.shift_count != was1.shift_count && was1.requested_gear == 0xFFu)) {
				printf("R %llu us shift\\n", (unsigned long long)now);
			}
			was1 = p1;
		}"""),
 ("""	       fwd.n.commands, fwd.n.sent, fwd.n.heard, fwd.n.results, fwd.n.refused);
#else""","""	       fwd.n.commands, fwd.n.sent, fwd.n.heard, fwd.n.results, fwd.n.refused);
	{ extern uint32_t cnt_next, cnt_off, cnt_slot; printf("R %u COUNT next_slot %u offset %u on_slot %u\\n", T_MS, cnt_next, cnt_off, cnt_slot); }
#else"""),
])
s=open(app+"radiant/tests/pair_eq/src/node.c",encoding="utf-8").read()
s=s.replace("		k_sleep(K_USEC(1000));","		k_sleep(K_USEC(200));"); open(app+"radiant/tests/pair_eq/src/node.c","w",encoding="utf-8",newline="\n").write(s)
r("radiant/src/radiant_channel.c",[
 ("radiant_time_t radiant_channel_next_slot(uint8_t channel)\n{\n	const struct chan *c;\n","uint32_t cnt_next, cnt_off, cnt_slot;\nradiant_time_t radiant_channel_next_slot(uint8_t channel)\n{\n	const struct chan *c;\n"),
 ("	/* The grid slot plus its fast-beacon offset, if any: added here, never\n","	cnt_next++;\n	/* The grid slot plus its fast-beacon offset, if any: added here, never\n"),
 ("	c = &channels[channel];\n	if (c->state != RADIANT_CH_STATE_TRACKING) {\n		return;\n	}\n\n#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)\n	if (fo_enabled(c)) {","	c = &channels[channel];\n	if (c->state != RADIANT_CH_STATE_TRACKING) {\n		return;\n	}\n	cnt_slot++;\n\n#if defined(CONFIG_RADIANT_FAST_SLOT_OFFSET)\n	if (fo_enabled(c)) {"),
 ("	if (every_of(c) > 1u) {\n		return 0u;\n	}\n	return radiant_fast_offset_us(","	if (every_of(c) > 1u) {\n		return 0u;\n	}\n	{ extern uint32_t cnt_off; cnt_off++; }\n	return radiant_fast_offset_us("),
])
