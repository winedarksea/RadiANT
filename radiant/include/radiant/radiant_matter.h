/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * P7 - the Matter plane's endpoint model and type map.
 * docs/radiant-bridge.md section 8.1.
 *
 * This is the data model: the table keyed on the section 7 vocabulary type,
 * unit conversion into each cluster's unit, and the rule that instantiates
 * one endpoint per announced field. It's a `radiant_sink` like any other -
 * samples via P5's bus, bindings via P6's `binding_changed`.
 *
 * Not the Matter stack: no CHIP, commissioning, fabric or QR code here.
 * `radiant_matter_attr_write()` is the seam a real stack plugs into; tests
 * drive it directly.
 *
 * 0x26 heart rate has no row by default, on purpose (section 8.1): both
 * Matter candidates - a mislabelled Flow Measurement (8.3b), or an MEI cluster
 * most controllers won't understand (8.3) - are outside tier 1. The 8.3b
 * passenger exists behind radiant_matter_set_hr_passenger(), off unless an
 * image turns it on. So `radiant_matter_row()` returning NULL is a normal
 * answer, not a failure.
 */

#ifndef RADIANT_MATTER_H_
#define RADIANT_MATTER_H_

#include <stdbool.h>
#include <stdint.h>

#include <radiant/radiant_bridge.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * mul/div/offset take a value in the vocabulary's canonical SI unit and
 * produce the cluster's unit, offset applied after the scale. Temperature
 * (kelvin to 0.01degC, `K*100-27315`) is the only row needing a shift as
 * well as a scale (section 8.1a); every other row is a pure decimal scale.
 */

/*
 * One attribute write. `mul == 0` means CONSTANT: `offset` is written
 * verbatim, once, when the endpoint is created, and no sample is consulted.
 * Otherwise it is an ordinary conversion of the same sample the primary row
 * converts, into a different attribute's units.
 *
 * Two things forced this from "one attribute per row" into a list, and both
 * are bugs that only appear once a real CHIP stack is behind the seam:
 *
 *  - PRESSURE. Pressure Measurement's mandatory `MeasuredValue` is an int16s
 *    in 0.1 kPa (Matter 1.5.1 section 2.4.5.1: MeasuredValue = 10 x P[kPa]),
 *    so 101325 Pa becomes 1013 and a barometer has a 100 Pa step - usable,
 *    but coarse against a 10 Pa sensor. `ScaledValue`/`Scale` is the
 *    cluster's own answer, but it is optional and `MeasuredValue` is not - a
 *    bridged endpoint that serves only the finer one is non-conformant, and
 *    one that serves only the mandatory one throws away a decimal place the
 *    sensor paid for. So the row writes all three.
 *
 *  - OCCUPANCY SENSOR TYPE (trap 16). `OccupancySensorType` left at its
 *    zero-initialised value means PIR, and home-assistant/core#164839 proposes
 *    remapping PIR endpoints from `device_class: occupancy` to `motion`. These
 *    booleans are derived from a chest strap and a crank, not from motion; a
 *    future controller release would silently relabel every one of them. There
 *    is nowhere else to state a constant attribute, because on a dynamic
 *    endpoint EVERY attribute is external storage and the stack stores
 *    nothing on our behalf.
 */
struct radiant_matter_attr_conv {
	uint32_t attribute;
	int32_t  mul;    /* 0 = constant; write `offset`, once, at creation */
	int32_t  div;
	int32_t  offset;
};

/* Two is what the pressure row needs (ScaledValue + Scale) and what occupancy
 * needs (type + bitmap). Raising it is free; it is fixed so a row is a
 * literal in a table rather than a thing with a lifetime. */
#define RADIANT_MATTER_MAX_EXTRA 2u

/*
 * DEADBANDS - the two `deadband` sentinels, named because 0 and -1 both mean
 * something and neither reads as a number.
 *
 * A deadband is an EFFICIENCY measure, not a conformance one, and the
 * distinction decides where it may and may not be applied. Min/max interval
 * enforcement lives in the Matter server's ReadHandler: a subscription with
 * MinIntervalFloor = 5 emits at most one report every 5 s no matter how often
 * a path is dirtied, so writing at 4 Hz is LEGAL. It is still wasteful - each
 * write walks the subscription list and bumps DataVersion on the CHIP thread,
 * which runs at K_PRIO_PREEMPT(1), above the ANT host thread - and a
 * controller that subscribes with MinIntervalFloor = 0 would put 4 Hz of
 * Thread traffic per attribute straight into the coexistence budget of
 * docs/radiant-bridge.md section 7. That is the whole argument; there is no
 * correctness claim here and a controller that wants every sample is not
 * being denied anything it is entitled to.
 *
 * The heartbeat is the other half and it is not optional: a deadband with no
 * heartbeat means a sensor whose reading never moves stops writing forever,
 * and "unchanged" then becomes indistinguishable from "gone" to anything
 * reading timestamps rather than Reachable.
 */
#define RADIANT_MATTER_DEADBAND_EVERY     (-1) /* no deadband: write every sample */
#define RADIANT_MATTER_DEADBAND_ON_CHANGE (0)  /* write only when the value differs */

struct radiant_matter_type_map {
	uint8_t  field_type;   /* the section 7 vocabulary */
	uint16_t device_type;  /* Matter Device Library, 0 = cluster only */
	uint32_t cluster;
	uint32_t attribute;
	int32_t  mul;
	int32_t  div;
	int32_t  offset;

	/*
	 * Suppression threshold IN THE CLUSTER'S OWN UNITS, not in the
	 * vocabulary's - it is compared against the converted value, so a
	 * temperature deadband of 0.5 degC is 50 and not 0.5. Comparing before
	 * conversion would make the threshold depend on whichever exponent a
	 * decoder happened to choose for that sample.
	 *
	 * RADIANT_MATTER_DEADBAND_EVERY / _ON_CHANGE above are the two
	 * sentinels. A row that states neither gets _ON_CHANGE, because it is
	 * the value a zeroed struct has and because "identical value, written
	 * again" is the one suppression that can never lose information.
	 */
	int32_t  deadband;
	/* Write anyway if this long has passed since the last write for this
	 * endpoint, whatever the deadband says. 0 = never (only legitimate
	 * beside DEADBAND_EVERY, where nothing is ever suppressed). */
	uint32_t heartbeat_s;

	/* Written in addition to the primary attribute above, into the same
	 * cluster. See struct radiant_matter_attr_conv. */
	uint8_t  n_extra;
	struct radiant_matter_attr_conv extra[RADIANT_MATTER_MAX_EXTRA];
};

/* Matter cluster and device-type identifiers, named rather than left as bare
 * hex - a wrong constant here is invisible until a controller shows the
 * wrong icon. */
#define RADIANT_MATTER_DEVTYPE_OCCUPANCY_SENSOR   0x0107u
#define RADIANT_MATTER_DEVTYPE_TEMPERATURE_SENSOR 0x0302u
#define RADIANT_MATTER_DEVTYPE_HUMIDITY_SENSOR    0x0307u
#define RADIANT_MATTER_DEVTYPE_PRESSURE_SENSOR    0x0305u
#define RADIANT_MATTER_DEVTYPE_FLOW_SENSOR        0x0306u /* section 8.3b passenger only */
#define RADIANT_MATTER_DEVTYPE_ON_OFF_LIGHT       0x0100u /* CONFIG_RADIANT_MATTER_BIKE_LIGHT only */

#define RADIANT_MATTER_CLUSTER_TEMP_MEASUREMENT     0x0402u
#define RADIANT_MATTER_CLUSTER_PRESSURE_MEASUREMENT 0x0403u
#define RADIANT_MATTER_CLUSTER_FLOW_MEASUREMENT     0x0404u
#define RADIANT_MATTER_CLUSTER_REL_HUMIDITY         0x0405u
#define RADIANT_MATTER_CLUSTER_OCCUPANCY_SENSING    0x0406u
#define RADIANT_MATTER_CLUSTER_POWER_SOURCE         0x002Fu
#define RADIANT_MATTER_CLUSTER_ON_OFF               0x0006u

#define RADIANT_MATTER_ATTR_MEASURED_VALUE          0x0000u
#define RADIANT_MATTER_ATTR_OCCUPANCY               0x0000u
#define RADIANT_MATTER_ATTR_BAT_PERCENT_REMAINING   0x000Cu
#define RADIANT_MATTER_ATTR_ON_OFF                  0x0000u

/* Occupancy Sensing. `OccupancySensorType` is an enum and
 * `OccupancySensorTypeBitmap` a bitmap over the same four kinds, so the two
 * constants below must agree - a controller may read either. */
#define RADIANT_MATTER_ATTR_OCCUPANCY_SENSOR_TYPE   0x0001u
#define RADIANT_MATTER_ATTR_OCCUPANCY_SENSOR_BITMAP 0x0002u
#define RADIANT_MATTER_OCCUPANCY_TYPE_PHYSICAL_CONTACT     3    /* enum: 0 PIR, 1 ultrasonic, 2 both, 3 contact */
#define RADIANT_MATTER_OCCUPANCY_BITMAP_PHYSICAL_CONTACT   0x04 /* bit 0 PIR, bit 1 ultrasonic, bit 2 contact */

/* Pressure Measurement's optional high-resolution pair (the EXT feature).
 * ScaledValue = 10^Scale x pressure in PASCALS (Matter 1.5.1 section
 * 2.4.5.5), NOT in kPa like MeasuredValue - the two attributes of one cluster
 * have different base units, and reading ScaledValue as kPa is the bug this
 * constant used to carry (Scale 2 against Pa/10 told a conformant controller
 * 101.33 Pa for a standard atmosphere). Scale -1 makes ScaledValue
 * P[Pa] x 10^-1 = P[Pa] / 10, which tops out at 327.67 kPa in an int16s. */
#define RADIANT_MATTER_ATTR_SCALED_VALUE            0x0010u
#define RADIANT_MATTER_ATTR_SCALE                   0x0014u
#define RADIANT_MATTER_PRESSURE_SCALE               (-1) /* 10 Pa per step */

/*
 * The NULL reading (owner decision 2026-12-01). A STALE sample on a measured
 * row (temperature, humidity, pressure, flow) is written as this value to the
 * row's primary attribute and to its per-sample extras (pressure's
 * ScaledValue), never to a constant (Scale). The glue encodes it as the
 * attribute's own null (int16s 0x8000, int16u 0xFFFF): the sensor is asleep, so
 * its last reading is no longer to be believed, while the endpoint itself stays
 * reachable. No conversion can produce it - every converted value fits an
 * int16 - so it cannot be mistaken for a reading.
 */
#define RADIANT_MATTER_VALUE_NULL                   INT64_MIN

/* The row for a vocabulary type, or NULL if the Matter plane declines it
 * (a normal answer - see header comment). */
const struct radiant_matter_type_map *radiant_matter_row(uint8_t field_type);

/*
 * The section 8.3b raw-bpm passenger, OFF BY DEFAULT. On, RADIANT_FIELD_HEART_RATE
 * gets a row: a Flow Sensor (0x0306) endpoint with a Flow Measurement (0x0404)
 * cluster. Home Assistant displays exactly the bpm figure (unit shown: m^3/h).
 * MeasuredValue holds bpm x 10 because the cluster's unit is 0.1 m^3/h and
 * HA divides by 10. Deadband 2 bpm, 60 s heartbeat.
 *
 * Deliberately mislabelled, which is why it is off: a user who never enables
 * it is never shown a wrong unit. A runtime switch rather than a Kconfig
 * symbol because nothing in src/bridge carries its own configuration; an
 * application maps its own option onto it (apps/dongle_thread's
 * CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER).
 *
 * Meant to be set once at init, before samples flow. Safe from any thread.
 * Turning it off later stops further writes but does not remove an endpoint
 * already created. NOT cleared by radiant_matter_reset(): a factory reset of
 * the endpoint table is not a change of the image's configuration.
 */
void radiant_matter_set_hr_passenger(bool on);

/*
 * THE ONE GUARD ON ANT DEVICE TYPES. False for a bike light (0x23) unless
 * CONFIG_RADIANT_MATTER_BIKE_LIGHT is on; true for every other type. The
 * application's glue asks it when a source is bound and forgets a refused
 * source (radiant_matter_forget_source()), so none of its samples reaches the
 * Matter plane. Pure.
 */
bool radiant_matter_devtype_admitted(uint8_t ant_devtype);

/*
 * CONFIG_RADIANT_MATTER_BIKE_LIGHT only (not defined otherwise): `source` is,
 * or is no longer, an ANT+ bike light. A light source's ON field
 * (RADIANT_LIGHT_FIELD_ON) gets an On/Off Light endpoint; its other fields,
 * and every field type the table above would otherwise map, get none. Set on
 * every bind of the index, before its samples flow. Safe from any thread.
 * Binding state, so NOT cleared by radiant_matter_reset(). Lost (Available 0,
 * or a STALE ON): OnOff is written 0.
 */
#if defined(CONFIG_RADIANT_MATTER_BIKE_LIGHT)
void radiant_matter_set_light_source(uint32_t source, bool light);
#endif

/*
 * CONFIRM BEFORE CREATING. A measured (source, field_id, field_type) gets an
 * endpoint only once it has been seen RADIANT_MATTER_CREATE_AFTER_DEFAULT
 * times, each sighting no more than RADIANT_MATTER_CREATE_WINDOW_S after the
 * one before it (a larger gap starts the count again at 1). Below the count the
 * sample is not written, and no endpoint, glue record or table slot is used.
 *
 * Why: common page 84 is decoded on every bound channel, so one stray or
 * spoofed page-84 frame on, say, a heart-rate strap's ID would otherwise create
 * persistent Temperature/Humidity/Pressure endpoints. The window is 600 s
 * because ANT+ only requires a common page once every 121 messages - about
 * 30 s on a 4 Hz channel, about 240 s on a 0.5 Hz one - so a real page-84
 * sensor appears on its second page 84.
 *
 * THE LIMIT, STATED PLAINLY: this stops a ONE-OFF frame (noise, a stray from a
 * sensor sharing the ID, a single injected frame). A transmitter that keeps
 * sending gets past it.
 *
 * Not applied to RADIANT_SAMPLE_DERIVED samples: radiant_rules.c posts each
 * output once when first heard and then only on change, so holding back that
 * one announce would mean the endpoint never appeared. The rules engine
 * filters its own inputs. A STALE sample never counts as a sighting and never
 * creates an endpoint.
 *
 * Candidates are held in RADIANT_MATTER_PENDING_SLOTS entries. A full table
 * evicts only an expired candidate; with every slot live a new key waits (it
 * is not counted) until one confirms or expires, at most one window. A burst
 * of one-off junk keys can delay a real stream by that much, not shut it out.
 * More fields than slots, heard in rotation, all get in over a few passes.
 */
#define RADIANT_MATTER_CREATE_AFTER_DEFAULT 2u
#define RADIANT_MATTER_CREATE_WINDOW_S      600u
#define RADIANT_MATTER_PENDING_SLOTS        8u

/*
 * The sighting count above, at runtime. 1 restores first-sight creation; 0 is
 * treated as 1. A runtime switch for the same reason as the passenger's, and
 * like it NOT cleared by radiant_matter_reset(). Safe from any thread; meant
 * to be set at init.
 */
void radiant_matter_set_create_after(uint8_t n);

/* Converts a sample into its cluster's unit. Returns false when the type
 * has no row or the arithmetic doesn't fit the attribute - a saturating
 * cast would put a plausible wrong number in front of a user. */
bool radiant_matter_convert(const struct radiant_sample *s, int64_t *out);

/* The same arithmetic against an arbitrary conversion rather than the row's
 * primary one - what a row's `extra[]` entries are converted with. Exposed
 * because the extras are as easy to get wrong as the primaries and a test
 * that cannot reach them does not cover them. `c->mul == 0` (a constant) is
 * refused here: a constant is not a conversion of anything. */
bool radiant_matter_convert_with(const struct radiant_sample *s,
				 const struct radiant_matter_attr_conv *c,
				 int64_t *out);

/*
 * How many endpoints are currently instantiated, and what is on each. An
 * endpoint is instantiated per announced field, not per binding kind
 * (section 8.1): the four derived booleans of section 6 (all type 0x02)
 * are four instances of one row, distinguished by field_id.
 */
/*
 * 16: room for section 8.1's worked example plus temperature/humidity/
 * pressure/battery rows. CONFIG_RADIANT_MATTER_MAX_ENDPOINTS overrides it on
 * a part with more RAM (2026-12-12, XIAO nRF54LM20A). A measured field takes
 * a slot only once it is confirmed
 * (radiant_matter_set_create_after() above), so a one-off stray frame does
 * not use one. Overrunning it logs a warning; the sensor just doesn't
 * appear (see endpoint_get_or_add()) - never a silent drop.
 *
 * THE BUDGET DOES NOT CLOSE IN THE WORST CASE, AND THAT IS ACCEPTED RATHER
 * THAN UNNOTICED. radiant_binding.h's RADIANT_BINDING_MAX is 8, and one
 * heart-rate binding alone announces four derived booleans; eight full
 * bindings cannot fit in sixteen endpoints and the ninth-onwards field logs
 * the warning and does not appear. Three reasons not to "fix" it by raising
 * this number:
 *
 *  - 16 is not ours to pick unilaterally. It must equal the CHIP side's
 *    BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER and
 *    CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT (trap 15: the latter sizes the
 *    Descriptor cluster's real server array, and too small means the Nth
 *    bridged endpoint enumerates with no cluster list at all - not a warning,
 *    not an error, just a broken entity). The glue static_asserts the three
 *    together; changing one alone is the failure this comment exists to stop.
 *  - Each slot is not free: a Descriptor instance, a DataVersion[] array and
 *    a shadow row per endpoint.
 *  - A household running eight simultaneous ANT+ sensors through one dongle
 *    is outside the radio budget of docs/radiant-bridge.md section 7 well
 *    before it is outside this table.
 *
 * So the ceiling is real, documented, and announced by the warning rather
 * than discovered as a missing entity.
 */
#if defined(CONFIG_RADIANT_MATTER_MAX_ENDPOINTS)
#define RADIANT_MATTER_MAX_ENDPOINTS (CONFIG_RADIANT_MATTER_MAX_ENDPOINTS + 0u)
#else
#define RADIANT_MATTER_MAX_ENDPOINTS 16u
#endif

/*
 * `endpoint_id` IS AN OPAQUE KEY, NOT A CHIP ENDPOINT NUMBER (trap 6).
 *
 * Assignment starts at 1 here, and on a real bridge CHIP endpoint 1 is the
 * Aggregator (nrf/applications/matter_bridge's
 * BRIDGE_AGGREGATOR_ENDPOINT_ID). The collision is resolved in the glue, by
 * mapping this id onto the first dynamic endpoint above the fixed ones - NOT
 * by renumbering here, because this numbering is what every test in
 * radiant/tests/src/test_matter.c asserts and because a data model that
 * knows a specific stack's fixed-endpoint layout has stopped being a data
 * model. Treat the value as "the Nth endpoint radiant asked for", and note
 * that trap 8 requires the glue to persist its own uuid -> CHIP id mapping
 * anyway, since Matter forbids reusing an id for a different device and this
 * table is RAM-backed and assigned in bind order.
 */
struct radiant_matter_endpoint {
	uint16_t endpoint_id;
	uint32_t source;      /* binding index */
	uint8_t  field_id;    /* stable within source */
	uint8_t  field_type;
	uint16_t device_type;
	bool     in_use;
	/* Created from a RADIANT_SAMPLE_DERIVED sample (a radiant_rules.c
	 * output) rather than a measurement. The glue keeps a derived
	 * endpoint's persisted UniqueID in its original form and adds the
	 * field type to a measured one's - see ant_bridge.cpp. */
	bool     derived;
};

uint16_t radiant_matter_endpoint_count(void);
const struct radiant_matter_endpoint *radiant_matter_endpoint_at(uint16_t i);

/*
 * Finds the endpoint carrying one (source, field_id, field_type), or NULL.
 * Endpoint numbers are assigned, not derived from any fixed identity.
 *
 * THE TYPE IS PART OF THE KEY. A field_id is unique per source only within
 * one producer: radiant_rules.c posts its derived booleans on the same source
 * from id 0 (RADIANT_RULE_FIELD_WORN), over the profile adapter's block, and
 * an Environment sensor's temperature is field 0 too. Keyed on
 * (source, field_id) alone, WORN on a thermometer was written to the
 * temperature endpoint, or turned it into an occupancy sensor when WORN
 * arrived first.
 */
const struct radiant_matter_endpoint *radiant_matter_endpoint_for(uint32_t source,
								  uint8_t field_id,
								  uint8_t field_type);

/* The seam a real Matter stack plugs into. Weak, so tests and a stack-free
 * build get a no-op that still exercises everything above it; an image with
 * CHIP overrides this with the real attribute write. */
void radiant_matter_attr_write(uint16_t endpoint_id, uint32_t cluster,
			       uint32_t attribute, int64_t value);

/* Drop every endpoint. Tests, and a factory reset. */
void radiant_matter_reset(void);

/*
 * The binding behind `source` was released (a paired sensor evicted to make
 * room for a new one). Its endpoints and deadband memory are freed so that the
 * next binding to reuse the index starts clean - without this the table only
 * grows, and a bridge that re-pairs often runs out of endpoints.
 *
 * Safe from any thread: it only flags the source, and the table itself is
 * changed on the sink's own thread before the next sample is handled - the
 * table has no lock and must not be written from two threads. Flagging comes
 * before the index can be rebound, and the rebound sensor's samples arrive
 * after it, so they always find the slots already freed.
 *
 * A freed endpoint's slot - and so its endpoint_id - is reused by the next
 * endpoint created. Fine for the reason the endpoint_id note above gives: the
 * glue keys its persisted identity on the sensor, never on this number.
 *
 * THE SOURCE STAYS FORGOTTEN: its samples (a departed sensor's, still queued)
 * create and write nothing until radiant_matter_admit_source() is called for
 * it. A caller of this function must therefore admit the source again when
 * the index is next bound.
 */
void radiant_matter_forget_source(uint32_t source);

/* The index `source` is bound again: its samples are handled as normal. A
 * no-op on a source that was never forgotten. Safe from any thread. */
void radiant_matter_admit_source(uint32_t source);

#ifdef __cplusplus
}
#endif

#endif /* RADIANT_MATTER_H_ */
