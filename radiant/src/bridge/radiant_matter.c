/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * P7 - the Matter plane. See radiant_matter.h for what this is and is not.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>

#include <radiant/radiant_matter.h>
#include <radiant/radiant_light_adapter.h>
#include <radiant/radiant_profile_light.h>

/* Fixed level, no Kconfig symbol - nothing in src/bridge carries its own
 * configuration. */
LOG_MODULE_REGISTER(radiant_matter, LOG_LEVEL_INF);

/* ---------------------------------------------------------------------------
 * The table - docs/radiant-bridge.md section 8.1, one row per line of it
 * ---------------------------------------------------------------------------
 */

static const struct radiant_matter_type_map type_map[] = {
	{
		/* Occupancy: a stretch (section 8.2), but it's the row that
		 * surfaces the four derived booleans of section 6. */
		.field_type = RADIANT_FIELD_OCCUPANCY,
		.device_type = RADIANT_MATTER_DEVTYPE_OCCUPANCY_SENSOR,
		.cluster = RADIANT_MATTER_CLUSTER_OCCUPANCY_SENSING,
		.attribute = RADIANT_MATTER_ATTR_OCCUPANCY,
		.mul = 1, .div = 1, .offset = 0,
		/* ON CHANGE ONLY. The value is one bit; anything else would be
		 * a threshold on a boolean. radiant_rules.c publishes each
		 * derived boolean once when its input is first heard (so the
		 * endpoint exists, reading `false`) and then on change, so
		 * this is belt-and-braces against a second producer.
		 *
		 * NO HEARTBEAT IS NEEDED HERE, AND IN PRACTICE NONE FIRES. The
		 * CHIP attribute holds the last value written, and the shadow
		 * row in ant_bridge.cpp holds it across a flush, so an
		 * unchanged boolean is not a missing one. heartbeat_s below is
		 * consulted only when a sample arrives (deadband_admit()), and
		 * the rules post only on change, so it is not a periodic
		 * write and must not be described as one: it would only
		 * re-admit a repeated value from a second producer after 60 s.
		 * Reachability, not a heartbeat, is what says a sensor went
		 * away. */
		.deadband = RADIANT_MATTER_DEADBAND_ON_CHANGE,
		.heartbeat_s = 60u,
		/*
		 * NOT PIR. Zero-initialised, OccupancySensorType means PIR, and
		 * home-assistant/core#164839 proposes remapping PIR endpoints
		 * from `device_class: occupancy` to `motion`. "Strap is worn"
		 * and "bike in use" are not motion; a controller release could
		 * relabel all four booleans without anything here changing.
		 * Physical contact is the honest one of the four the enum
		 * offers - the signal is that a thing is in contact with a
		 * person or being driven by one.
		 */
		.n_extra = 2u,
		.extra = {
			{ .attribute = RADIANT_MATTER_ATTR_OCCUPANCY_SENSOR_TYPE,
			  .mul = 0, .div = 1,
			  .offset = RADIANT_MATTER_OCCUPANCY_TYPE_PHYSICAL_CONTACT },
			{ .attribute = RADIANT_MATTER_ATTR_OCCUPANCY_SENSOR_BITMAP,
			  .mul = 0, .div = 1,
			  .offset = RADIANT_MATTER_OCCUPANCY_BITMAP_PHYSICAL_CONTACT },
		},
	},
	{
		/* The only row with an offset (section 8.1a): canonical unit
		 * is kelvin, Matter wants 0.01degC, so K*100-27315 is a scale
		 * and a shift, not a pure decimal scale. */
		.field_type = RADIANT_FIELD_TEMPERATURE,
		.device_type = RADIANT_MATTER_DEVTYPE_TEMPERATURE_SENSOR,
		.cluster = RADIANT_MATTER_CLUSTER_TEMP_MEASUREMENT,
		.attribute = RADIANT_MATTER_ATTR_MEASURED_VALUE,
		.mul = 100, .div = 1, .offset = -27315,
		/* 0.5 degC, in the cluster's 0.01 degC units. Below an ANT+
		 * thermometer's own quoted accuracy, so nothing a user could
		 * act on is suppressed, and it turns a 4 Hz page-84 stream into
		 * a handful of writes an hour indoors. */
		.deadband = 50,
		.heartbeat_s = 60u,
	},
	{
		/* Percent to 0.01 percent. */
		.field_type = RADIANT_FIELD_HUMIDITY,
		.device_type = RADIANT_MATTER_DEVTYPE_HUMIDITY_SENSOR,
		.cluster = RADIANT_MATTER_CLUSTER_REL_HUMIDITY,
		.attribute = RADIANT_MATTER_ATTR_MEASURED_VALUE,
		.mul = 100, .div = 1, .offset = 0,
		/* 1 %RH, in the cluster's 0.01 % units. */
		.deadband = 100,
		.heartbeat_s = 60u,
	},
	{
		/*
		 * Barometric pressure, from common page 84 subpage 2 (package
		 * C). THREE ATTRIBUTES, and the reason is resolution rather
		 * than thoroughness:
		 *
		 * Pressure Measurement's mandatory `MeasuredValue` is an int16s
		 * in 0.1 kPa - Matter 1.5.1 section 2.4.5.1, MeasuredValue =
		 * 10 x P[kPa] - so it steps in 100 Pa. Sea-level pressure runs
		 * about 98-105 kPa, so that is roughly seventy states across
		 * the whole weather range: enough to see a 0.3 kPa front pass,
		 * but a tenth of what the sensor sends (page 84 carries 0.01
		 * kPa), and a slow trend reads as a staircase.
		 *
		 * `ScaledValue` with `Scale` is the cluster's own answer, and
		 * its base unit is DIFFERENT: section 2.4.5.5 defines
		 * ScaledValue = 10^Scale x P[Pa], in pascals, not kPa. Scale -1
		 * gives 10 Pa per step - the sensor's own resolution - and tops
		 * out at 327.67 kPa, which covers every terrestrial pressure
		 * with room to spare. But it is OPTIONAL (the EXT feature) and
		 * `MeasuredValue` is not, so serving only the finer one is a
		 * non-conformant endpoint. Both, and the constant that makes
		 * the second readable.
		 *
		 * Pa -> 0.1 kPa is /100; Pa -> 10^-1 Pa counts is /10.
		 *
		 * This row used to write Pa/1000 (whole kPa, 10x too small
		 * against 2.4.5.1) and Scale 2 beside Pa/10 (read against
		 * 2.4.5.5 that is 101.33 Pa for a standard atmosphere, 1000x
		 * too small). Both came from reading MeasuredValue's unit as
		 * whole kPa and then assuming ScaledValue shared it; the cluster
		 * XML states no unit at all, so the spec text is the only
		 * citation that settles either.
		 */
		.field_type = RADIANT_FIELD_PRESSURE,
		.device_type = RADIANT_MATTER_DEVTYPE_PRESSURE_SENSOR,
		.cluster = RADIANT_MATTER_CLUSTER_PRESSURE_MEASUREMENT,
		.attribute = RADIANT_MATTER_ATTR_MEASURED_VALUE,
		.mul = 1, .div = 100, .offset = 0,
		/*
		 * NO DEADBAND, AND THAT IS DELIBERATE RATHER THAN AN OMISSION.
		 * The Matter plan's deadband list names occupancy, temperature,
		 * humidity and battery and does not name pressure, and the row
		 * states the sentinel explicitly so that the next reader does
		 * not have to decide whether the absence was a decision.
		 *
		 * The reason it would be wrong here: MeasuredValue's 100 Pa
		 * step is already as coarse as a weather trend can stand, so
		 * any deadband of even one count on it delays a front by a
		 * whole step, and ScaledValue's 10 Pa step IS the sensor's own
		 * resolution, so thresholding it is thresholding noise against
		 * noise. Pressure also arrives on common page 84, which a
		 * weather sensor sends slowly to begin with, so there is little
		 * traffic for a deadband to save.
		 */
		.deadband = RADIANT_MATTER_DEADBAND_EVERY,
		.heartbeat_s = 0u,
		.n_extra = 2u,
		.extra = {
			{ .attribute = RADIANT_MATTER_ATTR_SCALED_VALUE,
			  .mul = 1, .div = 10, .offset = 0 },
			{ .attribute = RADIANT_MATTER_ATTR_SCALE,
			  .mul = 0, .div = 1,
			  .offset = RADIANT_MATTER_PRESSURE_SCALE },
		},
	},
	{
		/* device_type 0: cluster only, on the binding's own endpoint.
		 * A battery is a property, not a device - its own endpoint
		 * would be a phantom entity. endpoint_get_or_add() enforces
		 * that; it used to only say it. */
		.field_type = RADIANT_FIELD_BATTERY_SOC,
		.device_type = 0u,
		.cluster = RADIANT_MATTER_CLUSTER_POWER_SOURCE,
		.attribute = RADIANT_MATTER_ATTR_BAT_PERCENT_REMAINING,
		.mul = 2, .div = 1, .offset = 0,
		/* 1 %, in the cluster's 0.5 %-per-step units, so 2. The
		 * heartbeat is 300 s rather than 60: a battery that has not
		 * moved in five minutes is the normal case for the whole life
		 * of the cell, and this is the one row where the heartbeat is
		 * the dominant traffic rather than the exception. */
		.deadband = 2,
		.heartbeat_s = 300u,
	},
	/* RADIANT_FIELD_HEART_RATE (0x26) is absent from this table on purpose
	 * (section 8.1): it is outside tier 1. The section 8.3b passenger row
	 * below carries it only when radiant_matter_set_hr_passenger(true)
	 * has been called. */
};

/*
 * THE SECTION 8.3b PASSENGER: raw bpm on Flow Measurement, OFF BY DEFAULT.
 *
 * Deliberately mislabelled. Home Assistant renders Flow Measurement natively,
 * and almost nobody owns a flow sensor, so bpm shown as m^3/h pollutes nothing
 * a user already has (section 8.3b argues the alternatives). It is outside the
 * table above so that radiant_matter_row() can decline it until an image opts
 * in; this file has no Kconfig by design, so the opt-in is a runtime switch.
 * (The bike light row below is the one exception: an opt-in whose code must be
 * absent from default images, CONFIG_RADIANT_MATTER_BIKE_LIGHT.)
 *
 * Home Assistant displays exactly the bpm figure (unit shown: m^3/h).
 * MeasuredValue holds bpm x 10 because the cluster's unit is 0.1 m^3/h and
 * HA divides by 10; the x 10 is the cluster's encoding, not something the
 * user converts. The hr adapter posts bpm with exp 0, so 72 bpm is written
 * as 720 and shown as 72.0.
 *
 * DEADBAND 2 bpm (20 in the cluster's units), 60 s HEARTBEAT. Heart rate
 * streams at ~4 Hz while a strap is worn and a 1-2 bpm wobble is beat-to-beat
 * noise, not a change an automation reacts to. Unlike the occupancy row, this
 * heartbeat genuinely fires: the stream keeps sampling, and deadband_admit()
 * re-admits an unchanged value 60 s after the last write.
 */
static const struct radiant_matter_type_map hr_passenger_row = {
	.field_type = RADIANT_FIELD_HEART_RATE,
	.device_type = RADIANT_MATTER_DEVTYPE_FLOW_SENSOR,
	.cluster = RADIANT_MATTER_CLUSTER_FLOW_MEASUREMENT,
	.attribute = RADIANT_MATTER_ATTR_MEASURED_VALUE,
	.mul = 10, .div = 1, .offset = 0,
	.deadband = 20,
	.heartbeat_s = 60u,
};

/* Read on the sink's thread, set from whichever thread runs the app's init. */
static atomic_t hr_passenger;

void radiant_matter_set_hr_passenger(bool on)
{
	(void)atomic_set(&hr_passenger, on ? 1 : 0);
}

bool radiant_matter_devtype_admitted(uint8_t ant_devtype)
{
	return ant_devtype != RADIANT_PROFILE_LIGHT_DEVICE_TYPE ||
	       IS_ENABLED(CONFIG_RADIANT_MATTER_BIKE_LIGHT);
}

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
/*
 * A BIKE LIGHT AS AN ON/OFF LIGHT (CONFIG_RADIANT_MATTER_BIKE_LIGHT, off by
 * default). Keyed on the SOURCE, not the field type: a boolean is the commonest
 * type on the bus (a radar's Available, a light's own Available and Connected),
 * and only a light's ON field (mode != off, radiant_light_adapter.c) is the
 * light being on. So the row is outside the table, and radiant_matter_row()
 * never returns it; row_for() does, for a source the glue marked.
 *
 * ON CHANGE, like occupancy: the adapter posts ON on change and every ~16 s,
 * and the attribute holds the last value written (the 60 s heartbeat only
 * re-admits a repeated value). Lost: written 0, see light_lost().
 */
static const struct radiant_matter_type_map bike_light_row = {
	.field_type = RADIANT_FIELD_BOOLEAN_STATE,
	.device_type = RADIANT_MATTER_DEVTYPE_ON_OFF_LIGHT,
	.cluster = RADIANT_MATTER_CLUSTER_ON_OFF,
	.attribute = RADIANT_MATTER_ATTR_ON_OFF,
	.mul = 1, .div = 1, .offset = 0,
	.deadband = RADIANT_MATTER_DEADBAND_ON_CHANGE,
	.heartbeat_s = 60u,
};

/* Sources marked as bike lights. Bit per binding index, 32 covers
 * RADIANT_BINDING_MAX (8). */
static atomic_t light_sources;

void radiant_matter_set_light_source(uint32_t source, bool light)
{
	if (source >= 32u) {
		return;
	}
	if (light) {
		(void)atomic_or(&light_sources, (atomic_val_t)BIT(source));
	} else {
		(void)atomic_and(&light_sources, ~(atomic_val_t)BIT(source));
	}
}
#endif /* CONFIG_RADIANT_MATTER_BIKE_LIGHT */

/* The row for this sample: radiant_matter_row() of its type, except on a
 * bike light source, where only the ON field has one. */
static const struct radiant_matter_type_map *row_for(const struct radiant_sample *s)
{
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	if (s->source < 32u && atomic_test_bit(&light_sources, s->source)) {
		return (s->field_type == RADIANT_FIELD_BOOLEAN_STATE &&
			s->field_id == RADIANT_LIGHT_FIELD_ON) ? &bike_light_row : NULL;
	}
#endif
	return radiant_matter_row(s->field_type);
}

const struct radiant_matter_type_map *radiant_matter_row(uint8_t field_type)
{
	size_t i;

	if (field_type == RADIANT_FIELD_HEART_RATE) {
		return (atomic_get(&hr_passenger) != 0) ? &hr_passenger_row : NULL;
	}

	for (i = 0u; i < ARRAY_SIZE(type_map); i++) {
		if (type_map[i].field_type == field_type) {
			return &type_map[i];
		}
	}
	return NULL;
}

/* ---------------------------------------------------------------------------
 * Conversion
 * ---------------------------------------------------------------------------
 */

/* 10^n for the exponents a sample can carry. The vocabulary's `exp` is an
 * int8_t, but a value needing more than 10^18 does not fit int64 anyway, so
 * anything past this table is refused rather than approximated. */
static const int64_t pow10_tab[] = {
	1LL, 10LL, 100LL, 1000LL, 10000LL, 100000LL, 1000000LL,
	10000000LL, 100000000LL, 1000000000LL, 10000000000LL,
	100000000000LL, 1000000000000LL, 10000000000000LL,
	100000000000000LL, 1000000000000000LL, 10000000000000000LL,
	100000000000000000LL, 1000000000000000000LL,
};

static bool mul_ok(int64_t a, int64_t b)
{
	if (a == 0 || b == 0) {
		return true;
	}
	if (a > 0) {
		return (b > 0) ? (a <= INT64_MAX / b) : (b >= INT64_MIN / a);
	}
	return (b > 0) ? (a >= INT64_MIN / b) : (a >= INT64_MAX / b);
}

/*
 * The arithmetic, against an explicit (mul, div, offset) rather than against
 * a row. Split out when the pressure row grew a second scaled attribute: the
 * primary and the extras must round identically, and two copies of a
 * round-half-away-from-zero would not stay identical.
 */
static bool convert_scaled(const struct radiant_sample *s, int32_t mul,
			   int32_t div, int32_t offset, int64_t *out)
{
	int64_t num;
	int64_t den;
	int64_t v;
	int e;

	if (s == NULL || out == NULL || div == 0) {
		return false;
	}

	/*
	 * One division, at the end. value_SI = raw * 10^exp, cluster value =
	 * value_SI * mul / div + offset; doing that literally loses the
	 * fraction twice for a negative exponent. So a negative exponent is
	 * folded into the denominator instead, and division happens once.
	 */
	num = s->raw;
	den = div;

	e = (int)s->exp;
	if (e >= 0) {
		if ((size_t)e >= ARRAY_SIZE(pow10_tab)) {
			return false;
		}
		if (!mul_ok(num, pow10_tab[e])) {
			return false;
		}
		num *= pow10_tab[e];
	} else {
		if ((size_t)(-e) >= ARRAY_SIZE(pow10_tab)) {
			return false;
		}
		if (!mul_ok(den, pow10_tab[-e])) {
			return false;
		}
		den *= pow10_tab[-e];
	}

	if (!mul_ok(num, mul)) {
		return false;
	}
	num *= mul;

	/* Round half away from zero, not truncate: C's toward-zero integer
	 * division would bias asymmetrically around 0 (e.g. the freezing
	 * point for temperature). */
	if ((num >= 0) == (den > 0)) {
		v = (num + den / 2) / den;
	} else {
		v = (num - den / 2) / den;
	}

	/* Must branch on offset's sign: `v > INT64_MAX - offset` is only a
	 * valid bounds check for offset > 0 - for temperature's -27315,
	 * INT64_MAX - (-27315) overflows before the comparison runs. Each
	 * bound is tested only in the branch where it's the reachable one. */
	if (offset > 0) {
		if (v > INT64_MAX - offset) {
			return false;
		}
	} else if (offset < 0) {
		if (v < INT64_MIN - offset) {
			return false;
		}
	}
	*out = v + offset;
	return true;
}

bool radiant_matter_convert(const struct radiant_sample *s, int64_t *out)
{
	const struct radiant_matter_type_map *row;

	if (s == NULL) {
		return false;
	}
	row = row_for(s);
	if (row == NULL) {
		return false;
	}
	return convert_scaled(s, row->mul, row->div, row->offset, out);
}

bool radiant_matter_convert_with(const struct radiant_sample *s,
				 const struct radiant_matter_attr_conv *c,
				 int64_t *out)
{
	if (c == NULL || c->mul == 0) {
		/* A constant is not a conversion of anything - answering with
		 * its value here would make `convert_with` mean two things. */
		return false;
	}
	return convert_scaled(s, c->mul, c->div, c->offset, out);
}

/* ---------------------------------------------------------------------------
 * The endpoint table
 * ---------------------------------------------------------------------------
 */

/*
 * Endpoint 0 is the Matter root node, so assignment starts at 1.
 *
 * On a real bridge CHIP endpoint 1 is the Aggregator, so this 1 and that 1
 * are not the same 1 (trap 6). Resolved in the glue by mapping onto the first
 * dynamic endpoint above the fixed ones, deliberately NOT by renumbering
 * here - see the note on struct radiant_matter_endpoint in the header for
 * why a data model that knows one stack's fixed-endpoint layout has stopped
 * being a data model.
 */
#define RADIANT_MATTER_ENDPOINT_FIRST 1u

static struct radiant_matter_endpoint endpoints[RADIANT_MATTER_MAX_ENDPOINTS];
static uint16_t endpoint_used;

/*
 * The deadband's memory.
 *
 * KEYED ON (source, field_id, field_type) - the endpoint key, see
 * endpoint_get_or_add() - AND NOT ON THE ENDPOINT, which looks like the
 * long way round until the battery row is considered: a `device_type == 0` row
 * writes its cluster onto the SOURCE'S PRIMARY endpoint, so a strap's battery
 * and that strap's occupancy boolean share one endpoint id. State indexed by
 * endpoint would have the two overwrite each other's last value, and the
 * visible result would be a battery percentage suppressing a "strap removed"
 * edge - a deadband silently discarding the one thing it must never discard.
 *
 * Not stored inside `struct radiant_matter_endpoint` for the same reason it is
 * not indexed by it, plus one more: that struct is public and is what a caller
 * enumerates, and "the last value we happened to write" is nobody's business
 * outside this file.
 *
 * SIZE. One slot per announced field, which is one more class of thing than
 * there are endpoints - every endpoint plus every cluster-only row riding on
 * one. Eight is radiant_binding.h's RADIANT_BINDING_MAX, i.e. at most one
 * battery per bound sensor; that header is not included here (this file
 * deliberately knows nothing about bindings) so the number is restated with
 * this comment rather than imported.
 */
#define RADIANT_MATTER_DEADBAND_SLOTS (RADIANT_MATTER_MAX_ENDPOINTS + 8u)

struct publish_state {
	bool     valid;   /* this slot is allocated AND has a last value */
	uint32_t source;
	uint8_t  field_id;
	uint8_t  field_type; /* part of the key, as for endpoints */
	int64_t  last;    /* the last value written, in the cluster's units */
	uint64_t last_us; /* ...at this sample time */
};

static struct publish_state published[RADIANT_MATTER_DEADBAND_SLOTS];

/*
 * Measured fields seen but not yet confirmed - see create_confirmed() and the
 * note on RADIANT_MATTER_CREATE_AFTER_DEFAULT in the header. Same key as an
 * endpoint. An entry is freed when its field is confirmed, when its source is
 * forgotten, or when it has expired and a newer candidate needs the slot.
 */
struct pending_candidate {
	bool     valid;
	uint32_t source;
	uint8_t  field_id;
	uint8_t  field_type;
	uint8_t  count;   /* sightings so far, each within the window of the last */
	uint64_t last_us; /* ...the most recent of them */
};

static struct pending_candidate candidates[RADIANT_MATTER_PENDING_SLOTS];

/* Sightings needed before a measured endpoint is created. Read on the sink's
 * thread, set from whichever thread runs the app's init. */
static atomic_t create_after = ATOMIC_INIT(RADIANT_MATTER_CREATE_AFTER_DEFAULT);

void radiant_matter_set_create_after(uint8_t n)
{
	(void)atomic_set(&create_after, (n == 0u) ? 1 : (atomic_val_t)n);
}

/* Sources to forget, one bit each, set from any thread by
 * radiant_matter_forget_source() and applied on the sink's thread. 32 bits
 * covers RADIANT_BINDING_MAX (8) with room; a source past 31 cannot be
 * forgotten and is logged. */
static atomic_t forget_pending;

/* Sources forgotten and not yet admitted again: matter_publish() creates and
 * writes nothing for them. See radiant_matter_admit_source(). */
static atomic_t forgotten;

void radiant_matter_reset(void)
{
	memset(endpoints, 0, sizeof(endpoints));
	memset(published, 0, sizeof(published));
	memset(candidates, 0, sizeof(candidates));
	endpoint_used = 0u;
	atomic_clear(&forget_pending);
	atomic_clear(&forgotten);
}

void radiant_matter_forget_source(uint32_t source)
{
	if (source >= 32u) {
		LOG_WRN("source %u cannot be forgotten - its endpoints stay",
			(unsigned int)source);
		return;
	}
	(void)atomic_or(&forgotten, (atomic_val_t)BIT(source));
	(void)atomic_or(&forget_pending, (atomic_val_t)BIT(source));
}

void radiant_matter_admit_source(uint32_t source)
{
	if (source >= 32u) {
		return;
	}
	(void)atomic_and(&forgotten, ~(atomic_val_t)BIT(source));
}

static void apply_forgets(void)
{
	atomic_val_t pending = atomic_clear(&forget_pending);
	uint16_t i;

	if (pending == 0) {
		return;
	}
	for (i = 0u; i < endpoint_used; i++) {
		if (endpoints[i].in_use && endpoints[i].source < 32u &&
		    (pending & BIT(endpoints[i].source)) != 0) {
			LOG_INF("endpoint %u: source %u released",
				endpoints[i].endpoint_id,
				(unsigned int)endpoints[i].source);
			endpoints[i].in_use = false;
		}
	}
	for (i = 0u; i < ARRAY_SIZE(published); i++) {
		if (published[i].valid && published[i].source < 32u &&
		    (pending & BIT(published[i].source)) != 0) {
			published[i].valid = false;
		}
	}
	/* A departed sensor's partial count must not carry over to the next
	 * binding at its index. */
	for (i = 0u; i < ARRAY_SIZE(candidates); i++) {
		if (candidates[i].valid && candidates[i].source < 32u &&
		    (pending & BIT(candidates[i].source)) != 0) {
			candidates[i].valid = false;
		}
	}
}

uint16_t radiant_matter_endpoint_count(void)
{
	return endpoint_used;
}

const struct radiant_matter_endpoint *radiant_matter_endpoint_at(uint16_t i)
{
	if (i >= endpoint_used) {
		return NULL;
	}
	return &endpoints[i];
}

const struct radiant_matter_endpoint *radiant_matter_endpoint_for(uint32_t source,
								  uint8_t field_id,
								  uint8_t field_type)
{
	uint16_t i;

	for (i = 0u; i < endpoint_used; i++) {
		if (endpoints[i].in_use && endpoints[i].source == source &&
		    endpoints[i].field_id == field_id &&
		    endpoints[i].field_type == field_type) {
			return &endpoints[i];
		}
	}
	return NULL;
}

/*
 * The source's PRIMARY endpoint: the first one instantiated for it that
 * carries a device type of its own. What a `device_type == 0` row attaches
 * its cluster to. NULL if the source has no device-typed endpoint yet.
 */
static const struct radiant_matter_endpoint *endpoint_primary_for(uint32_t source)
{
	uint16_t i;

	for (i = 0u; i < endpoint_used; i++) {
		if (endpoints[i].in_use && endpoints[i].source == source &&
		    endpoints[i].device_type != 0u) {
			return &endpoints[i];
		}
	}
	return NULL;
}

/*
 * The "seen N times" check (TODO.md, Matter endpoint creation). True when this
 * sample confirms its (source, field_id, field_type) and an endpoint may be
 * created for it; false, and the sample is counted, when it does not yet.
 *
 * A sighting counts only when it is strictly later than the last one and no
 * more than RADIANT_MATTER_CREATE_WINDOW_S after it. A larger gap - or a clock
 * that went backwards - starts the count again at 1. An EQUAL t_us is not a
 * second sighting: one decode can post several samples with the same stamp,
 * and two fields of one frame are one frame.
 *
 * Exempt: a DERIVED sample (radiant_rules.c announces each output exactly
 * once, so holding it back would lose the endpoint for good; the rules engine
 * filters its own inputs). Never counted: a STALE sample, which is a re-post
 * of an old value at the liveness edge, not a new sighting.
 *
 * Full table: only an EXPIRED candidate (last heard more than the window ago)
 * is evicted, the oldest first. When every slot is live the new key is not
 * counted and tries again on its next sample. A live candidate leaves on its
 * next sighting (it is confirmed) or by expiring, so the wait is at most one
 * window. Evicting live candidates instead (least recently heard) livelocked:
 * more keys than slots, heard in a fixed rotation, each evicted the next
 * before its second sighting, and none was ever confirmed.
 *
 * WHAT THIS DOES NOT DO: it stops a one-off frame - noise, a stray from a
 * sensor sharing the ID, a single injected frame. A transmitter that keeps
 * sending page 84 on a bound ID is a stream as far as this can tell, and
 * gets its endpoint.
 */
static bool create_confirmed(const struct radiant_sample *s)
{
	const uint64_t window_us = (uint64_t)RADIANT_MATTER_CREATE_WINDOW_S * 1000000ULL;
	atomic_val_t need = atomic_get(&create_after);
	struct pending_candidate *c = NULL;
	struct pending_candidate *victim = NULL;
	size_t i;

	if (need <= 1 || (s->flags & RADIANT_SAMPLE_DERIVED) != 0u) {
		return true;
	}
	if ((s->flags & RADIANT_SAMPLE_STALE) != 0u) {
		return false;
	}

	for (i = 0u; i < ARRAY_SIZE(candidates); i++) {
		struct pending_candidate *p = &candidates[i];

		if (p->valid && p->source == s->source &&
		    p->field_id == s->field_id && p->field_type == s->field_type) {
			c = p;
			break;
		}
		if (!p->valid) {
			if (victim == NULL || victim->valid) {
				victim = p;
			}
		} else if (s->t_us > p->last_us && (s->t_us - p->last_us) > window_us &&
			   (victim == NULL ||
			    (victim->valid && p->last_us < victim->last_us))) {
			/* Expired: its next sighting would restart at 1 anyway. */
			victim = p;
		}
	}

	if (c == NULL) {
		if (victim == NULL) {
			/* Every slot holds a live candidate. Not counted: this key
			 * gets in once one of them confirms or expires. Evicting a
			 * live one instead lets nine keys heard in rotation evict
			 * each other forever, none ever seen twice. */
			LOG_DBG("source %u field %u type 0x%02x: candidate table full "
				"- not counted yet", (unsigned int)s->source,
				(unsigned int)s->field_id, s->field_type);
			return false;
		}
		c = victim;
		c->valid = true;
		c->source = s->source;
		c->field_id = s->field_id;
		c->field_type = s->field_type;
		c->count = 1u;
		c->last_us = s->t_us;
	} else if (s->t_us == c->last_us) {
		return false; /* the same moment again - not a second sighting */
	} else if (s->t_us > c->last_us && (s->t_us - c->last_us) <= window_us) {
		if (c->count < UINT8_MAX) {
			c->count++;
		}
		c->last_us = s->t_us;
	} else {
		c->count = 1u;
		c->last_us = s->t_us;
	}

	if ((atomic_val_t)c->count >= need) {
		c->valid = false;
		return true;
	}
	LOG_DBG("source %u field %u type 0x%02x: sighting %u of %u - no endpoint "
		"yet", (unsigned int)s->source, (unsigned int)s->field_id,
		s->field_type, (unsigned int)c->count, (unsigned int)need);
	return false;
}

/*
 * Instantiates a (source, field_id, field_type) whose type has a row once
 * create_confirmed() says it has been seen enough (a derived output: on first
 * sight). Keyed on field_id (section 8.1): the four derived booleans of
 * section 6 are all type 0x02, and keying on type alone would collapse them
 * into one contested endpoint instead of four instances of one row. And on
 * field_type as well, because a field_id is unique only within one producer:
 * an Environment sensor's temperature (field 0) and the WORN rule's output
 * (field 0) on the same source are two series, and keyed on the id alone the
 * second one to arrive was written onto the first one's endpoint.
 */
static const struct radiant_matter_endpoint *endpoint_get_or_add(
	const struct radiant_sample *s, const struct radiant_matter_type_map *row)
{
	const struct radiant_matter_endpoint *found;
	struct radiant_matter_endpoint *e;
	uint8_t i;

	found = radiant_matter_endpoint_for(s->source, s->field_id, s->field_type);
	if (found != NULL) {
		return found;
	}

	/*
	 * A CLUSTER-ONLY ROW GETS NO ENDPOINT OF ITS OWN, which is what the
	 * battery row's comment and radiant_matter.h have claimed since P7 and
	 * what this function did not do: it called through unconditionally, so
	 * a battery field allocated its own endpoint with device_type 0. In
	 * Matter that is a bridged node with no device type and a single Power
	 * Source cluster - a phantom entity in every controller, sitting next
	 * to the real sensor and reporting its battery as though it were a
	 * separate thing in the house. Harmless in a table nobody rendered;
	 * not harmless once a CHIP stack is behind the seam.
	 *
	 * Declining when there is no primary yet is deliberate and is not a
	 * drop worth warning about at WRN: it means the battery page arrived
	 * before any measurement did, which is ordinary for a sensor whose
	 * common page 82 leads its first data page. The next battery sample
	 * after the primary exists lands on it.
	 */
	if (row->device_type == 0u) {
		const struct radiant_matter_endpoint *primary =
			endpoint_primary_for(s->source);

		if (primary == NULL) {
			LOG_DBG("source %u field %u: cluster-only row with no "
				"primary endpoint yet - deferred, not dropped",
				(unsigned int)s->source,
				(unsigned int)s->field_id);
		}
		return primary;
	}

	/* Not confirmed yet: no endpoint, no glue record, no slot, and the
	 * caller writes nothing. */
	if (!create_confirmed(s)) {
		return NULL;
	}

	/* A slot a forgotten source released, first; its endpoint_id goes with
	 * it. Only then a fresh one. */
	e = NULL;
	for (uint16_t k = 0u; k < endpoint_used; k++) {
		if (!endpoints[k].in_use) {
			e = &endpoints[k];
			break;
		}
	}
	if (e == NULL) {
		if (endpoint_used >= ARRAY_SIZE(endpoints)) {
			/* Counted as a log line rather than silently dropped: a
			 * household that outgrows the table shows FEWER entities
			 * than it should, which looks like a decoder fault and is
			 * not one. */
			LOG_WRN("no endpoint left for source %u field %u (max %u) - "
				"this sensor will not appear in Matter",
				(unsigned int)s->source, (unsigned int)s->field_id,
				(unsigned int)ARRAY_SIZE(endpoints));
			return NULL;
		}
		e = &endpoints[endpoint_used];
		e->endpoint_id = (uint16_t)(RADIANT_MATTER_ENDPOINT_FIRST + endpoint_used);
		endpoint_used++;
	}
	e->source = s->source;
	e->field_id = s->field_id;
	e->field_type = s->field_type;
	e->device_type = row->device_type;
	e->derived = (s->flags & RADIANT_SAMPLE_DERIVED) != 0u;
	e->in_use = true;

	LOG_INF("endpoint %u: source %u field %u type 0x%02x -> devtype 0x%04x "
		"cluster 0x%04x", e->endpoint_id, (unsigned int)e->source,
		(unsigned int)e->field_id, e->field_type, e->device_type,
		(unsigned int)row->cluster);

	/*
	 * The row's CONSTANT attributes, written exactly once, here, at
	 * creation. There is no other moment they could be written: on a
	 * dynamic endpoint every attribute is external storage
	 * (attribute-storage.h:73-77 ORs EXTERNAL_STORAGE into
	 * DECLARE_DYNAMIC_ATTRIBUTE unconditionally), so the application owns
	 * every value and a constant nobody writes reads back as zero - which
	 * for OccupancySensorType means PIR, which is trap 16.
	 */
	for (i = 0u; i < row->n_extra; i++) {
		if (row->extra[i].mul != 0) {
			continue; /* a conversion; written per sample below */
		}
		radiant_matter_attr_write(e->endpoint_id, row->cluster,
					  row->extra[i].attribute,
					  (int64_t)row->extra[i].offset);
	}
	return e;
}

/* ---------------------------------------------------------------------------
 * The deadband
 * ---------------------------------------------------------------------------
 */

/*
 * Decides whether this converted value is worth a write, and RECORDS it if it
 * is. One function rather than a predicate plus a bookkeeping call, because
 * the two must never get out of step: a caller that asked and then declined to
 * write would leave `last` claiming a value the stack never saw, and every
 * subsequent sample would be measured against a number that does not exist.
 *
 * FAILS OPEN. Out of slots, or a row with no state yet, means "write it". A
 * deadband that starts suppressing because it ran out of memory would be a
 * silent data loss whose only symptom is an entity that stops updating.
 */
static bool deadband_admit(const struct radiant_sample *s,
			   const struct radiant_matter_type_map *row,
			   int64_t value)
{
	struct publish_state *slot = NULL;
	struct publish_state *free_slot = NULL;
	int64_t delta;
	size_t i;

	if (row->deadband == RADIANT_MATTER_DEADBAND_EVERY) {
		return true;
	}

	for (i = 0u; i < ARRAY_SIZE(published); i++) {
		if (published[i].valid && published[i].source == s->source &&
		    published[i].field_id == s->field_id &&
		    published[i].field_type == s->field_type) {
			slot = &published[i];
			break;
		}
		if (!published[i].valid && free_slot == NULL) {
			free_slot = &published[i];
		}
	}

	if (slot == NULL) {
		if (free_slot == NULL) {
			/* See "FAILS OPEN" above. Not a warning: the ceiling
			 * this hits is RADIANT_MATTER_MAX_ENDPOINTS', which
			 * endpoint_get_or_add() has already announced. */
			return true;
		}
		free_slot->valid = true;
		free_slot->source = s->source;
		free_slot->field_id = s->field_id;
		free_slot->field_type = s->field_type;
		free_slot->last = value;
		free_slot->last_us = s->t_us;
		return true;
	}

	/* The heartbeat, first: it overrides the threshold rather than being
	 * combined with it. `now <= last` is not an error - a decoder may stamp
	 * two samples with the same t_us - and must read as "not yet" rather
	 * than as an enormous elapsed time from an unsigned wrap. */
	if (row->heartbeat_s != 0u && s->t_us > slot->last_us &&
	    (s->t_us - slot->last_us) >= (uint64_t)row->heartbeat_s * 1000000ULL) {
		slot->last = value;
		slot->last_us = s->t_us;
		return true;
	}

	delta = value - slot->last;
	if (delta < 0) {
		delta = -delta;
	}
	if (delta <= (int64_t)row->deadband) {
		/* Suppressed. `last_us` is NOT advanced: it is the time of the
		 * last WRITE, and moving it here would let a stream of
		 * suppressed samples postpone the heartbeat forever - which is
		 * exactly the "unchanged is indistinguishable from gone"
		 * failure the heartbeat exists to prevent. */
		return false;
	}

	slot->last = value;
	slot->last_us = s->t_us;
	return true;
}

/* ---------------------------------------------------------------------------
 * The sink
 * ---------------------------------------------------------------------------
 */

__weak void radiant_matter_attr_write(uint16_t endpoint_id, uint32_t cluster,
				      uint32_t attribute, int64_t value)
{
	ARG_UNUSED(endpoint_id);
	ARG_UNUSED(cluster);
	ARG_UNUSED(attribute);
	ARG_UNUSED(value);
}

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
/*
 * A MARKED LIGHT WENT AWAY: its adapter's Available = 0 (2 s without a light
 * page), or the liveness sink's STALE re-post of its ON field. The attribute
 * holds the last page 1 otherwise, and a light out of range would read "on"
 * for ever - and CHIP's on-off-server would then swallow an On (it writes
 * nothing when OnOff already reads the target value, so no command reaches
 * the light). OnOff goes 0 instead: "not known to be on", the occupancy rule
 * (the rules engine clears its outputs at the stale edge). Reachable is not
 * touched; it means bound (owner decision 2026-12-01).
 */
static bool light_lost(const struct radiant_sample *s)
{
	if (s->source >= 32u || !atomic_test_bit(&light_sources, s->source) ||
	    s->field_type != RADIANT_FIELD_BOOLEAN_STATE) {
		return false;
	}
	return (s->field_id == RADIANT_LIGHT_FIELD_AVAILABLE && s->raw == 0) ||
	       (s->field_id == RADIANT_LIGHT_FIELD_ON && (s->flags & RADIANT_SAMPLE_STALE) != 0u);
}
#endif

static bool matter_want(const struct radiant_sample *s)
{
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	if (light_lost(s)) {
		return true;
	}
#endif
	/* Real filter: the bus carries every field, the Matter plane has
	 * rows for a handful of them. Declining here keeps power, cadence
	 * etc. out of publish() (section 8.1), and heart rate too unless
	 * the section 8.3b passenger is switched on. */
	return row_for(s) != NULL;
}

/* True for a row whose value is a measurement (temperature, humidity,
 * pressure, the flow passenger): those go null when their sensor goes quiet.
 * Occupancy is not one - the rules engine posts the outputs false at the
 * stale edge - and Power Source is declined by the glue anyway. */
static bool row_is_measured(const struct radiant_matter_type_map *row)
{
	switch (row->cluster) {
	case RADIANT_MATTER_CLUSTER_TEMP_MEASUREMENT:
	case RADIANT_MATTER_CLUSTER_REL_HUMIDITY:
	case RADIANT_MATTER_CLUSTER_PRESSURE_MEASUREMENT:
	case RADIANT_MATTER_CLUSTER_FLOW_MEASUREMENT:
		return true;
	default:
		return false;
	}
}

/* Drops this (source, field_id, field_type)'s deadband and heartbeat state, so
 * the next sample - the first fresh one after a null - is written at once
 * however close it is to the value before the null. */
static void deadband_forget(const struct radiant_sample *s)
{
	size_t i;

	for (i = 0u; i < ARRAY_SIZE(published); i++) {
		if (published[i].valid && published[i].source == s->source &&
		    published[i].field_id == s->field_id &&
		    published[i].field_type == s->field_type) {
			published[i].valid = false;
		}
	}
}

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
/* light_lost(): OnOff 0 on the light's endpoint if it has one (looked up, not
 * created), and the ON deadband forgotten so the light's next page 1 is
 * written at once. */
static void light_write_off(const struct radiant_sample *s)
{
	struct radiant_sample on = *s;
	const struct radiant_matter_endpoint *e;

	on.field_id = RADIANT_LIGHT_FIELD_ON;
	on.field_type = RADIANT_FIELD_BOOLEAN_STATE;
	e = radiant_matter_endpoint_for(on.source, on.field_id, on.field_type);
	if (e == NULL) {
		return;
	}
	deadband_forget(&on);
	radiant_matter_attr_write(e->endpoint_id, RADIANT_MATTER_CLUSTER_ON_OFF,
				  RADIANT_MATTER_ATTR_ON_OFF, 0);
}
#endif

static void matter_publish(const struct radiant_sample *s)
{
	const struct radiant_matter_type_map *row;
	const struct radiant_matter_endpoint *e;
	int64_t value;
	uint8_t i;

	apply_forgets();

	/*
	 * NOTHING FOR A FORGOTTEN SOURCE. A departed sensor's samples can still
	 * be queued on the bus when it is released - the first of them is often
	 * what applies the forget, just above. Handled, it would re-create an
	 * endpoint for a source with no binding behind it: a leak, and one that
	 * the next sensor bound to the index then inherits through
	 * radiant_matter_endpoint_for() with its constant attributes never
	 * written to the glue, which had already refused the departed source's
	 * row. Refused until the next bind admits the source again.
	 */
	if (s->source < 32u && atomic_test_bit(&forgotten, s->source)) {
		return;
	}

#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
	if (light_lost(s)) {
		light_write_off(s);
		return;
	}
#endif

	row = row_for(s);
	if (row == NULL) {
		return;
	}

	/*
	 * A STALE MEASUREMENT GOES NULL (owner decision 2026-12-01). The
	 * liveness burst re-posts the last value with STALE set, once per field
	 * at the edge. These clusters have no "old value" flag, and Reachable now
	 * means bound rather than heard, so the value itself has to say the
	 * reading is no longer believed: MeasuredValue (and pressure's
	 * ScaledValue) null until the next fresh sample, which the forgotten
	 * deadband then lets through at once. Constants (Scale) are untouched.
	 * Not converted first: the null is not a reading, and a stale value
	 * that would not convert must still clear the last good one.
	 *
	 * LOOKED UP, NOT CREATED: a stale sample for a field with no endpoint
	 * has nothing to clear, and creating one just to write null to it is
	 * how an unconfirmed field used to get a slot.
	 */
	if ((s->flags & RADIANT_SAMPLE_STALE) != 0u && row_is_measured(row)) {
		e = radiant_matter_endpoint_for(s->source, s->field_id,
						s->field_type);
		if (e == NULL) {
			return;
		}
		deadband_forget(s);
		radiant_matter_attr_write(e->endpoint_id, row->cluster,
					  row->attribute,
					  RADIANT_MATTER_VALUE_NULL);
		for (i = 0u; i < row->n_extra; i++) {
			if (row->extra[i].mul == 0) {
				continue; /* constant */
			}
			radiant_matter_attr_write(e->endpoint_id, row->cluster,
						  row->extra[i].attribute,
						  RADIANT_MATTER_VALUE_NULL);
		}
		return;
	}

	if (!radiant_matter_convert(s, &value)) {
		LOG_WRN("source %u field %u: %lld x 10^%d does not fit "
			"cluster 0x%04x", (unsigned int)s->source,
			(unsigned int)s->field_id, (long long)s->raw,
			(int)s->exp, (unsigned int)row->cluster);
		return;
	}
	e = endpoint_get_or_add(s, row);
	if (e == NULL) {
		return;
	}

	/*
	 * The deadband, AFTER endpoint_get_or_add() and before any write.
	 *
	 * After, because creating the endpoint is what writes the row's
	 * CONSTANT attributes (OccupancySensorType, Scale) and those must land
	 * on the first sample whether or not the reading itself is worth
	 * reporting - a suppressed first sample that skipped them would leave
	 * OccupancySensorType reading back as 0, i.e. PIR, i.e. trap 16.
	 *
	 * Before, and covering the extras as well as the primary: the extras
	 * are the same reading in another attribute's units (pressure's
	 * ScaledValue beside its MeasuredValue), so publishing them while the
	 * primary is suppressed would report a change on one attribute of an
	 * endpoint and not on another attribute of the same reading.
	 */
	if (!deadband_admit(s, row, value)) {
		return;
	}

	/* A STALE occupancy sample is written as it is: the rules engine has
	 * already forced the outputs false at the edge. A stale measurement
	 * never reaches here (nulled above). */
	radiant_matter_attr_write(e->endpoint_id, row->cluster, row->attribute,
				  value);

	/*
	 * The row's non-constant extras, from the same sample. Only pressure
	 * has one today (ScaledValue beside the mandatory 0.1 kPa
	 * MeasuredValue). A refused extra is skipped and does NOT suppress the
	 * primary: the primary's narrower range is the one that fits, so an
	 * extra that overflows is the more-precise attribute declining, not
	 * the reading failing.
	 */
	for (i = 0u; i < row->n_extra; i++) {
		int64_t xv;

		if (row->extra[i].mul == 0) {
			continue; /* constant; written once at creation */
		}
		if (!radiant_matter_convert_with(s, &row->extra[i], &xv)) {
			continue;
		}
		radiant_matter_attr_write(e->endpoint_id, row->cluster,
					  row->extra[i].attribute, xv);
	}
}

RADIANT_SINK_DEFINE(radiant_matter_sink, matter_want, matter_publish, NULL);
