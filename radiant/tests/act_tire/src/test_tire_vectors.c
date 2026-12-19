/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The tire's byte vectors (tools/gen_ecomp_kind_vectors.py tire's tire_vectors.h, from
 * tests/vectors/ecomp/tire.json and the reference model): pages 1-4
 * encoded from their fields and decoded back, the Control Point's
 * SET_PRESSURE through the common decoder with the tire's layout, the
 * reference devices' declarations 16-19 and Feature bits, and Tire Data
 * (the GATT value) both ways.
 */
#include <string.h>

#include <zephyr/ztest.h>

#include <radiant/radiant_act_tire.h>

#include "fixture.h"
#include "tire_vectors.h"

static void page_vector(const struct tv_page *v)
{
	uint8_t out[8];

	switch (v->page) {
	case 1: {
		struct radiant_act_tire_p1 p = {
			.seq = v->f[0], .activity = v->f[1],
			.pressure = v->f[2], .target = v->f[3],
			.validity = v->f[4], .target_set = v->f[5],
			.fault = v->f[6], .locked = v->f[7], .mode = v->f[8],
		};
		struct radiant_act_tire_p1 d;

		radiant_act_tire_p1_encode(&p, out);
		zassert_mem_equal(out, v->hex, 8, "%s", v->name);
		zassert_ok(radiant_act_tire_p1_decode(v->hex, &d), "%s",
			   v->name);
		zassert_equal(d.seq, p.seq, "%s", v->name);
		zassert_equal(d.activity, p.activity, "%s", v->name);
		zassert_equal(d.pressure, p.pressure, "%s", v->name);
		zassert_equal(d.target, p.target, "%s", v->name);
		zassert_equal(d.validity, p.validity, "%s", v->name);
		zassert_equal(d.target_set, p.target_set, "%s", v->name);
		zassert_equal(d.fault, p.fault, "%s", v->name);
		zassert_equal(d.locked, p.locked, "%s", v->name);
		zassert_equal(d.mode, p.mode, "%s", v->name);
		break;
	}
	case 2: {
		struct radiant_act_tire_p2 p = {
			.seq = v->f[0], .source = v->f[1],
			.verified = v->f[2], .verified_age = v->f[3],
			.last_state = v->f[4], .last_slot = v->f[5],
			.limits_set = v->f[6], .measurement_age = v->f[7],
		};
		struct radiant_act_tire_p2 d;

		radiant_act_tire_p2_encode(&p, out);
		zassert_mem_equal(out, v->hex, 8, "%s", v->name);
		zassert_ok(radiant_act_tire_p2_decode(v->hex, &d), "%s",
			   v->name);
		zassert_equal(d.seq, p.seq, "%s", v->name);
		zassert_equal(d.source, p.source, "%s", v->name);
		zassert_equal(d.verified, p.verified, "%s", v->name);
		zassert_equal(d.verified_age, p.verified_age, "%s", v->name);
		zassert_equal(d.last_state, p.last_state, "%s", v->name);
		zassert_equal(d.last_slot, p.last_slot, "%s", v->name);
		zassert_equal(d.limits_set, p.limits_set, "%s", v->name);
		zassert_equal(d.measurement_age, p.measurement_age, "%s",
			      v->name);
		break;
	}
	case 3: {
		struct radiant_act_tire_p3 p = {
			.seq = v->f[0], .floor = v->f[1], .ceiling = v->f[2],
			.tolerance = v->f[3],
		};
		struct radiant_act_tire_p3 d;

		radiant_act_tire_p3_encode(&p, out);
		zassert_mem_equal(out, v->hex, 8, "%s", v->name);
		zassert_ok(radiant_act_tire_p3_decode(v->hex, &d), "%s",
			   v->name);
		zassert_equal(d.seq, p.seq, "%s", v->name);
		zassert_equal(d.floor, p.floor, "%s", v->name);
		zassert_equal(d.ceiling, p.ceiling, "%s", v->name);
		zassert_equal(d.tolerance, p.tolerance, "%s", v->name);
		break;
	}
	case 4: {
		struct radiant_act_tire_p4 p = {
			.seq = v->f[0], .level = v->f[1],
			.reservoir_pressure = v->f[2], .cartridges = v->f[3],
			.capacity = v->f[4],
		};
		struct radiant_act_tire_p4 d;

		radiant_act_tire_p4_encode(&p, out);
		zassert_mem_equal(out, v->hex, 8, "%s", v->name);
		zassert_ok(radiant_act_tire_p4_decode(v->hex, &d), "%s",
			   v->name);
		zassert_equal(d.seq, p.seq, "%s", v->name);
		zassert_equal(d.level, p.level, "%s", v->name);
		zassert_equal(d.reservoir_pressure, p.reservoir_pressure, "%s",
			      v->name);
		zassert_equal(d.cartridges, p.cartridges, "%s", v->name);
		zassert_equal(d.capacity, p.capacity, "%s", v->name);
		break;
	}
	default:
		zassert_unreachable("page %u", v->page);
	}
}

ZTEST(tire_vectors, test_pages)
{
	for (size_t i = 0; i < ARRAY_SIZE(tv_pages); i++) {
		page_vector(&tv_pages[i]);
	}
	/* a page of another number is not a tire page */
	{
		uint8_t raw[8] = { 5, 0, 0, 0, 0, 0, 0, 0 };
		struct radiant_act_tire_p1 p;

		zassert_not_equal(radiant_act_tire_p1_decode(raw, &p), 0);
	}
}

ZTEST(tire_vectors, test_control_point)
{
	const struct radiant_act_layout *l = radiant_act_tire_ops.kind_layouts[0];

	for (size_t i = 0; i < ARRAY_SIZE(tv_cps); i++) {
		const struct tv_cp *v = &tv_cps[i];
		struct radiant_act_fields f;
		uint8_t body[4] = { v->opcode, (uint8_t)v->target,
				    (uint8_t)(v->target >> 8),
				    (uint8_t)v->reason };

		/* encode: the opcode, the target LE, the optional reason */
		zassert_equal(v->reason < 0 ? 3 : 4, v->n, "%s", v->name);
		zassert_mem_equal(body, v->hex, v->n, "%s", v->name);
		/* decode, on both bindings */
		for (int radiant = 0; radiant < 2; radiant++) {
			zassert_ok(radiant_act_body_decode(v->hex, v->n,
							   radiant != 0, l,
							   NULL, NULL, &f),
				   "%s", v->name);
			zassert_equal(f.opcode, v->opcode, "%s", v->name);
			zassert_false(f.incomplete, "%s", v->name);
			zassert_false(f.no_layout, "%s", v->name);
			zassert_equal(f.p[0], v->target, "%s", v->name);
			zassert_equal(f.reason,
				      v->reason < 0 ? 0xFF : (uint8_t)v->reason,
				      "%s", v->name);
		}
	}
	/* a SET_PRESSURE without its target is incomplete */
	{
		static const uint8_t short_body[] = { 0x10, 0x60 };
		struct radiant_act_fields f;

		(void)radiant_act_body_decode(short_body, sizeof(short_body),
					      false, l, NULL, NULL, &f);
		zassert_true(f.incomplete);
	}
}

ZTEST(tire_vectors, test_declarations_and_features)
{
	for (size_t i = 0; i < ARRAY_SIZE(tv_decls); i++) {
		const struct tv_decl *v = &tv_decls[i];

		tf_init(v->device, NULL);
		zassert_equal(tf.cfg.features, v->features,
			      "device %u: features 0x%08X, want 0x%08X",
			      v->device, tf.cfg.features, v->features);
		for (uint8_t k = 0; k < v->n; k++) {
			uint8_t out[8];

			zassert_true(radiant_act_tire_ops.declaration(&tf.core,
								      k, out));
			zassert_mem_equal(out, v->hex[k], 8, "device %u "
					  "declaration %u", v->device, 16 + k);
		}
		{
			uint8_t out[8];

			zassert_false(radiant_act_tire_ops.declaration(
				&tf.core, v->n, out));
		}
	}
}

ZTEST(tire_vectors, test_tire_data)
{
	for (size_t i = 0; i < ARRAY_SIZE(tv_datas); i++) {
		const struct tv_data *v = &tv_datas[i];
		struct radiant_act_tire_data d = {
			.flags = v->f[0], .activity = v->f[1],
			.pressure = v->f[2], .target = v->f[3],
			.status = v->f[4], .source = v->f[5],
			.verified = v->f[6], .verified_age = v->f[7],
			.last_procedure = v->f[8], .limits = v->f[9],
			.measurement_age = v->f[10], .floor = v->f[11],
			.ceiling = v->f[12], .tolerance = v->f[13],
		};
		struct radiant_act_tire_data back;
		uint8_t out[32];

		zassert_equal(radiant_act_tire_data_encode(&d, out,
							   sizeof(out)),
			      v->n, "%s", v->name);
		zassert_mem_equal(out, v->hex, v->n, "%s", v->name);
		zassert_equal(radiant_act_tire_data_decode(v->hex, v->n, &back),
			      v->n, "%s", v->name);
		zassert_equal(radiant_act_tire_data_encode(&back, out,
							   sizeof(out)),
			      v->n, "%s", v->name);
		zassert_mem_equal(out, v->hex, v->n, "%s", v->name);
		zassert_equal(back.pressure, d.pressure, "%s", v->name);
		zassert_equal(back.tolerance, d.tolerance, "%s", v->name);
		zassert_true(radiant_act_tire_data_encode(&d, out, 20) < 0);
		zassert_true(radiant_act_tire_data_decode(v->hex, 20, &back) <
			     0);
	}
	/* the reference devices at rest, as the model reads them */
	for (uint8_t dev = 5; dev <= 7; dev++) {
		uint8_t out[32];

		tf_init(dev, NULL);
		zassert_equal(radiant_act_tire_data(&tf.core, out,
						    sizeof(out)),
			      21);
		zassert_mem_equal(out, tv_datas[dev - 5].hex, 21, "device %u",
				  dev);
	}
}

ZTEST_SUITE(tire_vectors, NULL, NULL, NULL, NULL, NULL);
