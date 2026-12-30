# SPDX-License-Identifier: Apache-2.0
#
# The radiant unit-test application.
#
# This is a standalone Zephyr application, deliberately not a subdirectory of
# the dongle build: it never includes the top-level CMakeLists.txt, so it has
# no sdk-ant dependency of any kind and the CI job that runs it needs no
# secret. That is the whole point - CI is the one place every C assertion in
# this project runs on every change, and it has to run on forks and on every
# pull request or the parallel core work has no gate at all. Locally,
# native_sim needs Linux (it does not build on Windows); see docs/testing.md.

cmake_minimum_required(VERSION 3.20.0)

# radiant is consumed here exactly as any third party would consume it:
# as a Zephyr module, before find_package(Zephyr), with CONFIG_RADIANT=y
# in prj.conf doing the selecting. This application therefore contains no
# application code of its own beyond the suites and the mock radio - which is
# what earns the module claim. It also means the module owns its source list
# and this file does not duplicate it; the duplicate that used to live here
# was one line per core module and a suite that silently stopped linking the
# module it tests still passes.
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/..")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(radiant_tests)

# ── Adding a test suite ─────────────────────────────────────────────────────
#
# Drop a .c file into src/ that declares its own ZTEST_SUITE(). Nothing else.
# The glob is CONFIGURE_DEPENDS, and twister configures from scratch on every
# run anyway, so a new file is picked up without editing this file. This is
# structured for a fan-out of parallel agents each owning one core module and
# one suite file: an explicit source list would make this file contested, and
# a contested file serialises the fan-out it exists to enable.
file(GLOB suite_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
# The one suite whose code is outside the module. See the end of this file.
set(RADIANT_TESTS_APPS_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/../../apps/common")
if(NOT EXISTS "${RADIANT_TESTS_APPS_COMMON}/ant_rgb_led_curve.c")
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_rgb_led_curve.c")
endif()
# Likewise, when radiant/ is built away from the rest of the repository.
if(NOT EXISTS "${RADIANT_TESTS_APPS_COMMON}/ant_health.c")
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_ant_health.c")
endif()
# test_bridge_parser.c and test_bridge_trace*.c include
# apps/common/ant_serial_bridge.c (parser only),
# whose quoted includes resolve beside it and through the ant/ forwarders below.
# The serial bridge is a dongle and asserts 32 channels, so a sized-down
# scenario (radiant.unit.ch4, CONFIG_RADIANT_MAX_CHANNELS=4) leaves it out too.
if(NOT EXISTS "${RADIANT_TESTS_APPS_COMMON}/ant_serial_bridge.c" OR
   NOT CONFIG_RADIANT_MAX_CHANNELS EQUAL 32)
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_bridge_parser.c")
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_bridge_trace.c"
                                "${CMAKE_CURRENT_SOURCE_DIR}/src/test_bridge_trace_sec.c")
endif()
# Suites whose fixtures address fixed channels above a sensor's count: the ED
# suite tracks eight and measures on channel 20, and the scheduler suite loads
# eight to thirty-two slots and indexes its logs by channel number. An index
# past a 4-slot array is memory corruption, not a skip, so they are left out
# rather than run. They run in every 32-channel scenario; the sized-down one
# proves the arrays shrink and every count-agnostic suite still passes.
if(NOT CONFIG_RADIANT_MAX_CHANNELS EQUAL 32)
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_ed.c"
                                "${CMAKE_CURRENT_SOURCE_DIR}/src/test_sched.c")
endif()
# The nRF54L15 DK hardware image (board conf boards/nrf54l15dk_nrf54l15_cpuapp.conf,
# scripts/run_ztest_hw.ps1) leaves out the two provenance seam suites: the FE-C
# slot-3 seam (test_profile_fec_tx_prov.c, package 2a) and the Bicycle Power
# client (test_profile_power.c, package 2b). They are platform-independent
# scheduler logic and run in full on native_sim in both provenance scenarios
# (radiant.unit.provenance and radiant.unit.provenance_psa). The DK image exists
# for the frozen vectors on CRACEN, and with both seam suites it overflows RAM
# by 25 KB (provenance package 5, ruled 2026-11-29). Every other board keeps them.
# The provenance glue's suite (test_prov_glue.c, package 6b: the latch, the
# settings record and the frozen latch and energy vectors, all platform-
# independent integer logic, and the application glue against the fake crypto
# backend) is left out of that image for the same reason, and so is the
# session layer's suite (test_prov_session.c, package 7a: its differential
# vectors are 1.7 MB of data, and the logic is platform independent), and so
# is the treadmill's (test_prov_treadmill.c, package 9: the same glue).
if(CONFIG_BOARD_NRF54L15DK)
  list(REMOVE_ITEM suite_sources "${CMAKE_CURRENT_SOURCE_DIR}/src/test_profile_fec_tx_prov.c"
                                "${CMAKE_CURRENT_SOURCE_DIR}/src/test_profile_power.c"
                                "${CMAKE_CURRENT_SOURCE_DIR}/src/test_prov_glue.c"
                                "${CMAKE_CURRENT_SOURCE_DIR}/src/test_prov_session.c"
                                "${CMAKE_CURRENT_SOURCE_DIR}/src/test_prov_treadmill.c")
endif()
target_sources(app PRIVATE ${suite_sources})

# ── The mock radio ──────────────────────────────────────────────────────────
#
# radiant/tests/fake_radio.c implements
# radiant/include/radiant/radiant_radio_hal.h against no hardware,
# and is what makes six of the seven core agents able to work in parallel
# without a board. It is the HAL implementation for this image, which is why
# prj.conf selects CONFIG_RADIANT_BACKEND_NONE: the module compiles no
# backend of its own and this file is the one definition of the eight entry
# points.
target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fake_radio.c")

# ── The mock NVM ────────────────────────────────────────────────────────────
#
# The same arrangement one layer up: fake_nvm.c implements include/radiant/radiant_node_nvm.h
# against RAM, so src/node/radiant_node_ident.c is compiled unmodified and the two
# things a real backend cannot be asked to do on demand - a power cycle and a
# write that fails - are callable from a suite.
#
# src/node/radiant_node_nvm_settings.c is deliberately NOT built here. It is the
# shipping backend (the settings subsystem over NVS) and it needs a storage
# partition this test application does not have; linking both would be a
# duplicate-symbol error, which is the same guard CONFIG_RADIANT_BACKEND_
# NONE provides for the radio.
target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fake_nvm.c")

# ── The mock entropy source ─────────────────────────────────────────────────
#
# And once more for radiant_sec_rng(): fake_rng.c is deterministic and can be
# told to fail, so radiant_node_ident_boot()'s first-boot provisioning (ADR 0020) is
# testable here. Conditional, unlike the two above, because the scenario with
# the fake OFF is a real configuration - every dongle, which has no entropy
# backend - and there src/radiant_sec.c's refusing radiant_sec_rng() is the
# definition, so linking this too would be a duplicate symbol.
if(CONFIG_RADIANT_TEST_FAKE_RNG)
  target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fake_rng.c")
endif()

# ── Device provenance's two seams ───────────────────────────────────────────
#
# With CONFIG_RADIANT_SEC_PROVENANCE the module compiles the core and the node
# port. The node port takes api_lock through radiant_ant_provenance_locked(),
# which lives in radiant_ant.c - not linked here - so fake_ant_lock.c supplies
# it, counting every take. And unless the scenario builds the PSA backend
# (radiant.unit.provenance_psa), fake_prov_crypto.c is the crypto seam:
# deterministic, countable and failable, for the transport suites.
#
# With the PSA backend, prov_set1_runner.c replays frozen vector set 1
# (tools/vectors/provenance/set1/, generated into prov_set1_vectors.h by
# tools/gen_provenance_c_vectors.py) through the core for
# src/test_provenance_vectors.c; the nRF52840 self-test (prov_selftest) runs
# its objects half too. It needs real signatures, so it is not built against
# the fake backend.
if(CONFIG_RADIANT_SEC_PROVENANCE)
  target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fake_ant_lock.c")
  if(NOT CONFIG_RADIANT_SEC_PROVENANCE_PSA)
    target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/fake_prov_crypto.c")
  else()
    target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/prov_set1_runner.c")
  endif()
  # The provenance glue (package 6b): the measurement side in src/profiles,
  # kernel-free, and the power nodes' application glue in apps/common, which
  # test_prov_glue.c drives against the node port and the two slot seams.
  # Not on the nRF54L15 DK image (see the suite list above).
  if(NOT CONFIG_BOARD_NRF54L15DK)
    target_sources(app PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_provenance.c"
      "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_provenance_scale.c")
    # The session layer's differential vectors (package 7a,
    # tools/gen_prov_session_c_vectors.py) need real signatures and the
    # reference's ephemeral keys: the PSA backend with its test hooks.
    if(CONFIG_RADIANT_SEC_PROVENANCE_PSA)
      target_sources(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/prov_session_runner.c")
    endif()
    if(EXISTS "${RADIANT_TESTS_APPS_COMMON}/prov_glue.c")
      target_sources(app PRIVATE "${RADIANT_TESTS_APPS_COMMON}/prov_glue.c")
      target_include_directories(app PRIVATE "${RADIANT_TESTS_APPS_COMMON}")
      target_compile_definitions(app PRIVATE RADIANT_TESTS_HAVE_PROV_GLUE=1)
      # The treadmill's half (package 9): its distance update and its class 3
      # configuration, kernel-free, which test_prov_treadmill.c drives
      # through the same glue on the FE-C slot-3 seam; and its state module
      # (also kernel-free), whose legacy distance must track the signed one
      # (ruling R151).
      set(RADIANT_TESTS_APPS_TREADMILL "${CMAKE_CURRENT_SOURCE_DIR}/../../apps/treadmill/src")
      if(EXISTS "${RADIANT_TESTS_APPS_TREADMILL}/treadmill_prov.c")
        # treadmill_energy.c is the state module's calorie estimate, which
        # its tick calls (also kernel-free).
        target_sources(app PRIVATE "${RADIANT_TESTS_APPS_TREADMILL}/treadmill_prov.c"
                                   "${RADIANT_TESTS_APPS_TREADMILL}/treadmill_state.c"
                                   "${RADIANT_TESTS_APPS_TREADMILL}/treadmill_energy.c")
        target_include_directories(app PRIVATE "${RADIANT_TESTS_APPS_TREADMILL}")
        target_compile_definitions(app PRIVATE RADIANT_TESTS_HAVE_TREADMILL_PROV=1)
      endif()
    endif()
  endif()
endif()

# ── src/profiles ────────────────────────────────────────────────────────────
#
# The RadiANT telemetry envelope (device type 0x60): docs/radiant-telemetry.md
# in code. Compiled into THIS APPLICATION rather than into the radiant
# module, and the directory boundary is the reason, not convenience:
# docs/decisions.md#adr-0002 draws its read-scope line at a path.
# radiant/** is strict clean-room; src/profiles/ is the pragmatic side,
# where an implementer may read a page-layout table. A profile encoder that
# linked into the link layer would erase that boundary, so it does not.
#
# (Phase E itself read no gated document at all - it is derived entirely from
# docs/radiant-telemetry.md, which is this project's own specification. The
# separation is structural, so that the next profile author inherits it.)
#
# Listed explicitly rather than globbed: unlike src/ above, this is a library
# and not a suite drop box, and a new file here is a deliberate act.
# radiant_profile_handoff.c and radiant_profile_schedule.c are the two files here that include a
# radiant header: the page codecs are pure, but applying a handoff means
# driving a channel and announcing a clock accuracy means widening one, and a
# format with no consumer would not have been worth specifying. The dependency
# still runs application -> core, which is the direction the module boundary
# permits: these files live inside radiant/src/profiles/ now (they used to
# reach here from outside the module entirely), but radiant's own
# CMakeLists.txt does not compile them into the module's library - only an
# application that lists them, as this one does, links them at all.
target_sources(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_bits.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_telemetry.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_sched.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_handoff.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_schedule.c"
  # The ANT+ compatibility profiles (compat-C5): heart rate 0x78 and bicycle
  # power 0x0B, the common pages they share, and the compat client that inserts
  # the RadiANT beacon and attestation pages through radiant_profile_sched.c's seam.
  #
  # radiant_profile_compat.c is the THIRD file here that includes a radiant header,
  # and it is the only one of the four that does. That is the boundary the phase
  # exists to draw: radiant_profile_hr.c and radiant_profile_power.c reach no radiant
  # header even transitively, so "the profile modules never call radiant_sec" is
  # a property of the include graph rather than a rule somebody remembers.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_common.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_compat.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_hr.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_power.c"
  # The one energy accumulator a power device keeps (docs/radiant-provenance-spec.md
  # 12.1.8): kernel-free, no radiant header, the legacy pair power.c and the
  # FE-C transmitter copy. Listed for the reason the radiant_profile_rd.c line
  # below records.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_energy.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_tracker.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_controls.c"
  # Bike Radar (0x28): codecs plus a master. Listed for the reason the
  # radiant_profile_rd.c line below records - the suites are globbed and the
  # implementations are not.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_radar.c"
  # Bike Lights (0x23/0x24): page codecs. Listed for the same reason.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_light.c"
  # The light side (radiant_light_master). Listed for the same reason.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_light_master.c"
  # Group sync across riders (radiant_light_sync), which the master links. Same.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_light_sync.c"
  # Its beacon between riders (radiant_light_beacon). Same.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_light_beacon.c"
  # The controller side for one light (radiant_light_controller). Same.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_light_controller.c"
  # Weight Scale (0x77): page codecs plus a master. Listed for the reason the
  # radiant_profile_rd.c line below records - test_profile_scale.c is globbed
  # into every unit image, and without this line all of them fail to link.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_scale.c"
  # Shifting (0x22): page codecs plus a leader. Listed for the same reason.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_shift.c"
  # Standby beacon policy (docs/radiant-shifting.md section 8): no radiant
  # header. Suite: src/test_profile_standby.c.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_standby.c"
  # Running dynamics. Listed here for the same reason as its two neighbours -
  # src/test_profile_rd.c is in this application's test sources, so leaving the
  # implementation out is a link error, not a missing test. It was exactly that
  # for a while: the RD phase added the decoder, the adapter in src/bridge and
  # the test, and the adapter's own CMake entry below, but never this line.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_rd.c"
  # The session-leader state machines (strap, HR-RD display, pod display).
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_rd_session.c"
  # The Matter plan's packages A and B: the two page codecs that give the
  # derived booleans a source. radiant_profile_fec.c is Fitness Equipment (0x11), the
  # indoor-trainer path, whose page 16 carries an explicit equipment STATE -
  # a more direct "bike in use" than inferring from an accumulator.
  # radiant_profile_env.c is Environment (0x19), which is a thermometer and nothing
  # else; everything else environmental arrives on common page 84 instead,
  # which is why package C exists.
  #
  # Both are pure page codecs reaching no radiant header, the same claim
  # radiant_profile_hr.c and radiant_profile_power.c make about themselves. Listed here for
  # the reason the radiant_profile_rd.c line above records: the suites are globbed and
  # the implementations are not, so a missing line here is a link error rather
  # than a missing test, and this file has already been that once.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_fec.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_env.c"
  # The treadmill's two masters. radiant_profile_fec_tx.c is the TRANSMIT half of
  # 0x11, deliberately a separate translation unit from radiant_profile_fec.c above
  # (the same split radiant_profile_power_decode.c makes) so that a receiver links a
  # decoder and a treadmill links an encoder and neither drags in the other.
  # radiant_profile_sdm.c is Stride Based Speed and Distance, 0x7C, which had no
  # implementation anywhere in this tree before apps/treadmill.
  #
  # Both are pure page codecs plus a radiant_profile_sched client, reaching no radiant
  # header - the same claim the four files above make. Listed here for the
  # reason the radiant_profile_rd.c line records: the suites are globbed and the
  # implementations are not.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_fec_tx.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_sdm.c"
  # Bike Speed and Cadence (0x79/0x7A/0x7B): pure receive-side codec and
  # calculator, no radiant header. Suite: src/test_profile_bsc.c.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_bsc.c"
  # Light Electric Vehicle (0x14): page codecs, the master and the display
  # side, no radiant header. Suite: src/test_profile_lev.c.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_lev.c"
  # Bicycle Power's page 0x10 decoder, deliberately NOT in radiant_profile_power.c -
  # see that file's own note. This application links both halves; a receiver
  # links only this one.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_power_decode.c"
  # Layer D (compat-C7): the over-air enrolment window. The FOURTH file here
  # that includes a radiant header, and the second that has to - adding a
  # keyholder is a key operation. It names no page number and no frame index,
  # so the boundary radiant_profile_compat.c draws is not widened by it.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_enrol.c"
  # Layer C (compat-C8): the private-mode switch. The FIFTH file here that
  # includes a radiant header and the third that has to - deriving the
  # locator needs K_id and verifying a command needs K_cmd, and both live where
  # the root key does. It names no page number of its own: the announcement is
  # two frames of the beacon page's set, which radiant_profile_compat.h already owns.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_private.c"
  # Adaptive frequency (RF-7): choosing a quieter RF index from the
  # channel-quality map, and announcing the move on page 0x13 before it happens.
  # The SIXTH file here that includes a radiant header and the fourth that
  # has to - it reads radiant_chanmap.h, which is the map ADR 0012 selects from,
  # and radiant_radio_hal.h for the index range. It reaches no scheduler and no
  # search header on purpose: "discovery never moves" is a property of the
  # include graph here, not a rule somebody remembers.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_freq.c"
  # Response slots and the reliable-command state machine (RF-8): section 9's
  # idempotency rule, the inline tag at both widths, and the downlink window
  # radiant_profile_schedule.c has been announcing since RF-5a. The SEVENTH file here
  # that includes a radiant header and the fifth that has to - verifying a
  # command needs a key, and arming a listen slot needs the scheduler. It adds
  # no slot kind to radiant_sched.c and reaches no search header: a response
  # slot is an ordinary bounded receive window, which is the claim
  # test_command.c exists to keep honest.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/profiles/radiant_profile_command.c"
)

# ── radiant/src/bridge ──────────────────────────────────────────────────
#
# The sample bus and sink registry (P5 of the multiprotocol plan; see
# docs/radiant-bridge.md sections 3-4). Reaches no radiant header, same
# claim radiant/src/profiles/radiant_profile_hr.c makes about itself - this is
# the layer above the profile decoder, and section 2's amended rule 3 draws
# the line there.
target_sources(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_bridge.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_hr_adapter.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_bsc_adapter.c"
  # The running-dynamics adapter. It includes include/radiant/radiant_profile_rd.h for the
  # two page decoders rather than re-deriving the bit splits, which is why the
  # src/profiles include directory above is not optional for this file.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_rd_adapter.c"
  # The bike radar adapter (0x28): nearest target, threat, the 2 s
  # target-unavailable timeout. Includes radiant_profile_radar.h for the codecs.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_radar_adapter.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_light_adapter.c"
  # P6: the binding table (section 5) and the rule evaluator (section 6.1/6.2).
  # radiant_rules.c registers itself as an ordinary RADIANT_SINK_DEFINE()
  # sink, so it needs nothing from CMake beyond being compiled and linked -
  # the ITERABLE_SECTION_ROM(radiant_sink, ...) fragment below already covers
  # every sink in this application, this one included.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_binding.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_rules.c"
  # Section 6.3-6.5 personalisation: the zone thresholds radiant_rules.c
  # uses, prior or per-strap. src/test_hr_profile.c is its suite.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_hr_profile.c"
  # The endpoint-name formatter. A pure function over three static tables and
  # NOT a sink, which is why it needs no registration anywhere: both sinks that
  # want a name call it directly. src/test_naming.c is its suite.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_naming.c"
  # The liveness table: the only producer of RADIANT_SAMPLE_STALE, which
  # radiant_rules.c has honoured since P6 with nothing in the tree setting it.
  # Another ordinary RADIANT_SINK_DEFINE() sink, so like radiant_rules.c it
  # needs nothing from CMake beyond this line.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_liveness.c"
  # P7: the Matter plane's type map and endpoint model (section 8.1). Another
  # ordinary sink, and deliberately NOT the Matter stack - see the header.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_matter.c"
  # The Matter plan's packages A, B and C: three more profile adapters on the
  # radiant_hr_adapter.c contract. Each includes its page codec's header from
  # src/profiles rather than re-deriving the bit splits, which is why the
  # src/profiles include directory above is not optional for them either.
  #
  # radiant_common_adapter.c is the odd one and worth the sentence: it is not
  # a device-type adapter at all. ANT+ Common Data Pages Rev 3.1 Table 4-1
  # keys pages 0x40-0x5D on the channel's TRANSMISSION TYPE rather than on the
  # device type, so page 84's weather data is legal on a heart-rate strap or a
  # bike light, and this decoder therefore runs on every bound channel
  # alongside whichever profile adapter owns it. That is the one case in the
  # tree where two producers write one source, and it is why radiant_bridge.h
  # carries a field_id allocation block.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_power_adapter.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_env_adapter.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_common_adapter.c"
  # The self channels' decisions (apps/dongle_thread/src/self_channels.c keeps
  # only the radiant_ant_* calls). Pure functions; src/test_self_policy.c.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_self_policy.c"
  # mqtt_sink.c's owed-offline list. Pure; src/test_owed.c.
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_owed.c"
)
# The linker fragment RADIANT_SINK_DEFINE()'s STRUCT_SECTION_ITERABLE needs -
# see the comment in radiant_bridge_sections.ld for why this is not optional.
zephyr_linker_sources(SECTIONS "${CMAKE_CURRENT_SOURCE_DIR}/../src/bridge/radiant_bridge_sections.ld")

# ── radiant/src/node ────────────────────────────────────────────────────
#
# The hostless node's identity, epoch and pairing scalar (compat-C6):
# docs/decisions.md#adr-0009 in code.
#
# Not part of radiant's own library, for the reason the ADR gives in its
# decision 7, not for convenience: radiant is TOLD an epoch and refuses
# one that has not advanced, and putting the persistence inside its library
# would hand every consumer of the module a flash dependency and a storage
# backend to serve one class of node. So the dependency still runs
# application -> core, the same direction as before this directory moved
# inside radiant/src/ - only an application that lists radiant_node_ident.c
# itself, as this one does, links it. There is no new core entry point for a
# node-derived epoch: radiant_node_ident.c calls radiant_sec_set_epoch(), which is the
# same function the host adapter calls with a host-supplied value.
target_sources(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/node/radiant_node_ident.c"
)

# This directory, so a suite writes #include "fake_radio.h" rather than
# #include "../fake_radio.h". Suites live in src/ and the mock does not, so
# without this every suite author gets the relative path wrong exactly once.
#
# Nothing else is needed: the module's own zephyr_include_directories() puts
# radiant/include - and only that, now - on the search path for this
# target too. There used to be a second entry, ../src, for <radiant/radiant_ant.h> and
# the generated radiant/include/radiant/radiant_wire.h; radiant_event.c reads radiant_msg.h and
# radiant_wire.h instead now, both inside radiant/include, so no suite
# here has ever needed the application's src/ at all.
target_include_directories(app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# ── radiant/src/radiant_addr_split.c ────────────────────────────────────────
#
# The nRF backend's software address match (ADR 0019). The backend itself is
# not in this image (CONFIG_RADIANT_BACKEND_NONE), so the module does not
# compile this file here; it is pure, and src/test_addr_split.c is its suite.
# The suite includes the private header by relative path rather than putting
# all of radiant/src on the search path - see the note just above.
target_sources(app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../src/radiant_addr_split.c")

# ── apps/common: the activity indicators' arithmetic ────────────────────────
#
# The one file from apps/common this application links, and the split in
# apps/common/ant_rgb_led_curve.h exists to make exactly this possible: it
# reaches no Zephyr header and no Kconfig symbol, so it compiles here with no
# fake LED driver and no CONFIG_ANT_DONGLE_RGB_LED.
#
# BOTH its consumers are unlistable here for the same reason, which is why the
# split earns its keep twice over: ant_rgb_led.c resolves a real led_strip
# device from a `rgb-led0` alias, and ant_heartbeat_led.c a real GPIO from
# `led0`. No test image has either, and adding them here would be a build error
# rather than more coverage.
#
# Listed explicitly, like every implementation above: src/ is globbed and
# implementations are not, so a missing line here is a link error rather than a
# silently missing test.
#
# Guarded so this suite still configures when radiant/ is built on its own, away
# from the rest of the repository. CI's import-smoke job does exactly that.
if(EXISTS "${RADIANT_TESTS_APPS_COMMON}/ant_rgb_led_curve.c")
  target_sources(app PRIVATE "${RADIANT_TESTS_APPS_COMMON}/ant_rgb_led_curve.c")
  target_include_directories(app PRIVATE "${RADIANT_TESTS_APPS_COMMON}")
endif()

# ant_health.c: pulled into src/test_ant_health.c by relative include, so its
# "radiant_wire.h" resolves through the forwarding header beside it.
if(EXISTS "${RADIANT_TESTS_APPS_COMMON}/ant_health.c")
  target_include_directories(app PRIVATE "${RADIANT_TESTS_APPS_COMMON}/ant")
endif()
