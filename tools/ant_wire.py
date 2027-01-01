# SPDX-License-Identifier: Apache-2.0
"""ANT serial protocol constants and lookup tables.

DO NOT EDIT - generated from protocol/ant_wire.yaml
by scripts/gen_ant_wire.py. Edit the YAML and re-run the generator;
`scripts/gen_ant_wire.py --check` fails the build if these drift apart.

Source of truth: protocol/ant_wire.yaml
Naming authority: ANT Message Protocol and Usage Rev 5.1 (D00000652)
Human-readable companion: docs/ant-serial-protocol.md

Standard library only, and no imports at all - this module is meant to be
copied into another project on its own. The names are the bare sdk-ant
spellings rather than the RADIANT_WIRE_ ones the C header uses: the prefix
exists to dodge a C preprocessor collision, and Python already has module
namespaces.

Nothing here describes the on-air link layer - this is bytes on a USB bulk
endpoint or a UART, and nothing else.
"""

# ---------------------------------------------------------------------------
# Framing
# The checksum is the XOR of every byte of the frame from the SYNC byte through
# the last payload byte, inclusive. Leaving SYNC out of the sum yields a value
# that differs by exactly 0xA4, so two implementations that both omit it agree
# with each other perfectly and with nobody else.
# ---------------------------------------------------------------------------

# SYNC byte on every frame the host sends and on every frame this dongle sends.
# The only value the parser resynchronises on. [bridge]
SYNC_TX = 0xA4

# Alternate SYNC used by the bidirectional/asynchronous serial variants of the
# protocol. Never emitted or accepted by this dongle; recorded so a parser can
# recognise and reject it. [rev5.1 sec 7.1 + verify:sdk-ant-shim]
SYNC_RX = 0xA5

# Bytes of frame around the payload: SYNC + LEN + ID + checksum. Total frame
# length is LEN + 4. [bridge]
MSG_OVERHEAD = 4

# Largest value the LEN byte may carry. src/usb_ant_class.c:30 states it
# outright - 'a size byte's worth of body at its MESG_MAX_SIZE_VALUE maximum of
# 38' - and both USB class files size their frame buffer from the resulting 42.
# An earlier draft of this file said 20, reasoning from the encryption path:
# one info-type byte plus ENCRYPTION_USER_DATA_SIZE fills exactly 20, and
# ant_features.py calls that 'the longest message the parser ever sees'. That
# is the longest message the *host* sends, not the ceiling. An advanced-burst
# data message is one channel byte plus ADV_BURST_BLOCK_MAX, so LEN reaches 25
# on its own, and an extended receive message adds a flag byte plus three
# appended fields on top of a payload. Sizing msg_body[] from 20 makes
# handle_burst() see size = 19, fail its size % 8 check, and silently reject
# every 24-byte burst packet. [src/usb_ant_class.c:30]
MAX_SIZE_VALUE = 38

# MAX_SIZE_VALUE minus the leading channel/index byte that almost every message
# carries. [src/usb_ant_class.c:30, bridge]
MAX_DATA_SIZE = 37

# MAX_DATA_SIZE + MSG_OVERHEAD, and a trap: it is one byte SHORT of the largest
# frame that can legally arrive, because the LEN byte is allowed to reach
# MAX_SIZE_VALUE, which counts the channel byte that MAX_DATA_SIZE does not. A
# full extended-data message sized from this writes its checksum one past the
# end of the buffer and hands the USB layer a length one over it - from sdk-
# ant's work queue thread. Size buffers from MAX_FRAME_SIZE, never from this.
# [bridge]
MESG_MAX_SIZE = 41

# MAX_SIZE_VALUE + MSG_OVERHEAD. The correct buffer size, and the 42 both USB
# class files independently quote. [src/usb_ant_class.c:30,
# src/usb_ant_class_next.c:55]
MAX_FRAME_SIZE = 42

# An ANT data payload: 8 bytes, on air and on the wire. Also the width of a
# selective-data-update mask. [stub]
ANT_MAX_PAYLOAD_SIZE = 8

# The leading channel-number byte. Several reply sizes are written as <payload>
# + CHANNEL_NUM_SIZE precisely because the reply leads with an index that is
# not part of the data. [bridge]
CHANNEL_NUM_SIZE = 1

# Largest advanced-burst block in one serial frame. Plain burst carries 8;
# advanced burst carries 8, 16 or 24. [bridge]
ADV_BURST_BLOCK_MAX = 24

# ---------------------------------------------------------------------------
# Message identifiers
# ---------------------------------------------------------------------------

# Reserved: never a valid message id. [rev5.1 sec 9.3 + verify:sdk-ant-shim]
MESG_INVALID_ID = 0x00

# Not a frame. Byte 1 of a RESPONSE_EVENT payload is 0x01 when the message is
# an unsolicited channel event rather than a reply to a command; the event code
# is byte 2. [bridge, tools (ant_wire.MESG_EVENT_ID)]
MESG_EVENT_ID = 0x01

# Null-padded ASCII version string, MESG_VERSION_SIZE bytes. Requested with
# MESG_REQUEST. A stub build answers STUB0.01B00, which is deliberately not a
# real ANT version string. [tools]
MESG_VERSION_ID = 0x3E

# [channel, message id or 0x01, code]. Every command gets one, and every
# channel event arrives as one with 0x01 in the middle byte. [bridge]
MESG_RESPONSE_EVENT_ID = 0x40

# [channel]. Refused with CHANNEL_IN_WRONG_STATE until the channel has actually
# closed - a close is asynchronous. [tools]
MESG_UNASSIGN_CHANNEL_ID = 0x41

# [channel, channel type, network, (extended assignment)]. The fourth byte is
# optional and defaults to 0x00. [bridge, tools]
MESG_ASSIGN_CHANNEL_ID = 0x42

# [channel, period lo, period hi] in 1/32768 s counts. 8070 is the ANT+ heart-
# rate period, 8182 the power period. [bridge, tools]
MESG_CHANNEL_MESG_PERIOD_ID = 0x43

# [channel, timeout] in 2.5 s increments; 0xFF means never time out. [bridge,
# tools]
MESG_CHANNEL_SEARCH_TIMEOUT_ID = 0x44

# [channel, offset from 2400 MHz]. ANT+ is 57, i.e. 2457 MHz. [bridge, tools]
MESG_CHANNEL_RADIO_FREQ_ID = 0x45

# [network number, key[8]]. The key travels host to dongle, which is why no
# build of this firmware needs a network-key secret. [bridge, tools]
MESG_NETWORK_KEY_ID = 0x46

# [filler, level]. Device-wide transmit power - what ANT_SetTransmitPower()
# sends, and what Zwift calls while setting up a search. Answering it with
# INVALID_MESSAGE stalls the search. [bridge, readme]
MESG_RADIO_TX_POWER_ID = 0x47

# Continuous-wave test transmit. Not bridged. [rev5.1 sec 9.5, host-api]
MESG_RADIO_CW_MODE_ID = 0x48

# [channel, waveform lo, waveform hi]. Search duty cycle. [bridge]
MESG_SEARCH_WAVEFORM_ID = 0x49

# Resets the ANT protocol stack, NOT the MCU. Answered with the startup message
# and no RESPONSE_EVENT. Rebooting here drops the device off the bus and every
# host session begins with this. [bridge, tools]
MESG_SYSTEM_RESET_ID = 0x4A

# [channel]. [bridge, tools]
MESG_OPEN_CHANNEL_ID = 0x4B

# [channel]. Asynchronous: the channel is not free until EVENT_CHANNEL_CLOSED
# arrives. [bridge, tools]
MESG_CLOSE_CHANNEL_ID = 0x4C

# [channel or index, requested message id]. The reply is the requested message;
# a refusal is a RESPONSE_EVENT naming 0x4D. For several messages the first
# byte is not a channel at all - it is a mask number, an encryption info type,
# or 0/1 for advanced burst capabilities/configuration. [bridge, tools]
MESG_REQUEST_ID = 0x4D

# [channel, data[8]] outbound. Inbound it may carry the extended fields after
# the payload - see ext_flags. [bridge, tools]
MESG_BROADCAST_DATA_ID = 0x4E

# [channel, data[8]]. The message a host sends to set trainer resistance; the
# outcome arrives later as EVENT_TRANSFER_TX_COMPLETED or
# EVENT_TRANSFER_TX_FAILED. [bridge, tools]
MESG_ACKNOWLEDGED_DATA_ID = 0x4F

# [seq<<5 | channel, data[8]], bit 7 of byte 0 marks the last packet. Only bits
# 0-4 are the channel number, which is why 32 channels is the serial protocol's
# natural ceiling. No per-packet acknowledgement on success. [bridge, tools]
MESG_BURST_DATA_ID = 0x50

# [channel, device number lo, device number hi, device type, transmission
# type]. All-zero is the wildcard that matches anything. [bridge, tools]
MESG_CHANNEL_ID_ID = 0x51

# [channel, status]. Requested with MESG_REQUEST. [bridge, tools]
MESG_CHANNEL_STATUS_ID = 0x52

# Enter continuous-wave test mode. Not bridged. [rev5.1 sec 9.5, host-api]
MESG_RADIO_CW_INIT_ID = 0x53

# What the ANT *stack* can do - a superset of what the bridge implements.
# Requested with MESG_REQUEST. See the capabilities section for the byte and
# bit layout, and for the exact reply this firmware gives. [bridge, observed]
MESG_CAPABILITIES_ID = 0x54

# [filler, mode] on the way in, [channel, mode] on the way back. Dispatched at
# apps/common/ant_serial_bridge.c and requested in handle_request(). A Nordic
# extension: not in Rev 5.1, and no witness inside this repository - the id was
# recovered by the Wave 2 shim and is BUILD_ASSERTed in
# apps/common/ant_radio_sdk_ant.c. [sdk-ant-shim + verify:sdk-ant-shim]
MESG_CHANNEL_CRC_MODE_ID = 0x58

# [channel, device number lo, device number hi, device type, transmission type,
# list index]. [bridge]
MESG_ID_LIST_ADD_ID = 0x59

# [channel, list size, include/exclude flag]. [bridge]
MESG_ID_LIST_CONFIG_ID = 0x5A

# Background scanning. Bridged as of 2026-08-10: refuses with
# RADIANT_WIRE_CLOSE_ALL_CHANNELS unless every channel is closed, then opens
# channel 0 as a background-scan slave - the same mechanism
# MESG_ASSIGN_CHANNEL's extended byte already reaches, one message at a time.
# Rev 5.1 sec 9.5.4.5 scans with channel 0 as the host assigned and configured
# it, so an assigned channel 0 keeps its type, network, channel ID, RF and
# period across the reassign (its ID list, low-priority timeout and search
# priority return to defaults); a master channel 0 is refused with
# CHANNEL_IN_WRONG_STATE. An unassigned channel 0 becomes a wildcard slave on
# network 0 at the default RF, as before. The optional synchronous-channel-
# packets-only byte is accepted and ignored; reporting everything is a superset
# of the restricted subset. radiant backend only - the capabilities reply
# advertises this on radiant and OFF elsewhere, which is why a host with the
# call (ANT_OpenRxScanMode) sends it only there. [bridge]
MESG_OPEN_RX_SCAN_MODE_ID = 0x5B

# Legacy extended broadcast: channel id inline instead of behind a flag byte.
# Superseded by MESG_ANTLIB_CONFIG's flag mechanism; this dongle never emits
# it. [rev5.1 sec 9.5, host-api]
MESG_EXT_BROADCAST_DATA_ID = 0x5D

# Legacy extended acknowledged data. See MESG_EXT_BROADCAST_DATA_ID. [rev5.1
# sec 9.5, host-api]
MESG_EXT_ACKNOWLEDGED_DATA_ID = 0x5E

# Legacy extended burst data. See MESG_EXT_BROADCAST_DATA_ID. [rev5.1 sec 9.5,
# host-api]
MESG_EXT_BURST_DATA_ID = 0x5F

# [channel, level] or [channel, level, custom]. Per-channel transmit power.
# Only takes on an assigned channel, so the bridge holds the requested level
# and reapplies it after each successful assign. The third byte is an extension
# of this firmware's and is read only when the level carries
# RADIO_TX_POWER_LVL_CUSTOM: that level names a raw radio register value and
# there is nowhere else on the wire to put one, so without it the custom level
# silently means register 0. No retail stick sends three bytes and none needs
# to - a two-byte message means exactly what it always did. [bridge, readme]
MESG_CHANNEL_RADIO_TX_POWER_ID = 0x60

# The device serial number. Asked for with MESG_REQUEST and answered with this
# id carrying a 4-byte little-endian serial. Zwift asks for it right after its
# SYSTEM_RESET. A bare 0x61 frame sent as a command does nothing and is
# answered INVALID_MESSAGE, as the conformance transcripts pin. The serial
# comes from radiant_ant_serial_number_get(). A backend that has none (sdk-ant)
# refuses the request with INVALID_MESSAGE and does not set
# CAPABILITIES_SERIAL_NUMBER_ENABLED. REQUEST REPLY, a different shape from the
# command above: 4 bytes (MESG_SERIAL_NUM_SIZE), selected by nothing - there is
# only one shape. One shape. The Garmin stick's reply in that capture is
# a40461069f52000a, i.e. LEN 4 and serial 0x00529F06 sent low byte first.
# [rev5.1 sec 9.5, observed captures/zwift-20261111-193805.pcap + verify:sdk-
# ant-shim]
MESG_GET_SERIAL_NUM_ID = 0x61

# [channel, timeout]. Low-priority search timeout, in 2.5 s increments.
# [bridge]
MESG_SET_LP_SEARCH_TIMEOUT_ID = 0x63

# Set the channel's device number from the device's own serial number. Implied
# by the ANT_DLL export ANT_SetSerialNumChannelId, which the archive's export
# table left unmapped. Not bridged. Both neighbours in the id sequence are
# confirmed by that same export table (0x63
# ANT_SetLowPriorityChannelSearchTimeout, 0x66 ANT_RxExtMesgsEnable), which is
# the corroboration this value rests on. [rev5.1 sec 9.5 + verify:sdk-ant-shim]
MESG_SERIAL_NUM_SET_CHANNEL_ID_ID = 0x65

# [filler, enable]. The older, narrower way of asking for the channel id on
# every received message; the bridge maps it onto lib config bit
# MESG_OUT_INC_DEVICE_ID. Hosts still send it instead of 0x6E, and without it
# every broadcast arrives anonymous. [bridge]
MESG_RX_EXT_MESGS_ENABLE_ID = 0x66

# Not bridged, and the LED capability bit is reported OFF - which is why a host
# that has ANT_EnableLED never sends it. [readme]
MESG_ENABLE_LED_FLASH_ID = 0x68

# Force the crystal oscillator on. Implied by the ANT_DLL export
# ANT_CrystalEnable, which Zwift resolves and the archive's export table left
# unmapped. Not bridged. The adjacent 0x6E is confirmed by that export table
# (ANT_LibConfigCustom), which is the corroboration this value rests on.
# [rev5.1 sec 9.5 + verify:sdk-ant-shim]
MESG_XTAL_ENABLE_ID = 0x6D

# [filler, config bits]. Sets the extended output fields to exactly these bits,
# replacing the previous value (so 0xE0 then 0x80 leaves 0x80). Zero clears
# everything - there is no separate clear message on the wire. 0xE0 is channel
# id + RSSI + RX timestamp; 0x80 is device id only. An unknown bit is refused
# with no side effect. [bridge, tools]
MESG_ANTLIB_CONFIG_ID = 0x6E

# [reason]. Sent once after the stack has reset. A host that does not see this
# concludes the dongle is dead. [bridge, tools]
MESG_STARTUP_MESG_ID = 0x6F

# [channel, freq0, freq1, freq2]. Frequency-agility hop table. [bridge]
MESG_AUTO_FREQ_CONFIG_ID = 0x70

# [channel, threshold, (custom threshold)]. Proximity search: only acquire
# something close by. threshold 0 is off, 1..10 are bins, 1 the closest (bin n
# accepts a frame at or above -44 - 4 (n - 1) dBm on radiant, Nordic's
# approximate nRF51 figures; the Message Protocol publishes no table); 11 and
# up are refused except 0x80. One-shot: an acquisition clears it, a search
# timeout keeps it. The Message Protocol defines two bytes; the optional third
# is Nordic's custom threshold, used only when threshold is 0x80 (a positive
# magnitude, 60 = -60 dBm, inferred) and ignored otherwise. Android's ANT
# service sends five bytes (observed, all zero after the channel); the last two
# are ignored. [bridge, rev5.1 sec 9.5.2.22 + sec 6.4]
MESG_PROX_SEARCH_CONFIG_ID = 0x71

# Same header byte as MESG_BURST_DATA, but 8, 16 or 24 data bytes. Accepting
# this while never bridging 0x78 gives a dongle that takes 24-byte host blocks
# and can never send one. [bridge, readme]
MESG_ADV_BURST_DATA_ID = 0x72

# Not bridged - sdk-ant exposes no API for it - and correspondingly NOT
# advertised in the capabilities reply. The one advanced-options-3 bit that is
# honestly zero. [tools, readme]
MESG_EVENT_BUFFERING_CONFIG_ID = 0x74

# [channel, priority]. [bridge, rev5.1 sec 9.5 + verify:sdk-ant-shim]
MESG_SET_SEARCH_CH_PRIORITY_ID = 0x75

# [network number, key[16]]. Not bridged, and listed because it carries a key:
# the host trace, the parser-buffer wipe and the Zwift shim's log mask
# everything after the network number. Rev 5.1 sec 9.5.2.25
# (ANT_Set128BitNetworkKey). [rev5.1 sec 9.5.2.25]
MESG_SET_128BIT_NETWORK_KEY_ID = 0x76

# Advertised in the capabilities reply and deliberately not bridged: sdk-ant
# has no single-chip API for it. Clearing the bit instead would make this
# dongle report something no ANTUSB-m reports. [tools, readme]
MESG_HIGH_DUTY_SEARCH_MODE_ID = 0x77

# [filler, enable, rf payload size, required modes, 0, 0, optional modes, 0, 0,
# (stall lo, stall hi, retry extension)]. Requesting it with index 0 returns
# capabilities, with index 1 the current configuration - and the reply drops
# the enable byte the command carried. REQUEST REPLY, a different shape from
# the command above: 0x00 -> 4 bytes
# (MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE); 0x01 -> 10 bytes
# (MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE), selected by byte 0 of the
# MESG_REQUEST that asked, which the reply does not repeat.
# apps/common/ant_serial_bridge.c picks the reply length from byte 0 of the
# MESG_REQUEST - `ch ? ..._REQ_CONFIG_SIZE : ..._REQ_CAPABILITIES_SIZE` - and
# neither reply repeats that byte, so nothing in the reply says which of the
# two it is. Pairing it with the request that drew it is the only way to know,
# and that is a fact about this message rather than a limitation of any reader.
# [bridge, tools]
MESG_CONFIG_ADV_BURST_ID = 0x78

# Command is [filler, filter lo, filter hi] (Rev 5.1 sec 9.5.2.28), the same
# shape as the reply. The legacy two-byte [filter lo, filter hi] form, with no
# filler, is still accepted because the committed conformance transcripts send
# it; a three-byte command is always read as the filler form. Bit N filters
# channel event code N+1 (codes 1..16; ANT Message Protocol and Usage Rev 5.1
# sec 9.5.2.28 / 9.5.7.9 / 9.5.6.1), so 0x0001 is EVENT_RX_SEARCH_TIMEOUT,
# 0x0002 EVENT_RX_FAIL, 0x0004 EVENT_TX and so on up to 0x0200
# EVENT_TRANSFER_TX_START. RadiANT applies it at delivery to the host, after
# its own accounting; 0, the default, passes everything. TRANSFER_TX_COMPLETED
# / TX_FAILED still release the burst buffer internally when filtered. REQUEST
# REPLY, a different shape from the command above: 3 bytes
# (MESG_EVENT_FILTER_CONFIG_REQ_SIZE), selected by nothing - there is only one
# shape. One shape, one byte longer than the command. The `2..3` on payload_len
# above is the union of the two and predates this field; it is left as it
# stands because tools/ant_conformance.py derives its malformed-short and
# malformed-long cases from those bounds, so narrowing it would change the
# generated case set and the committed Tier 1 reference transcript would stop
# being reproducible. The reply side is exact here regardless, which is where
# the asymmetry actually shows. [bridge, tools]
MESG_EVENT_FILTER_CONFIG_ID = 0x79

# [channel, mask config]. Binds one of the masks to a channel; INVALID_SDU_MASK
# (0xFF) turns selective updates back off. [bridge, tools]
MESG_SDU_CONFIG_ID = 0x7A

# [mask index, mask[8]]. byte 0 is a mask number, not a channel. The reply has
# the same shape, which is why its size is ANT_MAX_PAYLOAD_SIZE +
# CHANNEL_NUM_SIZE. [bridge, tools]
MESG_SDU_SET_MASK_ID = 0x7B

# User NVM configuration page. No sdk-ant API; not bridged. Implied by the
# ANT_DLL export ANT_ConfigUserNVM, which the archive's export table left
# unmapped. Both neighbours are confirmed by that table (0x7B
# ANT_SetSelectiveDataUpdateMask, 0x7D-0x7F encryption), which is the
# corroboration this value rests on. [rev5.1 sec 9.5 + verify:sdk-ant-shim]
MESG_USER_CONFIG_PAGE_ID = 0x7C

# Write [channel, mode, key number, decimation rate] - compiled out unless
# CONFIG_ANT_DONGLE_ENCRYPTION. The read side is always bridged: requesting it
# with an ENCRYPTION_INFO_GET_* index returns [info type, data...], the info
# type echoed at byte 0. REQUEST REPLY, a different shape from the command
# above: 0x00 -> 2 bytes (MESG_CONFIG_ENCRYPT_REQ_CAPABILITIES_SIZE); 0x01 -> 5
# bytes (MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE); 0x02 -> 20 bytes
# (MESG_CONFIG_ENCRYPT_REQ_CONFIG_USER_DATA_SIZE), selected by the info type
# the reply echoes at byte 0. Three reply shapes behind one id, and the reply
# says which it is: the ENCRYPTION_INFO_GET_* type is echoed at byte 0, so a
# reader with no memory of the request can still check the length exactly. An
# index that is not one of these three is refused with a RESPONSE_EVENT naming
# 0x4D rather than answered with a 0x7D - the reply-size switch has no default
# that could send a zero-length frame, which is what case 4d-request-encrypt-
# enable-3 pins. [bridge, tools]
MESG_ENCRYPT_ENABLE_ID = 0x7D

# [key number, key[16]]. That the key is 128 bits is stated in prose only; no
# size constant names it. [bridge, tools]
MESG_SET_ENCRYPT_KEY_ID = 0x7E

# [info type, data...]. How much data depends on the type, and the length must
# be checked against it here - the stack reads a fixed count per type with
# nothing to bound it. RNG seed is refused on purpose: no size for it is
# documented anywhere. [bridge, tools]
MESG_SET_ENCRYPT_INFO_ID = 0x7F

# [channel, cycles]. [bridge, rev5.1 sec 9.5 + verify:sdk-ant-shim]
MESG_ACTIVE_SEARCH_SHARING_ID = 0x81

# [operation, NVM key index, volatile key index] to load (operation 0x00),
# [operation, NVM key index, key[16]] to store (0x01). Not bridged, and listed
# because a store carries a key: the host trace, the parser-buffer wipe and the
# Zwift shim's log mask everything after the NVM key index, whatever the
# operation byte says. Rev 5.1 sec 9.5.2.36 (System_CryptoKeyNVMOp). [rev5.1
# sec 9.5.2.36]
MESG_CRYPTO_KEY_NVM_OP_ID = 0x83

# [filler, enable]. Enhanced channel spacing. A Nordic extension: not in Rev
# 5.1, and no witness inside this repository - the id was recovered by the Wave
# 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. [sdk-ant-
# shim + verify:sdk-ant-shim]
MESG_ECS_ENABLE_ID = 0x89

# [channel] to clear, [channel, pending] on request. A Nordic extension: not in
# Rev 5.1, and no witness inside this repository - the id was recovered by the
# Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. Note
# that the *request* form of this id replies with
# MESG_PENDING_TRANSMIT_GET_SIZE bytes, which is a separate constant from
# MESG_PENDING_TRANSMIT_CLEAR's own 1-byte command payload. [sdk-ant-shim +
# verify:sdk-ant-shim]
MESG_PENDING_TRANSMIT_CLEAR_ID = 0x8C

# Serial-layer error: bad checksum, bad length, or a frame that arrived too
# slowly. This firmware drops malformed frames silently instead - recorded so a
# host-side parser can name the byte. [rev5.1 sec 7.4 + verify:sdk-ant-shim]
MESG_SERIAL_ERROR_ID = 0xAE

# MESG_RSSI_SEARCH_THRESHOLD_ID: UNRESOLVED. Proximity search threshold
# expressed in RSSI rather than in the proximity bins MESG_PROX_SEARCH_CONFIG
# (0x71) uses. Implied by the ANT_DLL export ANT_RSSI_SetSearchThreshold.
# Believed to sit in the 0xC0 block of AP2-era extension messages, but no value
# in that block is corroborated by anything in this repository - the whole
# host-callable API in archive/host-api/ant_dll_exports.json tops out at 0x7B -
# so no number is recorded here. The Wave 2 shim looked and came back empty as
# well: sdk-ant v2.1.0's headers define no such id, so this stays unresolved
# rather than merely unverified. [host-api + verify:sdk-ant-shim]

# Requestable with MESG_REQUEST. A real Garmin stick answers it with the same
# 4-byte little-endian serial as MESG_GET_SERIAL_NUM followed by one 0x00 byte,
# and Zwift asks for it right after asking for 0x61. The name is this project's
# own and describes only the observed shape. It is deliberately not a vendor
# header name, because no header was consulted (ADR 0002), and the meaning of
# the fifth byte is unknown, so this firmware always sends 0x00 there. It
# answers only when radiant_ant_serial_number_get() does, and otherwise refuses
# with INVALID_MESSAGE, exactly like 0x61. It sits in the AP2-era 0xC0-0xC7
# block described under radiant_messages; it is the only id in that block seen
# on the wire (0xC5 and 0xC7 are pinned from the public document, and neither
# is bridged). [observed captures/zwift-20261111-193805.pcap (request
# a4024d00c62d, reply a405c6069f520000ac)]
MESG_SERIAL_NUM_EXT_ID = 0xC6

# [filler]. Put the device into its deep-sleep state. Implied by the ANT_DLL
# export ANT_SleepMessage, which Zwift resolves; the id is from the public
# message protocol document. Not bridged: a USB dongle has no SLEEP/MSGRDY line
# to wake it again. [ANT Message Protocol and Usage Rev 5.1 sec 9.5.4.6 +
# verify:sdk-ant-shim]
MESG_SLEEP_ID = 0xC5

# [string number 0..3, characters...]. Rewrites a USB descriptor string (0 =
# VID/PID, 1 manufacturer, 2 product, 3 serial) on devices that store them. Not
# bridged: the descriptors here are fixed at build time. [ANT Message Protocol
# and Usage Rev 5.1 sec 9.5.2.37]
MESG_SET_USB_DESCRIPTOR_STRING_ID = 0xC7

# ---------------------------------------------------------------------------
# Reply sizes
# ---------------------------------------------------------------------------

# [channel, message id, code]. [bridge]
MESG_RESPONSE_EVENT_SIZE = 3

# [reason]. [bridge]
MESG_STARTUP_MESG_SIZE = 1

# Nine bytes, confirmed by the observed reply 080800b23200fd8d0f. [observed]
MESG_CAPABILITIES_SIZE = 9

# [serial, 4 bytes little-endian], the reply to a request for 0x61. Confirmed
# by a real Garmin stick's reply a40461069f52000a in
# captures/zwift-20261111-193805.pcap. [observed]
MESG_SERIAL_NUM_SIZE = 4

# [serial, 4 bytes little-endian, 0x00], the reply to a request for 0xC6.
# Confirmed by the same stick's a405c6069f520000ac. [observed]
MESG_SERIAL_NUM_EXT_SIZE = 5

# Null-padded version string. apps/common/ant_radio_stub.c calls it a 20-byte
# payload; nothing in this repository shows the reply on the wire. [stub +
# verify:sdk-ant-shim]
MESG_VERSION_SIZE = 20

# [channel, status]. [inferred + verify:sdk-ant-shim]
MESG_CHANNEL_STATUS_SIZE = 2

# [channel, number lo, number hi, device type, transmission type]. [bridge]
MESG_CHANNEL_ID_SIZE = 5

# [channel, period lo, period hi]. [bridge]
MESG_CHANNEL_MESG_PERIOD_SIZE = 3

# [channel, frequency]. [bridge]
MESG_CHANNEL_RADIO_FREQ_SIZE = 2

# [channel, mode]. [inferred + verify:sdk-ant-shim]
MESG_CHANNEL_CRC_MODE_SIZE = 2

# [channel, priority]. [inferred + verify:sdk-ant-shim]
MESG_SET_SEARCH_CH_PRIORITY_SIZE = 2

# [channel, pending]. [inferred + verify:sdk-ant-shim]
MESG_PENDING_TRANSMIT_GET_SIZE = 2

# [filler, config bits]. [bridge]
MESG_ANTLIB_CONFIG_SIZE = 2

# [channel, cycles]. [inferred + verify:sdk-ant-shim]
MESG_ACTIVE_SEARCH_SHARING_REQ_SIZE = 2

# [filler, filter lo, filter hi] - one byte longer than the command that set
# it. [bridge, tools]
MESG_EVENT_FILTER_CONFIG_REQ_SIZE = 3

# [size, required, 0, 0, optional, 0, 0, stall lo, stall hi, retry]. The
# 11-byte configuration minus the enable byte the command carried. [stub,
# tools]
MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE = 10

# The advanced-burst capabilities reply: byte 0 is a maximum packet size code,
# byte 1 is a supported-modes bitfield, bytes 2 and 3 are reserved and zero.
# Not visible in this repository - ant_features.py reads only the first two
# bytes and prints the rest as hex, and no captured reply is committed - so it
# was recovered by the Wave 2 shim and is BUILD_ASSERTed in
# apps/common/ant_radio_sdk_ant.c. It had to be: this one is the LEN byte on a
# reply the bridge composes, so no local substitute is legitimate, and while it
# was unresolved the capabilities form of the request declined. Used at
# apps/common/ant_radio_stub.c:254, where it bounds the memset; the #ifdef on
# this name that stood in for it there now resolves, so the fallback has been
# removed. OPEN (2026-12-14): Rev 5.1 sec 9.5.7.7 (p.123) lays this reply out
# as a message-type byte, a max-packet-length byte and 3 feature bytes - 5, not
# 4. A capture of a retail stick answering this request would settle it and
# replace the shim as the source. [sdk-ant-shim + verify:sdk-ant-shim]
MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE = 4

# [info type, supported mode]. [bridge]
MESG_CONFIG_ENCRYPT_REQ_CAPABILITIES_SIZE = 2

# [info type, crypto id[4]]. [bridge]
MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE = 5

# [info type, custom user data[19]]. The longest frame body the parser ever
# sees. [bridge, tools]
MESG_CONFIG_ENCRYPT_REQ_CONFIG_USER_DATA_SIZE = 20

# ---------------------------------------------------------------------------
# Channel types
# Byte 1 of MESG_ASSIGN_CHANNEL.
# ---------------------------------------------------------------------------

# Bidirectional receive. What every host opens to hear a sensor. [tools
# (ant_verify)]
CHANNEL_TYPE_SLAVE = 0x00

# Bidirectional transmit. What ant_sim.py asks for to make this dongle
# impersonate a sensor. [tools (ant_sim)]
CHANNEL_TYPE_MASTER = 0x10

# Shared bidirectional receive (rev5.1 sec 5.6, sec 8.2). The shared address is
# payload byte 0 when transmission type bits 1:0 are 10, else bytes 0-1.
# RadiANT releases a master frame only when that address is the slave's own or
# 0, and answers (broadcast or held acknowledged write) only its own. The
# slave's own address is the first bytes of the host's last broadcast or
# acknowledged write; before one, only address 0 gets through. Acknowledged
# data for all slaves is delivered unacknowledged. A shared slave may not
# originate a burst (CHANNEL_IN_WRONG_STATE). [rev5.1 sec 5.2.1 + verify:sdk-
# ant-shim]
CHANNEL_TYPE_SHARED_SLAVE = 0x20

# Shared bidirectional transmit. Radio behaviour is a bidirectional master's:
# the host writes each slave's address into the payload, and every slave's
# reply is heard. [rev5.1 sec 5.2.1 + verify:sdk-ant-shim]
CHANNEL_TYPE_SHARED_MASTER = 0x30

# Receive only - never transmits, so it cannot acknowledge. [rev5.1 sec 5.2.1 +
# verify:sdk-ant-shim]
CHANNEL_TYPE_SLAVE_RX_ONLY = 0x40

# Transmit only - never opens a receive window. [rev5.1 sec 5.2.1 + verify:sdk-
# ant-shim]
CHANNEL_TYPE_MASTER_TX_ONLY = 0x50

# ---------------------------------------------------------------------------
# Extended assignment
# Optional byte 3 of MESG_ASSIGN_CHANNEL. The bridge passes it straight
# through.
# ---------------------------------------------------------------------------

# Background scanning enable. [rev5.1 sec 5.2.1 + verify:sdk-ant-shim]
EXT_PARAM_ALWAYS_SEARCH = 0x01

# Frequency agility enable. ANT+ profiles forbid it. [rev5.1 sec 5.2.1 +
# verify:sdk-ant-shim]
EXT_PARAM_FREQUENCY_AGILITY = 0x04

# Automatic shared-slave address management. [rev5.1 sec 5.2.1 + verify:sdk-
# ant-shim]
EXT_PARAM_AUTO_SHARED_SLAVE = 0x08

# Fast channel initiation. [readme]
EXT_PARAM_FAST_INITIATION_MODE = 0x10

# Asynchronous transmission channel. [readme]
EXT_PARAM_ASYNC_TX_MODE = 0x20

# ---------------------------------------------------------------------------
# Channel status
# Low two bits of byte 1 of a MESG_CHANNEL_STATUS reply.
# ---------------------------------------------------------------------------

# No channel type or network set. [stub]
STATUS_UNASSIGNED_CHANNEL = 0x00

# Assigned but not open. Assigning again is refused with
# CHANNEL_IN_WRONG_STATE, which is why every host opens a session with a system
# reset. [rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim]
STATUS_ASSIGNED_CHANNEL = 0x01

# Open and searching. [rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim]
STATUS_SEARCHING_CHANNEL = 0x02

# Open and tracking a master. [rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim]
STATUS_TRACKING_CHANNEL = 0x03

# The bits above; the rest of the byte carries network number and channel type.
# [rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim]
STATUS_CHANNEL_STATE_MASK = 0x03

# ---------------------------------------------------------------------------
# Radio transmit power levels
# Byte 1 of MESG_RADIO_TX_POWER (device-wide) and byte 1 of
# MESG_CHANNEL_RADIO_TX_POWER (per channel). The dBm figures are the levels a
# retail ANT stick exposes; what a given radio actually emits is a property of
# the part.
# ---------------------------------------------------------------------------

# -20 dBm. A deliberate request to be quiet - a bike shop, or a race paddock
# with forty trainers in one room. [bridge]
RADIO_TX_POWER_LVL_0 = 0x00

# -12 dBm. [bridge]
RADIO_TX_POWER_LVL_1 = 0x01

# -4 dBm. [bridge]
RADIO_TX_POWER_LVL_2 = 0x02

# 0 dBm. The ANT default. Honoured as a true 0 dBm when a host sends it
# explicitly; a host that never sets power gets the bridge's boosted default
# instead (CONFIG_ANT_DONGLE_TX_POWER_BOOST), not this. [bridge]
RADIO_TX_POWER_LVL_3 = 0x03

# +4 dBm. The ceiling on the nRF51422 inside the stick being impersonated, so a
# host asking for it is asking for everything the hardware has - with the boost
# on, the bridge raises it to the part's maximum. [bridge]
RADIO_TX_POWER_LVL_4 = 0x04

# +8 dBm. No host will ever request it by name, because no retail stick has
# ever had it. The radiant backend accepts it on every part and rounds it to
# the part's ceiling (+8 nRF52840/nRF54L15, +4 nRF52832, 0 nRF5340 net core, +5
# CC26xx); sdk-ant accepts it only on the nRF52820, nRF52833 and nRF52840.
# [bridge]
RADIO_TX_POWER_LVL_5 = 0x05

# Names a raw register value rather than a level, so it is passed through
# untouched. [bridge]
RADIO_TX_POWER_LVL_CUSTOM = 0x80

# ---------------------------------------------------------------------------
# Library configuration bits
# Byte 1 of MESG_ANTLIB_CONFIG. Each bit appends one field to every received
# data message; the fields arrive in bit order behind a flag byte. Sending 0x00
# clears all of them - there is no separate clear message on the wire.
# ---------------------------------------------------------------------------

# Reconfigure the radio on every event rather than only on change. [rev5.1 sec
# 9.5.2.9 + verify:sdk-ant-shim]
LIB_CONFIG_RADIO_CONFIG_ALWAYS = 0x01

# Append the receive timestamp: 16 bits of the radio's own 32768 Hz counter, so
# it wraps every two seconds. The only clock on the path that is not the host's
# - it reads 0.009 ms of timing error where the host clock reads 2.6 ms. [tools
# (ant_verify)]
LIB_CONFIG_MESG_OUT_INC_TIME_STAMP = 0x20

# Append RSSI. The difference between a packet lost to a collision and one lost
# to a fade. [tools (ant_verify)]
LIB_CONFIG_MESG_OUT_INC_RSSI = 0x40

# Append the channel id. Without it every broadcast arrives anonymous and no
# sensor can be named. This is also what MESG_RX_EXT_MESGS_ENABLE maps onto.
# [bridge, tools]
LIB_CONFIG_MESG_OUT_INC_DEVICE_ID = 0x80

# Alias: the narrow setting ant_scan.py and ant_session.py use - identity,
# nothing else. [tools]
LIB_CONFIG_DEVICE_ID_ONLY = 0x80

# Channel id + RSSI + RX timestamp, all three. What ant_verify.py asks for, and
# what radiant must assemble: the timestamp is the figure the timing gate is
# read against. [tools (ant_verify)]
LIB_CONFIG_ALL_EXT_FIELDS = 0xE0

# Passed to the clear path when a host sends 0x6E with a zero config byte.
# [bridge + verify:sdk-ant-shim]
LIB_CONFIG_MASK_ALL = 0xFF

# ---------------------------------------------------------------------------
# Extended message flag bits
# Byte 9 of a received data message - immediately after the 8-byte payload -
# when any lib config bit is set. The fields follow in a fixed order, but each
# is present only if its flag bit is set, so an offset is only correct relative
# to which of the earlier ones turned up. Reading RSSI at a fixed offset works
# right up until a run is made without the channel id, and then quietly reports
# the device number as a signal strength.
# ---------------------------------------------------------------------------

# 4 bytes follow: device number lo, device number hi, device type (bit 7 is the
# pairing bit), transmission type. [tools (ant_verify, ant_scan)]
EXT_FLAG_CHANNEL_ID = 0x80

# 3 bytes follow: measurement type, value, threshold configuration. The last is
# a signed dBm: the proximity threshold in force (rev5.1 sec 7.1.1.2.3, AN16
# sec 4.3.3). With proximity search off it is -128 (0x80), as those documents
# give. [tools (ant_verify)]
EXT_FLAG_RSSI = 0x40

# 2 bytes follow: the 32768 Hz receive timestamp, little endian. [tools
# (ant_verify)]
EXT_FLAG_RX_TIMESTAMP = 0x20

# ---------------------------------------------------------------------------
# RSSI measurement types
# Byte 0 of the RSSI extended field.
# ---------------------------------------------------------------------------

# The one measurement type that carries dBm. Anything else is a proprietary
# scale, and a number on an unknown scale is worse than no number. [tools
# (ant_verify)]
RSSI_MEASUREMENT_TYPE_DBM = 0x20

# ---------------------------------------------------------------------------
# Startup message reasons
# The single payload byte of MESG_STARTUP_MESG. Zero is not a bit: it means a
# power-on reset with no other flag set.
# ---------------------------------------------------------------------------

# Power-on. Sent unsolicited at boot by UART builds only
# (ant_serial_bridge_announce_boot()) for power-on, brown-out, VBUS, wake from
# System OFF, or a cause that could not be read
# (apps/common/ant_reset_cause.h). Never in answer to MESG_SYSTEM_RESET, which
# reports STARTUP_COMMAND_RESET. [bridge, tools (ant_probe)]
STARTUP_POWER_ON_RESET = 0x00

# Hardware reset line. Sent at boot by UART builds for a reset pin or debugger
# (CTRL-AP) reset. [bridge, tools (ant_probe)]
STARTUP_HARDWARE_RESET_LINE = 0x01

# Watchdog. Sent at boot by UART builds for a watchdog, CPU lockup or software
# reset - the firmware reset itself, which is how a fatal error reboots. A
# debugger's flash-and-reset also arrives as a software reset on nRF, so a
# fresh flash reports this too. [bridge, tools (ant_probe)]
STARTUP_WATCH_DOG_RESET = 0x02

# Reset by MESG_SYSTEM_RESET. What this firmware reports for every reset the
# host asks for; the arm of dispatch() that handles MESG_SYSTEM_RESET is the
# only sender of this reason (the boot STARTUP above carries a hardware cause
# instead, and is never sent on USB builds). It sent 0x00 until 2026-08-20,
# which told hosts the stick had cold-booted and defeated the one thing this
# byte is watched for - telling an unexpected reset apart from the host's own.
# The basis for 0x20 is the free spec: Rev 5.1 sec 9.5.3.1 (p.93) names bit 5
# COMMAND_RESET. No observed retail-stick capture of this frame exists here,
# and the 0x20 frame vectors are tagged hand, not observed. [rev5.1 sec
# 9.5.3.1, tools (ant_probe)]
STARTUP_COMMAND_RESET = 0x20

# Synchronous serial reset. [tools (ant_probe)]
STARTUP_SYNCHRONOUS_RESET = 0x40

# Resume from suspend. [tools (ant_probe)]
STARTUP_SUSPEND_RESET = 0x80

# ---------------------------------------------------------------------------
# Channel event codes
# Byte 2 of a RESPONSE_EVENT whose byte 1 is MESG_EVENT_ID (0x01). These arrive
# unsolicited; the response codes below arrive in answer to a command. They
# share one number space.
# ---------------------------------------------------------------------------

# The search window expired without finding a master. [tools (ant_session)]
EVENT_RX_SEARCH_TIMEOUT = 0x01

# A receive slot came and went with nothing valid in it. This is the event that
# makes loss accounting possible: the radio reports one for every packet lost
# on the air and nothing at all for one lost in the host, so a run that loses
# more than it can account for is losing it locally. [tools (ant_session,
# ant_verify)]
EVENT_RX_FAIL = 0x02

# A payload has gone on the air; load the next one. ant_sim.py paces itself on
# this rather than on a host timer. [tools (ant_session, ant_sim)]
EVENT_TX = 0x03

# An inbound burst did not complete. RadiANT raises it once per multi-packet
# burst that ends before its last packet was acknowledged: the peer stopped or
# went back to broadcasting, the acknowledgement repeats ran out, the channel
# closed (before EVENT_CHANNEL_CLOSED) or dropped to search. Never for
# acknowledged data. [tools (ant_session)]
EVENT_TRANSFER_RX_FAILED = 0x04

# Acknowledged data or a burst was acknowledged by the far end. Also releases
# the bridge's single burst block. [bridge, tools]
EVENT_TRANSFER_TX_COMPLETED = 0x05

# It went out and nothing acknowledged it. Also releases the burst block.
# [bridge, tools]
EVENT_TRANSFER_TX_FAILED = 0x06

# The channel is now free to unassign. A close is asynchronous, so unassigning
# before this arrives is refused. [bridge, tools]
EVENT_CHANNEL_CLOSED = 0x07

# Enough consecutive misses that the channel has dropped back into search.
# [tools (ant_session)]
EVENT_RX_FAIL_GO_TO_SEARCH = 0x08

# Two channels wanted the radio at the same instant, or another radio stack
# took the slot (a tracked window the arbiter refused). The loss is the
# receiver's own, not the sensor's, so it is never also reported as RX_FAIL.
# RadiANT also raises it on a master whose transmit slot its own scheduling
# skipped (expired behind another channel's operation, or cut short); that slot
# gets no EVENT_TX. A master transmit the arbiter denied to another radio stack
# stays silent. [tools (ant_session)]
EVENT_CHANNEL_COLLISION = 0x09

# Progress, not an outcome - keep waiting. RadiANT raises it once per outbound
# multi-packet burst, when packet 0 first goes on the air; not for acknowledged
# data, a one-packet burst or a retry. [tools (ant_session)]
EVENT_TRANSFER_TX_START = 0x0A

# Data was blocked because the application is servicing events too slowly to
# keep up, distinct from EVENT_QUE_OVERFLOW (0x35): this is a host that stopped
# draining, that is a queue sized too small. We do not raise this today - see
# the sdk-ant comparison report - but the wire byte belongs in the table
# regardless of whether anything emits it, so a host that ever does see it
# decodes something other than an unknown event code. [rev5.1 sec 9.5.6]
EVENT_RX_DATA_OVERFLOW = 0x0B

# The stack has finished with the burst block it was handed and the next may
# overwrite it. The bridge consumes this internally and never puts it on the
# wire: a real stick frames bursts itself. If radiant fails to raise it exactly
# once per accepted block, host bursts stall 1000 ms per packet. [bridge,
# rev5.1 sec 9.5.6 + verify:sdk-ant-shim]
EVENT_TRANSFER_NEXT_DATA_BLOCK = 0x11

# ---------------------------------------------------------------------------
# Response codes
# Byte 2 of a RESPONSE_EVENT answering a command. Same number space as the
# event codes.
# ---------------------------------------------------------------------------

# Accepted. A host that gets anything else for a message it needs gives up, and
# says nothing useful about which one. [bridge, tools]
RESPONSE_NO_ERROR = 0x00

# The commonest real-world refusal: assigning a channel a previous run left
# assigned, or unassigning one that has not finished closing. [rev5.1 sec 9.5.6
# + verify:sdk-ant-shim]
CHANNEL_IN_WRONG_STATE = 0x15

# Data was sent on a channel that is not open. [rev5.1 sec 9.5.6 + verify:sdk-
# ant-shim]
CHANNEL_NOT_OPENED = 0x16

# Opened before MESG_CHANNEL_ID. [rev5.1 sec 9.5.6 + verify:sdk-ant-shim]
CHANNEL_ID_NOT_SET = 0x18

# Scan mode requires every other channel closed. [rev5.1 sec 9.5.6 +
# verify:sdk-ant-shim]
CLOSE_ALL_CHANNELS = 0x19

# A transfer this host started (burst or acknowledged) is still running on this
# channel. The bridge answers with this when the host outruns the single burst
# block. [bridge, rev5.1 sec 9.5.6 + verify:sdk-ant-shim]
TRANSFER_IN_PROGRESS = 0x1F

# Burst packets arrived out of order. [rev5.1 sec 9.5.6 + verify:sdk-ant-shim]
TRANSFER_SEQUENCE_NUMBER_ERROR = 0x20

# Burst aborted. [rev5.1 sec 9.5.6 + verify:sdk-ant-shim]
TRANSFER_IN_ERROR = 0x21

# The channel is busy with another transfer. Distinct from TRANSFER_IN_PROGRESS
# (0x1F), which is what this bridge answers when the host outruns its single
# burst block. [rev5.1 sec 9.5.6 + verify:sdk-ant-shim]
TRANSFER_BUSY = 0x22

# Payload longer than the message allows. [rev5.1 sec 9.5.6 + verify:sdk-ant-
# shim]
MESSAGE_SIZE_EXCEEDS_LIMIT = 0x27

# The dispatcher does not implement this message, or its body was too short to
# run, or (0x46, 0xF1, 0xF2, 0xF3, 0xF5) not the exact length the message
# declares. Distinguishing 'the bridge refused it' from 'the stack refused it'
# is exactly this code: anything else means the message was decoded and handed
# on. [bridge, tools]
INVALID_MESSAGE = 0x28

# Network number above the maximum the capabilities reply advertises. [rev5.1
# sec 9.5.6 + verify:sdk-ant-shim]
INVALID_NETWORK_NUMBER = 0x29

# Inclusion/exclusion list index out of range. [rev5.1 sec 9.5.6 + verify:sdk-
# ant-shim]
INVALID_LIST_ID = 0x30

# Transmit attempted on a channel other than 0 in scan mode. [rev5.1 sec 9.5.6
# + verify:sdk-ant-shim]
INVALID_SCAN_TX_CHANNEL = 0x31

# The stack decoded the message and disliked a value. Measured example:
# MESG_SET_ENCRYPT_KEY answers 51 when CONFIG_ANT_ENCRYPTED_CHANNELS is 0,
# because the valid key index range is then empty. [readme, tools]
INVALID_PARAMETER_PROVIDED = 0x33

# The host is sending faster than the serial layer drains. [rev5.1 sec 9.5.6 +
# verify:sdk-ant-shim]
EVENT_SERIAL_QUE_OVERFLOW = 0x34

# The event queue overflowed - events were dropped. [rev5.1 sec 9.5.6 +
# verify:sdk-ant-shim]
EVENT_QUE_OVERFLOW = 0x35

# NOT ANT - ours, answering MESG_RADIANT_PAIRING (0xF5) only, and numbered
# after it, far above every ANT response code this repository knows (the
# highest is 0xAE). The initiator's PEER_NONCE revealed a nonce that does not
# open the responder's commitment: the signature of a man in the middle that
# tried to choose its nonce after seeing the initiator's. Kept apart from
# INVALID_PARAMETER_PROVIDED, which an out-of-order sub-command gets, so a host
# can tell an attack from a sequencing bug. The exchange has been wiped and
# nothing installed; tell the user the pairing failed and do not retry
# silently. [Security review 2026-11-13 item 4 (docs/radiant-security.md sec
# 7.4)]
RADIANT_PAIR_COMMIT_MISMATCH = 0xF5

# ---------------------------------------------------------------------------
# Advanced burst configuration
# Fields of MESG_CONFIG_ADV_BURST.
# ---------------------------------------------------------------------------

# Enable byte: off. The shipping default. [tools (ant_features)]
ADV_BURST_MODE_DISABLE = 0x00

# Enable byte: on. [tools (ant_features)]
ADV_BURST_MODE_ENABLE = 0x01

# RF payload size code: 8 bytes. The capabilities form reports this as the
# maximum packet size, and the core and stub backends send every packet on air
# at this size. ANT Message Protocol and Usage Rev 5.1: sec 9.5.7.7 p.123
# defines the capability maximum as a size the device can send or receive; sec
# 9.5.2.27 pp.82-83 lets a device with limited buffering set a smaller maximum
# packet size. [inferred + verify:sdk-ant-shim]
ADV_BURST_MODES_SIZE_8_BYTES = 0x01

# RF payload size code: 16 bytes. Accepted by config set as a host block; the
# core and stub backends fragment it into 8-byte packets on air. Not
# advertised. [inferred + verify:sdk-ant-shim]
ADV_BURST_MODES_SIZE_16_BYTES = 0x02

# RF payload size code: 24 bytes. Accepted by config set as a host block
# (ant_features.py configures it); the core and stub backends fragment it into
# 8-byte packets on air. Not advertised. [stub, tools]
ADV_BURST_MODES_SIZE_24_BYTES = 0x03

# Optional-modes bit: frequency hopping. [stub, tools]
ADV_BURST_MODES_FREQ_HOP = 0x01

# ---------------------------------------------------------------------------
# Selective data update
# Values of the mask-config byte of MESG_SDU_CONFIG.
# ---------------------------------------------------------------------------

# Detaches a channel from every mask - the way to turn selective updates back
# off. [stub, tools]
INVALID_SDU_MASK = 0xFF

# Set alongside a mask number to apply the mask to acknowledged data as well as
# broadcast. The radio backend masks it off before range-checking the mask
# number. Rev 5.1 sec 9.5.2.29 (p.84) defines bit 7 of the selected-data byte
# as "filter broadcast and acknowledged messages"; the optional sdk-ant backend
# also BUILD_ASSERTs it in apps/common/ant_radio_sdk_ant.c. Note that it shares
# its value with INVALID_SDU_MASK's top bit, which is why the mask number must
# be range-checked after the bit is cleared and not before. Used at
# apps/common/ant_radio_stub.c:587; the local placeholder that stood in for it
# there guessed the value correctly and has been retired. [rev5.1 sec 9.5.2.29
# + verify:sdk-ant-shim]
SDU_MASK_ACK_CONFIG_BIT = 0x80

# ---------------------------------------------------------------------------
# Encryption
# Info types and modes for MESG_ENCRYPT_ENABLE / MESG_SET_ENCRYPT_INFO. The set
# and get info types do not line up: set 0 is the crypto id and get 0 is the
# supported mode, so a round trip writes with one number and reads with the
# next. That is not a bug in the tools.
# ---------------------------------------------------------------------------

# Channel encryption off. [tools (ant_features)]
ENCRYPTION_DISABLED_MODE = 0x00

# Write: 4-byte crypto id. [tools (ant_features)]
ENCRYPTION_INFO_SET_CRYPTO_ID = 0x00

# Write: 19 bytes of custom user data. [tools (ant_features)]
ENCRYPTION_INFO_SET_CUSTOM_USER_DATA = 0x01

# Write: RNG seed. Deliberately refused by this bridge - sdk-ant calls it
# platform specific and defines no size for it anywhere, and the stack does not
# take its randomness from the host in any case. Refusing beats guessing a
# length. [bridge, tools]
ENCRYPTION_INFO_SET_RNG_SEED = 0x02

# Read: the supported encryption mode. [tools (ant_features)]
ENCRYPTION_INFO_GET_SUPPORTED_MODE = 0x00

# Read: the 4-byte crypto id. [tools (ant_features)]
ENCRYPTION_INFO_GET_CRYPTO_ID = 0x01

# Read: the 19 bytes of custom user data. [tools (ant_features)]
ENCRYPTION_INFO_GET_CUSTOM_USER_DATA = 0x02

# Bytes of custom user data. One info-type byte plus these fills MAX_SIZE_VALUE
# exactly. [stub, tools]
ENCRYPTION_USER_DATA_SIZE = 19

# 128-bit key. No sdk-ant constant names this; it is stated only in the prose
# of ant_crypto_key_set(), which takes a bare pointer. [bridge, stub]
ENCRYPTION_KEY_SIZE = 16

# The value a backend answers an ENCRYPTION_INFO_GET_SUPPORTED_MODE request
# with, and the upper bound it range-checks a channel-enable against. It is the
# highest of the encryption modes above - user-data request - rather than an
# independent number. Not visible in this repository, so it was recovered by
# the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c.
# Used at apps/common/ant_radio_stub.c:278 and :541; the local placeholder that
# stood in for it there guessed 1 and was wrong, which is why a stub build's
# answer to ENCRYPTION_INFO_GET_SUPPORTED_MODE changed when it retired. [sdk-
# ant-shim + verify:sdk-ant-shim]
MAX_SUPPORTED_ENCRYPTION_MODE = 0x02

# ---------------------------------------------------------------------------
# Burst header byte
# Byte 0 of MESG_BURST_DATA / MESG_ADV_BURST_DATA / the legacy
# MESG_EXT_BURST_DATA. Not a channel number on its own: it is three fields
# packed into one byte, and the five-bit channel field is the ONLY place in the
# serial protocol where a channel number is squeezed below eight bits. Every
# other channel byte on the wire - including byte 0 of a RESPONSE_EVENT, which
# echoes whatever the command carried - is a plain uint8. Applying the five-bit
# ceiling to those is a category error: case frame/sync-in-payload deliberately
# sends channel 0xA4 in an antlib-config command so that a SYNC byte lands
# inside the payload, and the dongle correctly echoes 0xA4 back in a 0x40.
# ---------------------------------------------------------------------------

# Channel number. Five bits - which is why 32 channels is the serial protocol's
# natural ceiling, and why radiant is sized for 32 from the first line. Because
# the field is five bits wide, a header on the wire cannot express a channel
# above 31 at all; what a burst header CAN address that the device does not
# have is a channel above the count in byte 0 of the capabilities reply, and
# that is the bound worth checking on a transcript. [bridge]
BURST_HEADER_CHANNEL_MASK = 0x1F

# Sequence number occupies bits 5-6. [bridge]
BURST_HEADER_SEQ_SHIFT = 5

# Sequence number after shifting: 0-3, wrapping. [bridge]
BURST_HEADER_SEQ_MASK = 0x03

# Bit 7: this is the last packet of the transfer. [bridge, tools]
BURST_HEADER_LAST = 0x80

# ---------------------------------------------------------------------------
# RadiANT pairing sub-commands
# Byte [1] of MESG_RADIANT_PAIRING (0xF5). NOT ANT protocol - ours. Sub-
# commands rather than seven message ids because they are one conversation with
# an order: enter, supply a scalar, exchange keys, commit to and reveal nonces,
# leave. Separate ids would let a host skip a step and get a state error it
# could not localise; here an out-of-order sub-command is refused with
# RADIANT_WIRE_INVALID_PARAMETER_PROVIDED and changes nothing. The reply echoes
# the sub-command in the same byte, because a public key, a commitment and a
# fingerprint are all 'some bytes after a channel byte' otherwise. Host
# sequence, A = initiator, B = responder, each host driving its own end and
# carrying the values in brackets over the air: both ENTER, SCALAR (-> own
# key), [keys cross], EXCHANGE. Then B: NONCE(role 1, Nb) -> Cb, [Cb to A]. A:
# NONCE(role 0, Na), PEER_COMMIT(Cb), and only then [Na to B]. B:
# PEER_NONCE(Na) -> fp, and only then [Nb to A]. A: PEER_NONCE(Nb) -> fp, or a
# refusal if Nb does not open Cb, which wipes A's exchange. Both humans compare
# the two fps. A must not send Na before PEER_COMMIT has been answered, and B
# must not send Nb before its PEER_NONCE: the two waits are the protocol
# (docs/radiant-security.md sec 7.4). An abort or timeout at one end while the
# other shows digits is a failed pairing: remove the installed key (close the
# channel; after EVENT_CHANNEL_CLOSED send MESG_UNASSIGN_CHANNEL and check it
# answered NO_ERROR) and start again. Argument lengths are exact; ENTER's
# timeout byte is optional.
# ---------------------------------------------------------------------------

# Leave pairing mode and wipe the exchange state, including any scalar the host
# supplied. Does not remove a key PEER_NONCE installed; close the channel and
# unassign it for that. [K4 (docs/radiant-security.md sec 7.4 and 8)]
RADIANT_PAIR_LEAVE = 0x00

# Enter pairing mode, timeout in seconds at [2]. Zero means the 60 s default
# and NEVER 'forever': a node in pairing mode accepts a key from whoever asks,
# so one forgotten command must not leave it open indefinitely. [K4
# (docs/radiant-security.md sec 7.4 and 8)]
RADIANT_PAIR_ENTER = 0x01

# Supply the host's 32-byte X25519 private scalar at [2..33]. The reply carries
# the local public key from [2]. The scalar comes from the host because no
# dongle image turns on a radiant_sec_rng() backend (CONFIG_RADIANT_SEC_RNG_PSA
# or _ENTROPY, which node builds use for ADR 0020); the honest consequence is
# that a host-less node cannot pair this way. [K4 (docs/radiant-security.md sec
# 7.4 and 8)]
RADIANT_PAIR_SCALAR = 0x02

# The Diffie-Hellman half, against the peer's 32-byte public key at [2..33].
# The reply is [channel, 0x03] and nothing else: no key is installed and no
# fingerprint exists until the nonces have crossed (0x04-0x06). Spends the
# scalar, so a retry is refused. A small-order peer key is refused with the
# scalar left usable: the result becomes a root key, so accepting one would let
# anyone able to inject a packet fix the group key to a value they already
# know. [K4 (docs/radiant-security.md sec 7.4 and 8)]
RADIANT_PAIR_EXCHANGE = 0x03

# Supply this end's role at [2] (0 initiator A, 1 responder B) and its 16-byte
# nonce at [3..18], from the host's CSPRNG like the scalar; all zeros is
# refused. After EXCHANGE, once, and only on a channel with a device number
# (else CHANNEL_IN_WRONG_STATE). A responder's reply carries its commitment Cb
# = CMAC_Nb(PKb || PKa || 0x00) at [2..17], which the host sends to A; an
# initiator's reply is [channel, 0x04]. [Security review 2026-11-13 item 4
# (docs/radiant-security.md sec 7.4)]
RADIANT_PAIR_NONCE = 0x04

# Initiator only: the responder's 16-byte commitment Cb at [2..17], after
# NONCE. A's host reveals Na over the air only after this has been answered.
# [Security review 2026-11-13 item 4 (docs/radiant-security.md sec 7.4)]
RADIANT_PAIR_PEER_COMMIT = 0x05

# The peer's 16-byte nonce at [2..17]. On the initiator it must open the
# commitment from PEER_COMMIT; if it does not, the exchange is wiped and the
# reply is RADIANT_WIRE_RADIANT_PAIR_COMMIT_MISMATCH (0xF5), distinct from the
# INVALID_PARAMETER_PROVIDED an out-of-order call gets. An all-zero nonce is
# refused. Then the root key is derived from the DH result, both public keys
# and both nonces, and installed, and the reply carries the six-digit
# comparison fingerprint (CMAC_Na(PKa || PKb || Nb) mod 2^32 mod 10^6) as a u24
# LE from [2]. The key is LIVE from this answer, before the humans compare; on
# a mismatch, an abort or a timeout at either end, the host removes it: close
# the channel, and after EVENT_CHANNEL_CLOSED send MESG_UNASSIGN_CHANNEL (0x41)
# and check it answered NO_ERROR - an unassign sent before the close completes
# is refused and the key stays live. LEAVE wipes the exchange but not the
# installed key. A responder's host reveals Nb only after this answers; the
# node cannot enforce that. [Security review 2026-11-13 item 4 (docs/radiant-
# security.md sec 7.4)]
RADIANT_PAIR_PEER_NONCE = 0x06

# ---------------------------------------------------------------------------
# Capabilities reply (MESG_CAPABILITIES)
# 9 bytes. Observed from this firmware: 080800b23200fd8d0f
# ---------------------------------------------------------------------------

CAPABILITIES_OFFSET_MAX_CHANNELS = 0
CAPABILITIES_OFFSET_MAX_NETWORKS = 1
CAPABILITIES_OFFSET_STANDARD_OPTIONS = 2
CAPABILITIES_OFFSET_ADVANCED_OPTIONS = 3
CAPABILITIES_OFFSET_ADVANCED_OPTIONS_2 = 4
CAPABILITIES_OFFSET_MAX_SENSRCORE_CHANNELS = 5
CAPABILITIES_OFFSET_ADVANCED_OPTIONS_3 = 6
CAPABILITIES_OFFSET_ADVANCED_OPTIONS_4 = 7
CAPABILITIES_OFFSET_ADVANCED_OPTIONS_5 = 8

# Cannot receive. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_NO_RECEIVE_CHANNELS = 0x01

# Cannot transmit. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_NO_TRANSMIT_CHANNELS = 0x02

# No receive messages. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_NO_RECEIVE_MESSAGES = 0x04

# No transmit messages. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_NO_TRANSMIT_MESSAGES = 0x08

# No acknowledged data. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_NO_ACKD_MESSAGES = 0x10

# No burst. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_NO_BURST_MESSAGES = 0x20

# MESG_NETWORK_KEY is supported. [stub]
CAPABILITIES_NETWORK_ENABLED = 0x02

# The device has a readable serial number. [stub]
CAPABILITIES_SERIAL_NUMBER_ENABLED = 0x08

# MESG_CHANNEL_RADIO_TX_POWER (0x60) is supported. [stub]
CAPABILITIES_PER_CHANNEL_TX_POWER_ENABLED = 0x10

# MESG_SET_LP_SEARCH_TIMEOUT is supported. [stub]
CAPABILITIES_LOW_PRIORITY_SEARCH_ENABLED = 0x20

# SensRcore scripting. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_SCRIPT_ENABLED = 0x40

# Inclusion/exclusion lists (0x59, 0x5A). [rev5.1 sec 9.5.7.4 + verify:sdk-ant-
# shim]
CAPABILITIES_SEARCH_LIST_ENABLED = 0x80

# MESG_ENABLE_LED_FLASH. Reported OFF here, which is why a host that has
# ANT_EnableLED never sends 0x68. [readme]
CAPABILITIES_LED_ENABLED = 0x01

# Extended output fields - the whole lib config mechanism. [stub]
CAPABILITIES_EXT_MESSAGE_ENABLED = 0x02

# MESG_OPEN_RX_SCAN_MODE. Reported OFF in this generated reply, which is why a
# host that has ANT_OpenRxScanMode never sends 0x5B on this build. radiant
# reports the bit on instead, and as of 2026-08-10 0x5B is bridged there to
# match - see the 0x5B message row and docs/backends.md. [stub, readme]
CAPABILITIES_SCAN_MODE_ENABLED = 0x04

# MESG_PROX_SEARCH_CONFIG. radiant sets it where the radio reports RSSI, which
# is where the threshold is enforced. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-
# shim]
CAPABILITIES_PROX_SEARCH_ENABLED = 0x10

# The optional fourth byte of MESG_ASSIGN_CHANNEL. [stub]
CAPABILITIES_EXT_ASSIGN_ENABLED = 0x20

# ANT-FS file system. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_FS_ANTFS_ENABLED = 0x40

# FIT1 support. [rev5.1 sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_FIT1_ENABLED = 0x80

# MESG_CONFIG_ADV_BURST (0x78). The capabilities form of 0x78 reports 8 bytes
# as the maximum packet size. On the core and stub backends, packets on air are
# 8 bytes; host blocks (16/24) are accepted and fragmented. sdk-ant passes the
# SoftDevice's reply through. ANT Message Protocol and Usage Rev 5.1: sec
# 9.5.7.7 p.123, sec 9.5.2.27 pp.82-83. [stub, tools]
CAPABILITIES_ADVANCED_BURST_ENABLED = 0x01

# MESG_EVENT_BUFFERING_CONFIG (0x74). The one bit this firmware honestly
# reports as zero, because sdk-ant has no API for it. [tools, readme]
CAPABILITIES_EVENT_BUFFERING_ENABLED = 0x02

# MESG_EVENT_FILTER_CONFIG (0x79). RadiANT honours it. [stub, tools]
CAPABILITIES_EVENT_FILTERING_ENABLED = 0x04

# MESG_HIGH_DUTY_SEARCH_MODE (0x77). Advertised and not bridged, on purpose -
# see the README. [tools, readme]
CAPABILITIES_HIGH_DUTY_SEARCH_ENABLED = 0x08

# MESG_ACTIVE_SEARCH_SHARING (0x81). The sdk-ant reference sets it; RadiANT
# reports 0 (the command is accepted and stored, nothing acts on it). [tools
# (ant_features)]
CAPABILITIES_SEARCH_SHARING_ENABLED = 0x10

# Radio coexistence configuration. No host API reaches it. [tools
# (ant_features)]
CAPABILITIES_RADIO_COEX_CONFIG_ENABLED = 0x20

# MESG_SDU_CONFIG / MESG_SDU_SET_MASK (0x7A, 0x7B). The sdk-ant reference sets
# it; RadiANT reports 0 (accepted and stored, never applied). [stub, tools]
CAPABILITIES_SELECTIVE_DATA_UPDATE_ENABLED = 0x40

# Single-channel encryption (0x7D-0x7F). Advertised whether or not the write
# side was compiled in: the bit describes what the radio layer can do, not what
# the bridge chose to expose. The sdk-ant reference sets it; RadiANT reports 0,
# because it declines AES-CTR (enable is refused). [stub, tools]
CAPABILITIES_ENCRYPTED_CHANNEL_ENABLED = 0x80

# RF-active notification: an event when the time to the next synchronous RF
# activity exceeds a configured threshold. Set in the observed reply. [rev5.1
# sec 9.5.7.4 + verify:sdk-ant-shim]
CAPABILITIES_RFACTIVE_NOTIFICATION_ENABLED = 0x01

# Data filtering. Clear in the observed reply. [sdk-ant-shim + verify:sdk-ant-
# shim]
CAPABILITIES_DATA_FILTERING_ENABLED = 0x02

# Search uplink. Set in the observed reply. [sdk-ant-shim + verify:sdk-ant-
# shim]
CAPABILITIES_SEARCH_UPLINK_ENABLED = 0x04

# Group transmitter initiation - the master-side meaning of the channel search
# timeout. Set in the observed reply. [sdk-ant-shim + verify:sdk-ant-shim]
CAPABILITIES_GROUP_TRANSMITTER_INITIATION_ENABLED = 0x08

# Extended time base: a 4-byte RTC timestamp instead of the 2-byte ANT one.
# Clear in the observed reply. [sdk-ant-shim + verify:sdk-ant-shim]
CAPABILITIES_TIME_BASE_ENABLED = 0x10

# Time sync. Clear in the observed reply. [sdk-ant-shim + verify:sdk-ant-shim]
CAPABILITIES_TIME_SYNC_ENABLED = 0x20

# External PA/LNA GPIO control during radio events. Clear in the observed
# reply. [sdk-ant-shim + verify:sdk-ant-shim]
CAPABILITIES_PA_LNA_SUPPORT_ENABLED = 0x40

# Channel start offset - the second parameter of
# radiant_ant_channel_open_with_offset(). Set in the observed reply, which is
# the capability behind the offset form existing at all. [sdk-ant-shim +
# verify:sdk-ant-shim]
CAPABILITIES_CHANNEL_START_OFFSET_ENABLED = 0x01

# Background searching channel uplink. Set in the observed reply. [sdk-ant-shim
# + verify:sdk-ant-shim]
CAPABILITIES_SEARCHING_CHANNEL_UPLINK_ENABLED = 0x02

# ID-match fix for a shared-channel RX burst transfer. Set in the observed
# reply. [sdk-ant-shim + verify:sdk-ant-shim]
CAPABILITIES_ID_MATCH_FIX_ON_SHARED_CHANNEL_RXBURST = 0x04

# ---------------------------------------------------------------------------
# RadiANT extension messages - NOT ANT protocol
# Ours, not Garmin's: not in Rev 5.1, not answered by any ANT device. 0xF9-0xFA
# is reserved for the rest of the family. Kept out of MESSAGES on purpose, so a
# tool that walks the ANT protocol never sees them. These were first proposed
# at 0xE0-0xE4 and moved, because sdk-ant's MESG_EXT_ID_0 .. MESG_EXT_ID_4
# occupy exactly that range. Lib config 0xE0 (LIB_CONFIG_ALL_EXT_FIELDS) is a
# third, unrelated namespace and has not moved.
# ---------------------------------------------------------------------------

# Configure the two payload transforms on one channel. [0] channel; [1] switch
# bitmask - bit 0 X_CONF, bit 1 X_AUTH, bit 2 drop an unverified window instead
# of delivering it (default 0, deliver), bit 3 encrypt the descriptor set
# (REFUSED in v1 with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED - the descriptor
# has no counter and therefore no nonce), bit 4 send one
# MESG_RADIANT_SEC_VERDICT (0xF8) per judged window (valid only with bit 1,
# X_AUTH; refused with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED otherwise), bits
# 7..5 reserved must be 0; [2] MAC window W, the literal 2, 4 or 8 (W=1 is
# reserved for the reliable-command page); [3] secured page range low and [4]
# high, both bounded to 0x01..0x1F so the descriptor and the ANT+ common pages
# stay in the clear mechanically rather than by memory. The two switches are
# independent, not a ladder: X_AUTH alone is the most useful setting in the
# table. On a MASTER, a tuple different from the installed one is REFUSED with
# RADIANT_WIRE_CHANNEL_IN_WRONG_STATE, changing nothing, while host
# acknowledged data or a burst is in flight or the master is answering a
# slave's burst; the host retries once it completes, as for 0xF2. An accepted
# change takes back the slot and acknowledgement payload already built, so the
# new policy is the one on the air when this answers, at the cost of at most
# one silent slot. An identical tuple, and any tuple to a slave, is never
# refused. An identical tuple (a retry) changes nothing: windows in flight, the
# replay floor and the sender's tag in progress are kept. A change discards the
# windows in flight and restarts the sender's tag but keeps the replay floor
# (docs/radiant-security.md sec 3.2, 3.5 and 7.6). [K4 (docs/radiant-
# security.md sec 3 and 9)]
MESG_RADIANT_SEC_CONFIG_ID = 0xF1

# Install the one 16-byte root key for a channel. [0] channel; [1] key length
# in bits, 128 and nothing else in v1; [2..17] the key. Everything else -
# K_enc, K_auth, K_id, K_cmd - is derived from it, so a pairing moves exactly
# sixteen bytes. WRITE ONLY: there is no read arm anywhere, and MESG_REQUEST
# for 0xF2 answers RADIANT_WIRE_INVALID_MESSAGE rather than a key. NOT checked
# against other channels: the host gives each live channel a distinct root or
# base device number, or two channels given one epoch by 0xF3 share a keystream
# (docs/radiant-security.md sec 3.5). On a MASTER, REFUSED with
# RADIANT_WIRE_CHANNEL_IN_WRONG_STATE while host acknowledged data or a burst
# is in flight. A different root (a real rekey) on a keyed, secured master
# takes back the slot and acknowledgement payload built under the old key
# before this answers, as a changed 0xF1 does; the channel is then pending
# until 0xF3. The root already installed (a retry) changes nothing. A failed
# import changes nothing either: the new root is imported before the old one is
# destroyed. Once keyed, a MASTER refuses a 0x51 that changes its device number
# (CHANNEL_IN_WRONG_STATE; unassign to re-number), since the number is bound
# into the keys and the nonce. On TI the take-back's RF_flushCmd is
# asynchronous, so a frame already on the air may complete. [K4 (docs/radiant-
# security.md sec 3.4 and 9)]
MESG_RADIANT_SET_KEY_ID = 0xF2

# Set the epoch and its time anchor. [0] channel; [1] flags, bit 0 = the epoch
# is coarse real time (minutes since the RadiANT date) rather than a bare
# ordinal; [2..5] epoch (u32 LE); [6..13] microseconds into that epoch (u64
# LE), which is the phase a receiver derives the slot counter from rather than
# from arrival history; it may exceed the dongle's uptime (the anchor then lies
# before its boot). REFUSES an epoch less than or equal to the current one,
# refuses epochs near 0xFFFFFFFF so a counter wrap always has headroom, and
# refuses a phase of more than INT32_MAX channel periods or whose whole wraps
# would pass that headroom, changing nothing. REFUSED with
# RADIANT_WIRE_CHANNEL_IN_WRONG_STATE until the host has set the channel period
# with 0x43 on this assignment (the assign default does not count); once an
# epoch is set, a 0x43 that changes the period is refused the same way, until a
# different root or an unassign. No transform enables until this has been set
# after a reset: a reboot that restarts the counter under an unchanged epoch is
# a two-time pad for X_CONF and a full session replay against X_AUTH. WRITE
# ONLY: MESG_REQUEST for 0xF3 answers RADIANT_WIRE_INVALID_MESSAGE. The epoch,
# the expected slot index and the armed state read back through 0xF4; the exact
# phase and the real-time flag are not retained, so nothing could echo them.
# [K4 (docs/radiant-security.md sec 3.5 and 9)]
MESG_RADIANT_EPOCH_ID = 0xF3

# Per-channel security state, requested with MESG_REQUEST (0x4D). [0] channel;
# [1] structure version, 1; [2] switches currently active, as in 0xF1; [3] W;
# [4] page range low; [5] high; [6..9] epoch (u32 LE); [10..11] the expected
# slot index, low 16 bits (u16 LE); [12..13] windows verified; [14..15] windows
# unverified; [16..17] non-broadcast frames dropped for carrying a secured-
# range page; [18..19] frames dropped as replay or time-inconsistent; [20..21]
# windows dropped by the deliver policy, plus secured-range pages dropped while
# the channel is pending (bit 0 of [30] set, bit 1 clear); [22] epoch advances
# since the key was installed (u8, saturating); [23] the most recent verdict -
# 0 clear, 1 verified, 2 unverified; [24..25] enrolments, the pairings on this
# channel that took (the 0xF5 host exchange and the over-air enrolment window
# alike; attempts that were refused are not counted); [26..27] secured-range
# broadcasts a master channel heard and refused (a legitimate slave never sends
# one on a secured channel, so each is a forgery or the master's own window
# reflected back; docs/radiant-security.md sec 7.6); [28..29] 0xF8 window-
# verdict events the firmware's event queue refused (ring refusals only: a 0xF8
# the USB bridge drops on backlog, and a window discarded before its verdict,
# show only as 0xF8 seq gaps); [30] state flags - bit 0 keyed (a root and
# X_CONF or X_AUTH on), bit 1 armed (keyed and an epoch set); keyed without
# armed is PENDING, after a 0xF2 that installed a new root and before the 0xF3
# that follows it, and a pending channel withholds secured-range pages on TX
# and drops them on RX rather than passing them in the clear (a 0xF2 re-sending
# the root already installed changes nothing). A 26-, 28- or 30-byte body is
# the same version without the later fields. All counters are u16 LE and
# saturate rather than wrapping. An unkeyed channel answers zeros and a clear
# verdict, with the version still set. VERSIONING: fields are only ever added
# at the end and an offset is never reused. The structure version stays 1
# throughout the beta, whatever is added, so a reader tells which fields exist
# from the body length and treats the version as nothing more than a sanity
# check. A reader refuses a body shorter than it needs, and decodes the fields
# it knows from a longer body. This exists so a host that does not take the
# 0xF8 window-verdict events still has an auditable stream: deliver-as-
# unverified only means something if unverified cannot be silently treated as
# verified. The enrolment counter is readable by a host on the node that did
# the enrolment; other receivers cannot see it over the air. [K4 (docs/radiant-
# security.md sec 3.2 and 9)]
MESG_RADIANT_SEC_STATUS_ID = 0xF4

# Drive the in-the-clear pairing exchange. [0] channel; [1] sub-command; the
# argument starts at [2] - 0x00 leave pairing mode, 0x01 enter it with a
# timeout in seconds at [2] (0 means the 60 s default), 0x02 the host's 32-byte
# X25519 scalar at [2..33], 0x03 the peer's 32-byte public key at [2..33] (DH
# only, nothing installed), 0x04 role at [2] and this end's 16-byte nonce at
# [3..18], 0x05 the responder's 16-byte commitment at [2..17], 0x06 the peer's
# 16-byte nonce at [2..17]. The reply echoes the channel and sub-command at
# [0..1] and carries, from [2], the local public key (0x02), the responder's
# commitment (0x04 as responder) or the comparison fingerprint as a u24 LE
# (0x06). The fingerprint exists only after a commit/reveal of nonces, so a man
# in the middle cannot grind key pairs until both ends show the same digits;
# the sequence is under the radiant_pairing enum. THE SCALAR COMES FROM THE
# HOST because no dongle image turns on a radiant_sec_rng() backend
# (CONFIG_RADIANT_SEC_RNG_PSA or _ENTROPY, which node builds use for ADR 0020);
# the honest consequence is that a host-less node cannot pair this way. Pairing
# in the clear is structural rather than an oversight - see docs/radiant-
# security.md section 7.4. [K4 (docs/radiant-security.md sec 7.4, 8 and 9)]
MESG_RADIANT_PAIRING_ID = 0xF5

# What the dongle threw away, requested with MESG_REQUEST (0x4D). Request-only:
# 0xF6 is never emitted unsolicited, so a host that never asks sees a byte
# stream identical to a build without it. (The one RadiANT message that is sent
# unsolicited, 0xF8, is sent only to a host that opted in through 0xF1 bit 4.)
# [0] structure version, 1; [1] flags, bit 0 = at least one counter has
# saturated, so the whole set is a floor rather than a total; [2..3] ANT events
# dropped because the USB TX queue was full; [4] deepest that queue has been,
# in frames, out of ANT_TX_QUEUE_DEPTH; [5] deepest the radio event queue has
# been, out of its own depth; [6..7] event-queue overflow marks; [8..9] times
# bulk-OUT was left unarmed for host backpressure; [10..11] malformed network-
# key requests (since ADR 0029 every well-formed key is accepted, so a core
# build reads 0); [12..13] scheduler windows missed; [14..15] failed; [16..17]
# denied by the arbiter; [18..19] burst transfers that hit the 1000 ms back-
# pressure stall; [20..21] search windows the pump declined to post WHILE a
# channel was still searching and its slot was held for something else, which
# is discovery work outstanding that could not get on the air; [22..23] bytes
# discarded by the host-frame parser while hunting for SYNC (0xA4), i.e.
# framing lost outright, plus one per partial frame abandoned at a stream
# boundary (a new USB session, or a SYNC after host silence mid-frame longer
# than CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS, default 20 ms); [24..25] frames
# that reached a full, in-range XOR checksum and failed it - framed but
# corrupt, kept apart from [22..23] on purpose (one points at a host out of
# step, the other at a noisy link); [26..27] radio RX events whose channel op
# was no longer the one that channel owned by the time they were processed;
# [28..29] USB bulk-IN transfers that never completed within their timeout,
# i.e. the host stopped polling. [30..31] OPTIONAL, sets_advanced_uncovered:
# sets of the MPSL sweep that finished their dwell having listened to fewer
# than all phases of the channel period, measured only on a build with
# CONFIG_RADIANT_SEARCH_COVERAGE (which an MPSL build enabling these health
# counters takes on). UNLIKE the rest it clamps at 65534 WITHOUT setting the
# flag in [1]: it climbs for as long as a search runs, and a flag set by it
# would mark every other field a floor for the reason given below. [32..33]
# OPTIONAL, uart_rx_overruns: receiver-overrun events on a UART transport (the
# driver reported UART_ERROR_OVERRUN), each at least one lost host byte. The
# hardware flag is sticky until read, so it adds at most 1 per ISR pass however
# many bytes were lost: a floor on lost bytes, not a count. Measured only on a
# UART transport whose driver reports overruns (cc13xx_cc26xx, nRF UARTE);
# host_desync/host_csum move with it. It saturates like the rest (flag in [1])
# but at 65534. [34..35] OPTIONAL, native_keys: network keys given a RadiANT-
# native address (ADR 0029), i.e. private networks only RadiANT devices hear;
# measured only where the radiant runtime maps keys
# (CONFIG_RADIANT_ANT_HEALTH_HOOK). Saturates like [32..33]. NOT MEASURED: an
# optional field this build or transport cannot measure reads 0xFFFF (never 0,
# which would claim none), and a measured count never reaches 0xFFFF. Firmware
# since 2026-12-09 always answers 36 bytes, from 2026-11-16 34 bytes; earlier
# firmware answered 30 bytes, or 32 with coverage, leaving absent fields out
# instead. A reader treats an absent field and 0xFFFF alike. All the others are
# u16 LE and all saturate rather than wrap, which is what the flag in [1] is
# for: it distinguishes 65535 from 65535-and-counting. VERSIONING: fields are
# only ever added at the end and an offset is never reused. The structure
# version stays 1 throughout the beta, whatever is added, so a reader tells
# which fields exist from the body length and treats the version as nothing
# more than a sanity check. A reader refuses a body shorter than it needs, and
# decodes the fields it knows from a longer body. THE OTHER HALF OF [20..21] IS
# DELIBERATELY ABSENT. A decline because NO channel was searching is discovery
# having succeeded, not failed, and it is not loss - and the pump runs about 31
# times a second regardless, so such a field would climb forever on an idle
# dongle and saturate in about 35 minutes. Measured on the first hardware read
# of this reply: 231 within nine seconds of boot with no channel ever opened.
# Since saturation sets the flag in [1], that one field would have made every
# OTHER field on the board read as a floor. It was carried by the SWEEP debug
# log line, which was retired with that instrument; the reason this field is
# absent from the reply stands on its own. WHY THIS EXISTS.
# tools/ab_gates.toml's unexplained_loss.max = 0 is a SITTING INVALIDATOR
# rather than a gate: a hole with no RX_FAIL means the loss happened on the
# host or inside the dongle, and loss_accounting() cannot tell those two apart.
# A firmware-side witness splits that bucket. That check has already caught 0.4
# pp of imaginary loss once; a second source makes it sharper. And on a Feather
# - no debugger, the board most people flash - the LOG_WRN that is the only
# record of a drop today does not exist at all. DEPTHS 32 AND 64 ARE NOT THE
# ANSWER TO A NON-ZERO [2..3]. At 3103 msg/s a 64-byte frame arrives every ~322
# us, so depth 32 is about 10 ms of buffer. If the host stops reading for
# longer than that, a deeper queue converts a drop into LATENCY - the wrong
# trade for a protocol whose whole value is a 0.345 ms p50. [Phase 1.4;
# tools/ab_gates.toml unexplained_loss]
MESG_RADIANT_HEALTH_ID = 0xF6

# Diagnostic counters, one page per request: MESG_REQUEST (0x4D) with the page
# number in the channel byte. Request-only and answered only by a build with
# CONFIG_RADIANT_DIAG_COUNTERS (on the dongles, CONFIG_ANT_DONGLE_DIAG); a page
# this build does not have answers INVALID_PARAMETER_PROVIDED. Every page has
# the same shape: [0] page; [1] structure version, 1; [2] flags, bit 0 = a
# field on this page reads 0xFFFFFFFF, i.e. not measured on this build or
# backend (never 0, which means zero); [3] backend id, 0 null, 1 nRF, 2 cc26xx,
# 0xFF the test fake; [4..35] eight u32 LE counters that WRAP rather than
# saturate - read a before/after pair and take the difference. Pages: 0 api
# (scheduler dones, missed, failed, denied; slots missed, denied; receive
# events; transfers failed for no ack); 1 a master's turnaround window (posted,
# refused, skipped, dropped because no longer tracking, done OK, done MISSED,
# done otherwise, frames heard in it); 2 burst continuation (blocks submitted,
# late, host turnaround min and max in us, transmit slots expired in the
# scheduler, the smallest transmit margin in us as an i32, scheduler arm
# refusals, scheduler misses); 3 and 4 the backend table
# (radiant_radio_diag_get(): RX posted, refused, terminals OK, empty, error,
# command-status errors, the last such status, hardware sync matches; software-
# address mismatches, window-test drops, CRC fails, decoy-sync hits, hardware
# not-OK/ignored, buffer-full, longest receive drain in us, smallest arm lead
# in us); 5 and 6 radiant_search_stats (windows, sets advanced, sweeps, frames
# OK, CRC fails, acquisitions, scan reports, timeouts; cache steers, cache
# acquisitions, permit refusals, RSSI refusals, decode failures, bad filter
# index, late events, sets advanced uncovered); 7 the search/track hand-off,
# ADR 0022 gate 3 (search frames in flight at a chunk's hardware close and at
# an abort, search frames ending within 300 us of the close - these three from
# the backend table, 0xFFFFFFFF where it cannot see them; bounded receive
# windows armed opening past their start, the largest such lateness in us,
# bounded windows expired while a scan chunk held the radio; transmits and
# receive windows refused because their start compare was written behind the
# counter, from the backend table, 0xFFFFFFFF on backends without that check;
# reserved and 0xFFFFFFFF until 2026-11-14); 8 timing, worst cases since boot
# except the two counts (frames in the longest receive drain, longest work on
# one receive entry with the core callback excluded, longest software CRC,
# longest synchronous receive callback - all in us, 0xFFFFFFFF on backends
# without a drain loop such as nRF; longest scheduler pass with interrupts off
# in us, most pass steps in one pass, passes over 100 us; receive drains over
# 250 us); 9 pass breakdown, worst cases since boot except the last (per pass:
# expiry sweep, arm decision, backend arm calls, done callbacks, book_ahead -
# in us on the core's cycle counter, 0xFFFFFFFF where it does not run; the
# pass's now to the backend's now at its early arm check in us; the smallest
# slack at that check on an accepted arm in us as an i32, 0x7FFFFFFF until the
# first; arms that check refused ETIME); 10 receive integrity (CRC frames
# repaired, unrepairable, repairs refuted, repairs implausible - 0xFFFFFFFF
# without CRC repair; frames the nRF late-ISR guard dropped; worst nRF END-
# interrupt lateness in us; longest cc26xx rx_t_sync and longest match plus
# copies of one receive entry in us); 11 scheduler contention (windows merged,
# operations preempted, windows replanned, arm refusals other than busy,
# transmits armed, stale events; tracked slots the scheduler dropped and
# reported as EVENT_CHANNEL_COLLISION; receives let go to alternate the loser,
# ADR 0024); 12 page 11's stale events by site (receive events carrying a frame
# for a retired operation, other receive events for one, frames with a filter
# index the window did not have, transmit events, energy detect events -
# 0xFFFFFFFF without ED scan; three reserved, 0xFFFFFFFF); 13 slave
# acknowledged-data outcomes (transfers the watchdog terminated; held commands
# that expired with no opener while tracking or, if accepted in search, while
# still searching, that failed because the channel dropped to search, that were
# sent from the reacquiring frame; transfers failed on a wrong acknowledgement,
# transfers the engine or radio refused to start; two reserved, 0xFFFFFFFF).
# VERSIONING: pinned at 1; a field's meaning never changes and a new meaning is
# a new page. docs/decisions.md#adr-0023 has the reasoning and
# radiant/include/radiant/radiant_diag.h the layout. [ADR 0023]
MESG_RADIANT_DIAG_ID = 0xF7

# One window's verdict on a secured channel, sent unsolicited, but ONLY on a
# channel whose 0xF1 set bit 4 (with X_AUTH); without that bit the byte stream
# is identical to a build without this message. [0] channel; [1] verdict - 1
# verified, 2 unverified (never 0; any other value is refused by a reader);
# [2..3] window_start, the 16-bit counter of the window's first packet (u16
# LE); [4] W, 2, 4 or 8; [5..6] seq (u16 LE), this channel's verdict count: one
# more per verdict, never reset while the channel keeps its key, and one more
# again whenever the firmware throws away a window that was waiting for its
# verdict (a host 0xF1 that changes the policy, the host's 0xF3, an epoch
# advance, a new device-number candidate, a channel close or open), so any
# verdict that will never come shows as a gap. VERSIONING: as 0xF4, fields are
# only appended and a reader decodes the fields it knows from a longer body.
# The window covers counters window_start .. window_start+W-1. COVERAGE: a
# verdict covers only BROADCAST_DATA on the same channel whose page byte [0] is
# inside the secured range (0xF4 [4..5]); a page outside it is cleartext, never
# judged, whatever its byte [1]. A covered packet maps to the window by payload
# byte [1], the counter's low 8 bits: (byte1 - window_start) mod 256 < W,
# unambiguous since W <= 8. Sent after every packet it covers, in the same
# queue; under the drop policy (0xF1 bit 2) a verified window's held packets
# are released immediately before it. Data delivery is unchanged by this bit.
# THE HOST RULE, which is what makes the event safe to act on: (1) a packet is
# resolved by the FIRST covering 0xF8 that arrives after it, and is never re-
# resolved by a later one - window_start values repeat and arrive out of order
# (a forged packet with a past or future counter reopens or opens a window,
# giving that window an UNVERIFIED and later, for the genuine packets, possibly
# a VERIFIED; only the first one after a packet is that packet's); (2) a seq
# gap, EVENT_QUE_OVERFLOW (0x35, sent as channel 0 but meaning every channel,
# and it can arrive BEFORE packets queued ahead of the loss) or
# EVENT_SERIAL_QUE_OVERFLOW (0x34), or any loss the host's own transport
# reports makes every packet still pending unverified (on every channel for the
# two events) - settled BEFORE the 0xF8 that revealed a gap is applied, so a
# lost UNVERIFIED cannot be replaced by a later VERIFIED for the same
# window_start; (3) a genuine verdict for window k comes on the last packet of
# window k+1, so a packet pending longer than 2W-1 channel periods (plus
# transport slack) is unverified, and this deadline is checked before EVERY
# 0xF8 is applied - a host that stops reading for longer than it settles
# everything it held. A genuine window just before a run of clear-only windows
# is judged later than that (its tag rides on to the next window with secured
# packets), so the deadline settles its packets unverified first: fail-safe,
# genuine data marked unverified, never the reverse; (4) pending packets are
# settled unverified on CHANNEL_CLOSED, on the host's own 0xF3 for the channel,
# on its own 0xF1 for the channel unless it knows that tuple is already
# installed, and on reset. An identical 0xF1 throws nothing away and spends no
# seq, so a flush on it only marks genuine packets unverified; a 0xF1 that
# changes the policy, or one sent while the host is unsure which tuple is
# installed (a retry of an unanswered 0xF1 that may have changed it), is
# flushed. Also settled is everything pending when the first 0xF8 after any of
# these (or after the host starts listening) arrives: that first verdict only
# sets the seq baseline and binds nothing, because packets still in flight from
# before the flush may be judged by no verdict at all. A host using 0xF8 must
# not filter EVENT_CHANNEL_CLOSED (0x07) with MESG_EVENT_FILTER_CONFIG (0x79).
# tools/ant_sec.py VerdictResolver implements this rule. [Security review
# 2026-11-13 item 3 (docs/radiant-security.md sec 3.2 and 9)]
MESG_RADIANT_SEC_VERDICT_ID = 0xF8

# ---------------------------------------------------------------------------
# Lookup tables
# Built here rather than in each tool, so a name printed by ant_probe.py and a
# name printed by ant_verify.py cannot disagree.
# ---------------------------------------------------------------------------

# Every message the protocol defines, keyed by id.
#
# `payload_len` is the command - the h2d direction. `reply_len` is present only
# where a request's reply is a different shape from the command sharing its id,
# and a reader that has a record's direction in hand must consult it rather
# than payload_len for a d2h record. Absent means the reply, if there is one,
# has the command's shape.
MESSAGES = {
    0x00: {
        "name": 'MESG_INVALID_ID',
        "direction": 'marker',
        "payload_len": 0,
        "bridged": False,
        "desc": 'Reserved: never a valid message id.',
    },
    0x01: {
        "name": 'MESG_EVENT_ID',
        "direction": 'marker',
        "payload_len": 0,
        "bridged": True,
        "desc": 'Not a frame. Byte 1 of a RESPONSE_EVENT payload is 0x01 when the message is an unsolicited channel event rather than a reply to a command; the event code is byte 2.',
    },
    0x3E: {
        "name": 'MESG_VERSION_ID',
        "direction": 'd2h',
        "payload_len": 20,
        "bridged": True,
        "desc": 'Null-padded ASCII version string, MESG_VERSION_SIZE bytes. Requested with MESG_REQUEST. A stub build answers STUB0.01B00, which is deliberately not a real ANT version string.',
    },
    0x40: {
        "name": 'MESG_RESPONSE_EVENT_ID',
        "direction": 'd2h',
        "payload_len": 3,
        "bridged": True,
        "desc": '[channel, message id or 0x01, code]. Every command gets one, and every channel event arrives as one with 0x01 in the middle byte.',
    },
    0x41: {
        "name": 'MESG_UNASSIGN_CHANNEL_ID',
        "direction": 'h2d',
        "payload_len": 1,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel]. Refused with CHANNEL_IN_WRONG_STATE until the channel has actually closed - a close is asynchronous.',
    },
    0x42: {
        "name": 'MESG_ASSIGN_CHANNEL_ID',
        "direction": 'h2d',
        "payload_len": '3..4',
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, channel type, network, (extended assignment)]. The fourth byte is optional and defaults to 0x00.',
    },
    0x43: {
        "name": 'MESG_CHANNEL_MESG_PERIOD_ID',
        "direction": 'both',
        "payload_len": 3,
        "bridged": True,
        "desc": '[channel, period lo, period hi] in 1/32768 s counts. 8070 is the ANT+ heart-rate period, 8182 the power period.',
    },
    0x44: {
        "name": 'MESG_CHANNEL_SEARCH_TIMEOUT_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, timeout] in 2.5 s increments; 0xFF means never time out.',
    },
    0x45: {
        "name": 'MESG_CHANNEL_RADIO_FREQ_ID',
        "direction": 'both',
        "payload_len": 2,
        "bridged": True,
        "desc": '[channel, offset from 2400 MHz]. ANT+ is 57, i.e. 2457 MHz.',
    },
    0x46: {
        "name": 'MESG_NETWORK_KEY_ID',
        "direction": 'h2d',
        "payload_len": 9,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[network number, key[8]]. The key travels host to dongle, which is why no build of this firmware needs a network-key secret.',
    },
    0x47: {
        "name": 'MESG_RADIO_TX_POWER_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[filler, level]. Device-wide transmit power - what ANT_SetTransmitPower() sends, and what Zwift calls while setting up a search. Answering it with INVALID_MESSAGE stalls the search.',
    },
    0x48: {
        "name": 'MESG_RADIO_CW_MODE_ID',
        "direction": 'h2d',
        "payload_len": 3,
        "bridged": False,
        "host_api": 'ANT_SetCWTestMode',
        "desc": 'Continuous-wave test transmit. Not bridged.',
    },
    0x49: {
        "name": 'MESG_SEARCH_WAVEFORM_ID',
        "direction": 'h2d',
        "payload_len": 3,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, waveform lo, waveform hi]. Search duty cycle.',
    },
    0x4A: {
        "name": 'MESG_SYSTEM_RESET_ID',
        "direction": 'h2d',
        "payload_len": 1,
        "bridged": True,
        "reply": 'MESG_STARTUP_MESG_ID',
        "desc": 'Resets the ANT protocol stack, NOT the MCU. Answered with the startup message and no RESPONSE_EVENT. Rebooting here drops the device off the bus and every host session begins with this.',
    },
    0x4B: {
        "name": 'MESG_OPEN_CHANNEL_ID',
        "direction": 'h2d',
        "payload_len": 1,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel].',
    },
    0x4C: {
        "name": 'MESG_CLOSE_CHANNEL_ID',
        "direction": 'h2d',
        "payload_len": 1,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel]. Asynchronous: the channel is not free until EVENT_CHANNEL_CLOSED arrives.',
    },
    0x4D: {
        "name": 'MESG_REQUEST_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "desc": '[channel or index, requested message id]. The reply is the requested message; a refusal is a RESPONSE_EVENT naming 0x4D. For several messages the first byte is not a channel at all - it is a mask number, an encryption info type, or 0/1 for advanced burst capabilities/configuration.',
    },
    0x4E: {
        "name": 'MESG_BROADCAST_DATA_ID',
        "direction": 'both',
        "payload_len": '9..20',
        "bridged": True,
        "desc": '[channel, data[8]] outbound. Inbound it may carry the extended fields after the payload - see ext_flags.',
    },
    0x4F: {
        "name": 'MESG_ACKNOWLEDGED_DATA_ID',
        "direction": 'both',
        "payload_len": '9..20',
        "bridged": True,
        "desc": '[channel, data[8]]. The message a host sends to set trainer resistance; the outcome arrives later as EVENT_TRANSFER_TX_COMPLETED or EVENT_TRANSFER_TX_FAILED.',
    },
    0x50: {
        "name": 'MESG_BURST_DATA_ID',
        "direction": 'both',
        "payload_len": 9,
        "bridged": True,
        "desc": "[seq<<5 | channel, data[8]], bit 7 of byte 0 marks the last packet. Only bits 0-4 are the channel number, which is why 32 channels is the serial protocol's natural ceiling. No per-packet acknowledgement on success.",
    },
    0x51: {
        "name": 'MESG_CHANNEL_ID_ID',
        "direction": 'both',
        "payload_len": 5,
        "bridged": True,
        "desc": '[channel, device number lo, device number hi, device type, transmission type]. All-zero is the wildcard that matches anything.',
    },
    0x52: {
        "name": 'MESG_CHANNEL_STATUS_ID',
        "direction": 'd2h',
        "payload_len": 2,
        "bridged": True,
        "desc": '[channel, status]. Requested with MESG_REQUEST.',
    },
    0x53: {
        "name": 'MESG_RADIO_CW_INIT_ID',
        "direction": 'h2d',
        "payload_len": 0,
        "bridged": False,
        "host_api": 'ANT_InitCWTestMode',
        "desc": 'Enter continuous-wave test mode. Not bridged.',
    },
    0x54: {
        "name": 'MESG_CAPABILITIES_ID',
        "direction": 'd2h',
        "payload_len": 9,
        "bridged": True,
        "desc": 'What the ANT *stack* can do - a superset of what the bridge implements. Requested with MESG_REQUEST. See the capabilities section for the byte and bit layout, and for the exact reply this firmware gives.',
    },
    0x58: {
        "name": 'MESG_CHANNEL_CRC_MODE_ID',
        "direction": 'both',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[filler, mode] on the way in, [channel, mode] on the way back. Dispatched at apps/common/ant_serial_bridge.c and requested in handle_request(). A Nordic extension: not in Rev 5.1, and no witness inside this repository - the id was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c.',
    },
    0x59: {
        "name": 'MESG_ID_LIST_ADD_ID',
        "direction": 'h2d',
        "payload_len": 6,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, device number lo, device number hi, device type, transmission type, list index].',
    },
    0x5A: {
        "name": 'MESG_ID_LIST_CONFIG_ID',
        "direction": 'h2d',
        "payload_len": 3,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, list size, include/exclude flag].',
    },
    0x5B: {
        "name": 'MESG_OPEN_RX_SCAN_MODE_ID',
        "direction": 'h2d',
        "payload_len": '1..2',
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": "Background scanning. Bridged as of 2026-08-10: refuses with RADIANT_WIRE_CLOSE_ALL_CHANNELS unless every channel is closed, then opens channel 0 as a background-scan slave - the same mechanism MESG_ASSIGN_CHANNEL's extended byte already reaches, one message at a time. Rev 5.1 sec 9.5.4.5 scans with channel 0 as the host assigned and configured it, so an assigned channel 0 keeps its type, network, channel ID, RF and period across the reassign (its ID list, low-priority timeout and search priority return to defaults); a master channel 0 is refused with CHANNEL_IN_WRONG_STATE. An unassigned channel 0 becomes a wildcard slave on network 0 at the default RF, as before. The optional synchronous-channel-packets-only byte is accepted and ignored; reporting everything is a superset of the restricted subset. radiant backend only - the capabilities reply advertises this on radiant and OFF elsewhere, which is why a host with the call (ANT_OpenRxScanMode) sends it only there.",
    },
    0x5D: {
        "name": 'MESG_EXT_BROADCAST_DATA_ID',
        "direction": 'd2h',
        "payload_len": 13,
        "bridged": False,
        "host_api": 'ANT_SendExtBroadcastData',
        "desc": "Legacy extended broadcast: channel id inline instead of behind a flag byte. Superseded by MESG_ANTLIB_CONFIG's flag mechanism; this dongle never emits it.",
    },
    0x5E: {
        "name": 'MESG_EXT_ACKNOWLEDGED_DATA_ID',
        "direction": 'both',
        "payload_len": 13,
        "bridged": False,
        "host_api": 'ANT_SendExtAcknowledgedData',
        "desc": 'Legacy extended acknowledged data. See MESG_EXT_BROADCAST_DATA_ID.',
    },
    0x5F: {
        "name": 'MESG_EXT_BURST_DATA_ID',
        "direction": 'both',
        "payload_len": 13,
        "bridged": False,
        "host_api": 'ANT_SendExtBurstTransfer',
        "desc": 'Legacy extended burst data. See MESG_EXT_BROADCAST_DATA_ID.',
    },
    0x60: {
        "name": 'MESG_CHANNEL_RADIO_TX_POWER_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": "[channel, level] or [channel, level, custom]. Per-channel transmit power. Only takes on an assigned channel, so the bridge holds the requested level and reapplies it after each successful assign. The third byte is an extension of this firmware's and is read only when the level carries RADIO_TX_POWER_LVL_CUSTOM: that level names a raw radio register value and there is nowhere else on the wire to put one, so without it the custom level silently means register 0. No retail stick sends three bytes and none needs to - a two-byte message means exactly what it always did.",
    },
    0x61: {
        "name": 'MESG_GET_SERIAL_NUM_ID',
        "direction": 'both',
        "payload_len": 0,
        "bridged": True,
        "reply_len": {
            "selector": 'none',
            "desc": "One shape. The Garmin stick's reply in that capture is a40461069f52000a, i.e. LEN 4 and serial 0x00529F06 sent low byte first.",
            "shapes": (
                {"when": None, "len": 4, "size": 'MESG_SERIAL_NUM_SIZE',
                 "desc": '[serial lo .. serial hi], 4 bytes, little-endian.'},
            ),
        },
        "desc": 'The device serial number. Asked for with MESG_REQUEST and answered with this id carrying a 4-byte little-endian serial. Zwift asks for it right after its SYSTEM_RESET. A bare 0x61 frame sent as a command does nothing and is answered INVALID_MESSAGE, as the conformance transcripts pin. The serial comes from radiant_ant_serial_number_get(). A backend that has none (sdk-ant) refuses the request with INVALID_MESSAGE and does not set CAPABILITIES_SERIAL_NUMBER_ENABLED.',
    },
    0x63: {
        "name": 'MESG_SET_LP_SEARCH_TIMEOUT_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, timeout]. Low-priority search timeout, in 2.5 s increments.',
    },
    0x65: {
        "name": 'MESG_SERIAL_NUM_SET_CHANNEL_ID_ID',
        "direction": 'h2d',
        "payload_len": 3,
        "bridged": False,
        "host_api": 'ANT_SetSerialNumChannelId',
        "desc": "Set the channel's device number from the device's own serial number. Implied by the ANT_DLL export ANT_SetSerialNumChannelId, which the archive's export table left unmapped. Not bridged. Both neighbours in the id sequence are confirmed by that same export table (0x63 ANT_SetLowPriorityChannelSearchTimeout, 0x66 ANT_RxExtMesgsEnable), which is the corroboration this value rests on.",
    },
    0x66: {
        "name": 'MESG_RX_EXT_MESGS_ENABLE_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[filler, enable]. The older, narrower way of asking for the channel id on every received message; the bridge maps it onto lib config bit MESG_OUT_INC_DEVICE_ID. Hosts still send it instead of 0x6E, and without it every broadcast arrives anonymous.',
    },
    0x68: {
        "name": 'MESG_ENABLE_LED_FLASH_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": False,
        "desc": 'Not bridged, and the LED capability bit is reported OFF - which is why a host that has ANT_EnableLED never sends it.',
    },
    0x6D: {
        "name": 'MESG_XTAL_ENABLE_ID',
        "direction": 'h2d',
        "payload_len": 1,
        "bridged": False,
        "host_api": 'ANT_CrystalEnable',
        "desc": "Force the crystal oscillator on. Implied by the ANT_DLL export ANT_CrystalEnable, which Zwift resolves and the archive's export table left unmapped. Not bridged. The adjacent 0x6E is confirmed by that export table (ANT_LibConfigCustom), which is the corroboration this value rests on.",
    },
    0x6E: {
        "name": 'MESG_ANTLIB_CONFIG_ID',
        "direction": 'both',
        "payload_len": 2,
        "bridged": True,
        "desc": '[filler, config bits]. Sets the extended output fields to exactly these bits, replacing the previous value (so 0xE0 then 0x80 leaves 0x80). Zero clears everything - there is no separate clear message on the wire. 0xE0 is channel id + RSSI + RX timestamp; 0x80 is device id only. An unknown bit is refused with no side effect.',
    },
    0x6F: {
        "name": 'MESG_STARTUP_MESG_ID',
        "direction": 'd2h',
        "payload_len": 1,
        "bridged": True,
        "desc": '[reason]. Sent once after the stack has reset. A host that does not see this concludes the dongle is dead.',
    },
    0x70: {
        "name": 'MESG_AUTO_FREQ_CONFIG_ID',
        "direction": 'h2d',
        "payload_len": 4,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, freq0, freq1, freq2]. Frequency-agility hop table.',
    },
    0x71: {
        "name": 'MESG_PROX_SEARCH_CONFIG_ID',
        "direction": 'h2d',
        "payload_len": '2..5',
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": "[channel, threshold, (custom threshold)]. Proximity search: only acquire something close by. threshold 0 is off, 1..10 are bins, 1 the closest (bin n accepts a frame at or above -44 - 4 (n - 1) dBm on radiant, Nordic's approximate nRF51 figures; the Message Protocol publishes no table); 11 and up are refused except 0x80. One-shot: an acquisition clears it, a search timeout keeps it. The Message Protocol defines two bytes; the optional third is Nordic's custom threshold, used only when threshold is 0x80 (a positive magnitude, 60 = -60 dBm, inferred) and ignored otherwise. Android's ANT service sends five bytes (observed, all zero after the channel); the last two are ignored.",
    },
    0x72: {
        "name": 'MESG_ADV_BURST_DATA_ID',
        "direction": 'both',
        "payload_len": '9..25',
        "bridged": True,
        "desc": 'Same header byte as MESG_BURST_DATA, but 8, 16 or 24 data bytes. Accepting this while never bridging 0x78 gives a dongle that takes 24-byte host blocks and can never send one.',
    },
    0x74: {
        "name": 'MESG_EVENT_BUFFERING_CONFIG_ID',
        "direction": 'h2d',
        "payload_len": 6,
        "bridged": False,
        "desc": 'Not bridged - sdk-ant exposes no API for it - and correspondingly NOT advertised in the capabilities reply. The one advanced-options-3 bit that is honestly zero.',
    },
    0x75: {
        "name": 'MESG_SET_SEARCH_CH_PRIORITY_ID',
        "direction": 'both',
        "payload_len": 2,
        "bridged": True,
        "desc": '[channel, priority].',
    },
    0x76: {
        "name": 'MESG_SET_128BIT_NETWORK_KEY_ID',
        "direction": 'h2d',
        "payload_len": 17,
        "bridged": False,
        "desc": "[network number, key[16]]. Not bridged, and listed because it carries a key: the host trace, the parser-buffer wipe and the Zwift shim's log mask everything after the network number. Rev 5.1 sec 9.5.2.25 (ANT_Set128BitNetworkKey).",
    },
    0x77: {
        "name": 'MESG_HIGH_DUTY_SEARCH_MODE_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": False,
        "desc": 'Advertised in the capabilities reply and deliberately not bridged: sdk-ant has no single-chip API for it. Clearing the bit instead would make this dongle report something no ANTUSB-m reports.',
    },
    0x78: {
        "name": 'MESG_CONFIG_ADV_BURST_ID',
        "direction": 'both',
        "payload_len": '9..12',
        "bridged": True,
        "reply_len": {
            "selector": 'request_index',
            "desc": 'apps/common/ant_serial_bridge.c picks the reply length from byte 0 of the MESG_REQUEST - `ch ? ..._REQ_CONFIG_SIZE : ..._REQ_CAPABILITIES_SIZE` - and neither reply repeats that byte, so nothing in the reply says which of the two it is. Pairing it with the request that drew it is the only way to know, and that is a fact about this message rather than a limitation of any reader.',
            "shapes": (
                {"when": 0x00, "len": 4, "size": 'MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE',
                 "desc": 'Capabilities: [max packet size code, supported modes, 0, 0]. Observed a4047803030000d8 - 24-byte packets, frequency hopping.'},
                {"when": 0x01, "len": 10, "size": 'MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE',
                 "desc": 'Configuration: the 11-byte command minus the enable byte.'},
            ),
        },
        "desc": '[filler, enable, rf payload size, required modes, 0, 0, optional modes, 0, 0, (stall lo, stall hi, retry extension)]. Requesting it with index 0 returns capabilities, with index 1 the current configuration - and the reply drops the enable byte the command carried.',
    },
    0x79: {
        "name": 'MESG_EVENT_FILTER_CONFIG_ID',
        "direction": 'both',
        "payload_len": '2..3',
        "bridged": True,
        "reply_len": {
            "selector": 'none',
            "desc": 'One shape, one byte longer than the command. The `2..3` on payload_len above is the union of the two and predates this field; it is left as it stands because tools/ant_conformance.py derives its malformed-short and malformed-long cases from those bounds, so narrowing it would change the generated case set and the committed Tier 1 reference transcript would stop being reproducible. The reply side is exact here regardless, which is where the asymmetry actually shows.',
            "shapes": (
                {"when": None, "len": 3, "size": 'MESG_EVENT_FILTER_CONFIG_REQ_SIZE',
                 "desc": '[filler, filter lo, filter hi].'},
            ),
        },
        "desc": 'Command is [filler, filter lo, filter hi] (Rev 5.1 sec 9.5.2.28), the same shape as the reply. The legacy two-byte [filter lo, filter hi] form, with no filler, is still accepted because the committed conformance transcripts send it; a three-byte command is always read as the filler form. Bit N filters channel event code N+1 (codes 1..16; ANT Message Protocol and Usage Rev 5.1 sec 9.5.2.28 / 9.5.7.9 / 9.5.6.1), so 0x0001 is EVENT_RX_SEARCH_TIMEOUT, 0x0002 EVENT_RX_FAIL, 0x0004 EVENT_TX and so on up to 0x0200 EVENT_TRANSFER_TX_START. RadiANT applies it at delivery to the host, after its own accounting; 0, the default, passes everything. TRANSFER_TX_COMPLETED / TX_FAILED still release the burst buffer internally when filtered.',
    },
    0x7A: {
        "name": 'MESG_SDU_CONFIG_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[channel, mask config]. Binds one of the masks to a channel; INVALID_SDU_MASK (0xFF) turns selective updates back off.',
    },
    0x7B: {
        "name": 'MESG_SDU_SET_MASK_ID',
        "direction": 'both',
        "payload_len": 9,
        "bridged": True,
        "desc": '[mask index, mask[8]]. byte 0 is a mask number, not a channel. The reply has the same shape, which is why its size is ANT_MAX_PAYLOAD_SIZE + CHANNEL_NUM_SIZE.',
    },
    0x7C: {
        "name": 'MESG_USER_CONFIG_PAGE_ID',
        "direction": 'h2d',
        "payload_len": 'var',
        "bridged": False,
        "host_api": 'ANT_ConfigUserNVM',
        "desc": "User NVM configuration page. No sdk-ant API; not bridged. Implied by the ANT_DLL export ANT_ConfigUserNVM, which the archive's export table left unmapped. Both neighbours are confirmed by that table (0x7B ANT_SetSelectiveDataUpdateMask, 0x7D-0x7F encryption), which is the corroboration this value rests on.",
    },
    0x7D: {
        "name": 'MESG_ENCRYPT_ENABLE_ID',
        "direction": 'both',
        "payload_len": 4,
        "bridged": True,
        "reply_len": {
            "selector": 'reply_byte_0',
            "desc": 'Three reply shapes behind one id, and the reply says which it is: the ENCRYPTION_INFO_GET_* type is echoed at byte 0, so a reader with no memory of the request can still check the length exactly. An index that is not one of these three is refused with a RESPONSE_EVENT naming 0x4D rather than answered with a 0x7D - the reply-size switch has no default that could send a zero-length frame, which is what case 4d-request-encrypt-enable-3 pins.',
            "shapes": (
                {"when": 0x00, "len": 2, "size": 'MESG_CONFIG_ENCRYPT_REQ_CAPABILITIES_SIZE',
                 "desc": '[info type, supported mode].'},
                {"when": 0x01, "len": 5, "size": 'MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE',
                 "desc": '[info type, crypto id[4]].'},
                {"when": 0x02, "len": 20, "size": 'MESG_CONFIG_ENCRYPT_REQ_CONFIG_USER_DATA_SIZE',
                 "desc": '[info type, custom user data[19]] - the longest frame body the parser ever sees.'},
            ),
        },
        "desc": 'Write [channel, mode, key number, decimation rate] - compiled out unless CONFIG_ANT_DONGLE_ENCRYPTION. The read side is always bridged: requesting it with an ENCRYPTION_INFO_GET_* index returns [info type, data...], the info type echoed at byte 0.',
    },
    0x7E: {
        "name": 'MESG_SET_ENCRYPT_KEY_ID',
        "direction": 'h2d',
        "payload_len": 17,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[key number, key[16]]. That the key is 128 bits is stated in prose only; no size constant names it.',
    },
    0x7F: {
        "name": 'MESG_SET_ENCRYPT_INFO_ID',
        "direction": 'h2d',
        "payload_len": '2..20',
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[info type, data...]. How much data depends on the type, and the length must be checked against it here - the stack reads a fixed count per type with nothing to bound it. RNG seed is refused on purpose: no size for it is documented anywhere.',
    },
    0x81: {
        "name": 'MESG_ACTIVE_SEARCH_SHARING_ID',
        "direction": 'both',
        "payload_len": 2,
        "bridged": True,
        "desc": '[channel, cycles].',
    },
    0x83: {
        "name": 'MESG_CRYPTO_KEY_NVM_OP_ID',
        "direction": 'h2d',
        "payload_len": '3..18',
        "bridged": False,
        "desc": "[operation, NVM key index, volatile key index] to load (operation 0x00), [operation, NVM key index, key[16]] to store (0x01). Not bridged, and listed because a store carries a key: the host trace, the parser-buffer wipe and the Zwift shim's log mask everything after the NVM key index, whatever the operation byte says. Rev 5.1 sec 9.5.2.36 (System_CryptoKeyNVMOp).",
    },
    0x89: {
        "name": 'MESG_ECS_ENABLE_ID',
        "direction": 'h2d',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": '[filler, enable]. Enhanced channel spacing. A Nordic extension: not in Rev 5.1, and no witness inside this repository - the id was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c.',
    },
    0x8C: {
        "name": 'MESG_PENDING_TRANSMIT_CLEAR_ID',
        "direction": 'both',
        "payload_len": 2,
        "bridged": True,
        "reply": 'MESG_RESPONSE_EVENT_ID',
        "desc": "[channel] to clear, [channel, pending] on request. A Nordic extension: not in Rev 5.1, and no witness inside this repository - the id was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. Note that the *request* form of this id replies with MESG_PENDING_TRANSMIT_GET_SIZE bytes, which is a separate constant from MESG_PENDING_TRANSMIT_CLEAR's own 1-byte command payload.",
    },
    0xAE: {
        "name": 'MESG_SERIAL_ERROR_ID',
        "direction": 'd2h',
        "payload_len": 1,
        "bridged": False,
        "desc": 'Serial-layer error: bad checksum, bad length, or a frame that arrived too slowly. This firmware drops malformed frames silently instead - recorded so a host-side parser can name the byte.',
    },
    0xC6: {
        "name": 'MESG_SERIAL_NUM_EXT_ID',
        "direction": 'd2h',
        "payload_len": 5,
        "bridged": True,
        "desc": "Requestable with MESG_REQUEST. A real Garmin stick answers it with the same 4-byte little-endian serial as MESG_GET_SERIAL_NUM followed by one 0x00 byte, and Zwift asks for it right after asking for 0x61. The name is this project's own and describes only the observed shape. It is deliberately not a vendor header name, because no header was consulted (ADR 0002), and the meaning of the fifth byte is unknown, so this firmware always sends 0x00 there. It answers only when radiant_ant_serial_number_get() does, and otherwise refuses with INVALID_MESSAGE, exactly like 0x61. It sits in the AP2-era 0xC0-0xC7 block described under radiant_messages; it is the only id in that block seen on the wire (0xC5 and 0xC7 are pinned from the public document, and neither is bridged).",
    },
    0xC5: {
        "name": 'MESG_SLEEP_ID',
        "direction": 'h2d',
        "payload_len": 1,
        "bridged": False,
        "host_api": 'ANT_SleepMessage',
        "desc": '[filler]. Put the device into its deep-sleep state. Implied by the ANT_DLL export ANT_SleepMessage, which Zwift resolves; the id is from the public message protocol document. Not bridged: a USB dongle has no SLEEP/MSGRDY line to wake it again.',
    },
    0xC7: {
        "name": 'MESG_SET_USB_DESCRIPTOR_STRING_ID',
        "direction": 'h2d',
        "payload_len": '1..32',
        "bridged": False,
        "desc": '[string number 0..3, characters...]. Rewrites a USB descriptor string (0 = VID/PID, 1 manufacturer, 2 product, 3 serial) on devices that store them. Not bridged: the descriptors here are fixed at build time.',
    },
}

# RadiANT extensions, kept out of MESSAGES on purpose.
RADIANT_MESSAGES = {
    0xF1: {
        "name": 'MESG_RADIANT_SEC_CONFIG_ID',
        "direction": 'h2d',
        "payload_len": 5,
        "desc": "Configure the two payload transforms on one channel. [0] channel; [1] switch bitmask - bit 0 X_CONF, bit 1 X_AUTH, bit 2 drop an unverified window instead of delivering it (default 0, deliver), bit 3 encrypt the descriptor set (REFUSED in v1 with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED - the descriptor has no counter and therefore no nonce), bit 4 send one MESG_RADIANT_SEC_VERDICT (0xF8) per judged window (valid only with bit 1, X_AUTH; refused with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED otherwise), bits 7..5 reserved must be 0; [2] MAC window W, the literal 2, 4 or 8 (W=1 is reserved for the reliable-command page); [3] secured page range low and [4] high, both bounded to 0x01..0x1F so the descriptor and the ANT+ common pages stay in the clear mechanically rather than by memory. The two switches are independent, not a ladder: X_AUTH alone is the most useful setting in the table. On a MASTER, a tuple different from the installed one is REFUSED with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE, changing nothing, while host acknowledged data or a burst is in flight or the master is answering a slave's burst; the host retries once it completes, as for 0xF2. An accepted change takes back the slot and acknowledgement payload already built, so the new policy is the one on the air when this answers, at the cost of at most one silent slot. An identical tuple, and any tuple to a slave, is never refused. An identical tuple (a retry) changes nothing: windows in flight, the replay floor and the sender's tag in progress are kept. A change discards the windows in flight and restarts the sender's tag but keeps the replay floor (docs/radiant-security.md sec 3.2, 3.5 and 7.6).",
    },
    0xF2: {
        "name": 'MESG_RADIANT_SET_KEY_ID',
        "direction": 'h2d',
        "payload_len": 18,
        "desc": "Install the one 16-byte root key for a channel. [0] channel; [1] key length in bits, 128 and nothing else in v1; [2..17] the key. Everything else - K_enc, K_auth, K_id, K_cmd - is derived from it, so a pairing moves exactly sixteen bytes. WRITE ONLY: there is no read arm anywhere, and MESG_REQUEST for 0xF2 answers RADIANT_WIRE_INVALID_MESSAGE rather than a key. NOT checked against other channels: the host gives each live channel a distinct root or base device number, or two channels given one epoch by 0xF3 share a keystream (docs/radiant-security.md sec 3.5). On a MASTER, REFUSED with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE while host acknowledged data or a burst is in flight. A different root (a real rekey) on a keyed, secured master takes back the slot and acknowledgement payload built under the old key before this answers, as a changed 0xF1 does; the channel is then pending until 0xF3. The root already installed (a retry) changes nothing. A failed import changes nothing either: the new root is imported before the old one is destroyed. Once keyed, a MASTER refuses a 0x51 that changes its device number (CHANNEL_IN_WRONG_STATE; unassign to re-number), since the number is bound into the keys and the nonce. On TI the take-back's RF_flushCmd is asynchronous, so a frame already on the air may complete.",
    },
    0xF3: {
        "name": 'MESG_RADIANT_EPOCH_ID',
        "direction": 'h2d',
        "payload_len": 14,
        "desc": "Set the epoch and its time anchor. [0] channel; [1] flags, bit 0 = the epoch is coarse real time (minutes since the RadiANT date) rather than a bare ordinal; [2..5] epoch (u32 LE); [6..13] microseconds into that epoch (u64 LE), which is the phase a receiver derives the slot counter from rather than from arrival history; it may exceed the dongle's uptime (the anchor then lies before its boot). REFUSES an epoch less than or equal to the current one, refuses epochs near 0xFFFFFFFF so a counter wrap always has headroom, and refuses a phase of more than INT32_MAX channel periods or whose whole wraps would pass that headroom, changing nothing. REFUSED with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE until the host has set the channel period with 0x43 on this assignment (the assign default does not count); once an epoch is set, a 0x43 that changes the period is refused the same way, until a different root or an unassign. No transform enables until this has been set after a reset: a reboot that restarts the counter under an unchanged epoch is a two-time pad for X_CONF and a full session replay against X_AUTH. WRITE ONLY: MESG_REQUEST for 0xF3 answers RADIANT_WIRE_INVALID_MESSAGE. The epoch, the expected slot index and the armed state read back through 0xF4; the exact phase and the real-time flag are not retained, so nothing could echo them.",
    },
    0xF4: {
        "name": 'MESG_RADIANT_SEC_STATUS_ID',
        "direction": 'd2h',
        "payload_len": 31,
        "desc": "Per-channel security state, requested with MESG_REQUEST (0x4D). [0] channel; [1] structure version, 1; [2] switches currently active, as in 0xF1; [3] W; [4] page range low; [5] high; [6..9] epoch (u32 LE); [10..11] the expected slot index, low 16 bits (u16 LE); [12..13] windows verified; [14..15] windows unverified; [16..17] non-broadcast frames dropped for carrying a secured-range page; [18..19] frames dropped as replay or time-inconsistent; [20..21] windows dropped by the deliver policy, plus secured-range pages dropped while the channel is pending (bit 0 of [30] set, bit 1 clear); [22] epoch advances since the key was installed (u8, saturating); [23] the most recent verdict - 0 clear, 1 verified, 2 unverified; [24..25] enrolments, the pairings on this channel that took (the 0xF5 host exchange and the over-air enrolment window alike; attempts that were refused are not counted); [26..27] secured-range broadcasts a master channel heard and refused (a legitimate slave never sends one on a secured channel, so each is a forgery or the master's own window reflected back; docs/radiant-security.md sec 7.6); [28..29] 0xF8 window-verdict events the firmware's event queue refused (ring refusals only: a 0xF8 the USB bridge drops on backlog, and a window discarded before its verdict, show only as 0xF8 seq gaps); [30] state flags - bit 0 keyed (a root and X_CONF or X_AUTH on), bit 1 armed (keyed and an epoch set); keyed without armed is PENDING, after a 0xF2 that installed a new root and before the 0xF3 that follows it, and a pending channel withholds secured-range pages on TX and drops them on RX rather than passing them in the clear (a 0xF2 re-sending the root already installed changes nothing). A 26-, 28- or 30-byte body is the same version without the later fields. All counters are u16 LE and saturate rather than wrapping. An unkeyed channel answers zeros and a clear verdict, with the version still set. VERSIONING: fields are only ever added at the end and an offset is never reused. The structure version stays 1 throughout the beta, whatever is added, so a reader tells which fields exist from the body length and treats the version as nothing more than a sanity check. A reader refuses a body shorter than it needs, and decodes the fields it knows from a longer body. This exists so a host that does not take the 0xF8 window-verdict events still has an auditable stream: deliver-as-unverified only means something if unverified cannot be silently treated as verified. The enrolment counter is readable by a host on the node that did the enrolment; other receivers cannot see it over the air.",
    },
    0xF5: {
        "name": 'MESG_RADIANT_PAIRING_ID',
        "direction": 'both',
        "payload_len": '2..34',
        "desc": "Drive the in-the-clear pairing exchange. [0] channel; [1] sub-command; the argument starts at [2] - 0x00 leave pairing mode, 0x01 enter it with a timeout in seconds at [2] (0 means the 60 s default), 0x02 the host's 32-byte X25519 scalar at [2..33], 0x03 the peer's 32-byte public key at [2..33] (DH only, nothing installed), 0x04 role at [2] and this end's 16-byte nonce at [3..18], 0x05 the responder's 16-byte commitment at [2..17], 0x06 the peer's 16-byte nonce at [2..17]. The reply echoes the channel and sub-command at [0..1] and carries, from [2], the local public key (0x02), the responder's commitment (0x04 as responder) or the comparison fingerprint as a u24 LE (0x06). The fingerprint exists only after a commit/reveal of nonces, so a man in the middle cannot grind key pairs until both ends show the same digits; the sequence is under the radiant_pairing enum. THE SCALAR COMES FROM THE HOST because no dongle image turns on a radiant_sec_rng() backend (CONFIG_RADIANT_SEC_RNG_PSA or _ENTROPY, which node builds use for ADR 0020); the honest consequence is that a host-less node cannot pair this way. Pairing in the clear is structural rather than an oversight - see docs/radiant-security.md section 7.4.",
    },
    0xF6: {
        "name": 'MESG_RADIANT_HEALTH_ID',
        "direction": 'd2h',
        "payload_len": '30..36',
        "desc": "What the dongle threw away, requested with MESG_REQUEST (0x4D). Request-only: 0xF6 is never emitted unsolicited, so a host that never asks sees a byte stream identical to a build without it. (The one RadiANT message that is sent unsolicited, 0xF8, is sent only to a host that opted in through 0xF1 bit 4.) [0] structure version, 1; [1] flags, bit 0 = at least one counter has saturated, so the whole set is a floor rather than a total; [2..3] ANT events dropped because the USB TX queue was full; [4] deepest that queue has been, in frames, out of ANT_TX_QUEUE_DEPTH; [5] deepest the radio event queue has been, out of its own depth; [6..7] event-queue overflow marks; [8..9] times bulk-OUT was left unarmed for host backpressure; [10..11] malformed network-key requests (since ADR 0029 every well-formed key is accepted, so a core build reads 0); [12..13] scheduler windows missed; [14..15] failed; [16..17] denied by the arbiter; [18..19] burst transfers that hit the 1000 ms back-pressure stall; [20..21] search windows the pump declined to post WHILE a channel was still searching and its slot was held for something else, which is discovery work outstanding that could not get on the air; [22..23] bytes discarded by the host-frame parser while hunting for SYNC (0xA4), i.e. framing lost outright, plus one per partial frame abandoned at a stream boundary (a new USB session, or a SYNC after host silence mid-frame longer than CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS, default 20 ms); [24..25] frames that reached a full, in-range XOR checksum and failed it - framed but corrupt, kept apart from [22..23] on purpose (one points at a host out of step, the other at a noisy link); [26..27] radio RX events whose channel op was no longer the one that channel owned by the time they were processed; [28..29] USB bulk-IN transfers that never completed within their timeout, i.e. the host stopped polling. [30..31] OPTIONAL, sets_advanced_uncovered: sets of the MPSL sweep that finished their dwell having listened to fewer than all phases of the channel period, measured only on a build with CONFIG_RADIANT_SEARCH_COVERAGE (which an MPSL build enabling these health counters takes on). UNLIKE the rest it clamps at 65534 WITHOUT setting the flag in [1]: it climbs for as long as a search runs, and a flag set by it would mark every other field a floor for the reason given below. [32..33] OPTIONAL, uart_rx_overruns: receiver-overrun events on a UART transport (the driver reported UART_ERROR_OVERRUN), each at least one lost host byte. The hardware flag is sticky until read, so it adds at most 1 per ISR pass however many bytes were lost: a floor on lost bytes, not a count. Measured only on a UART transport whose driver reports overruns (cc13xx_cc26xx, nRF UARTE); host_desync/host_csum move with it. It saturates like the rest (flag in [1]) but at 65534. [34..35] OPTIONAL, native_keys: network keys given a RadiANT-native address (ADR 0029), i.e. private networks only RadiANT devices hear; measured only where the radiant runtime maps keys (CONFIG_RADIANT_ANT_HEALTH_HOOK). Saturates like [32..33]. NOT MEASURED: an optional field this build or transport cannot measure reads 0xFFFF (never 0, which would claim none), and a measured count never reaches 0xFFFF. Firmware since 2026-12-09 always answers 36 bytes, from 2026-11-16 34 bytes; earlier firmware answered 30 bytes, or 32 with coverage, leaving absent fields out instead. A reader treats an absent field and 0xFFFF alike. All the others are u16 LE and all saturate rather than wrap, which is what the flag in [1] is for: it distinguishes 65535 from 65535-and-counting. VERSIONING: fields are only ever added at the end and an offset is never reused. The structure version stays 1 throughout the beta, whatever is added, so a reader tells which fields exist from the body length and treats the version as nothing more than a sanity check. A reader refuses a body shorter than it needs, and decodes the fields it knows from a longer body. THE OTHER HALF OF [20..21] IS DELIBERATELY ABSENT. A decline because NO channel was searching is discovery having succeeded, not failed, and it is not loss - and the pump runs about 31 times a second regardless, so such a field would climb forever on an idle dongle and saturate in about 35 minutes. Measured on the first hardware read of this reply: 231 within nine seconds of boot with no channel ever opened. Since saturation sets the flag in [1], that one field would have made every OTHER field on the board read as a floor. It was carried by the SWEEP debug log line, which was retired with that instrument; the reason this field is absent from the reply stands on its own. WHY THIS EXISTS. tools/ab_gates.toml's unexplained_loss.max = 0 is a SITTING INVALIDATOR rather than a gate: a hole with no RX_FAIL means the loss happened on the host or inside the dongle, and loss_accounting() cannot tell those two apart. A firmware-side witness splits that bucket. That check has already caught 0.4 pp of imaginary loss once; a second source makes it sharper. And on a Feather - no debugger, the board most people flash - the LOG_WRN that is the only record of a drop today does not exist at all. DEPTHS 32 AND 64 ARE NOT THE ANSWER TO A NON-ZERO [2..3]. At 3103 msg/s a 64-byte frame arrives every ~322 us, so depth 32 is about 10 ms of buffer. If the host stops reading for longer than that, a deeper queue converts a drop into LATENCY - the wrong trade for a protocol whose whole value is a 0.345 ms p50.",
    },
    0xF7: {
        "name": 'MESG_RADIANT_DIAG_ID',
        "direction": 'd2h',
        "payload_len": 36,
        "desc": "Diagnostic counters, one page per request: MESG_REQUEST (0x4D) with the page number in the channel byte. Request-only and answered only by a build with CONFIG_RADIANT_DIAG_COUNTERS (on the dongles, CONFIG_ANT_DONGLE_DIAG); a page this build does not have answers INVALID_PARAMETER_PROVIDED. Every page has the same shape: [0] page; [1] structure version, 1; [2] flags, bit 0 = a field on this page reads 0xFFFFFFFF, i.e. not measured on this build or backend (never 0, which means zero); [3] backend id, 0 null, 1 nRF, 2 cc26xx, 0xFF the test fake; [4..35] eight u32 LE counters that WRAP rather than saturate - read a before/after pair and take the difference. Pages: 0 api (scheduler dones, missed, failed, denied; slots missed, denied; receive events; transfers failed for no ack); 1 a master's turnaround window (posted, refused, skipped, dropped because no longer tracking, done OK, done MISSED, done otherwise, frames heard in it); 2 burst continuation (blocks submitted, late, host turnaround min and max in us, transmit slots expired in the scheduler, the smallest transmit margin in us as an i32, scheduler arm refusals, scheduler misses); 3 and 4 the backend table (radiant_radio_diag_get(): RX posted, refused, terminals OK, empty, error, command-status errors, the last such status, hardware sync matches; software-address mismatches, window-test drops, CRC fails, decoy-sync hits, hardware not-OK/ignored, buffer-full, longest receive drain in us, smallest arm lead in us); 5 and 6 radiant_search_stats (windows, sets advanced, sweeps, frames OK, CRC fails, acquisitions, scan reports, timeouts; cache steers, cache acquisitions, permit refusals, RSSI refusals, decode failures, bad filter index, late events, sets advanced uncovered); 7 the search/track hand-off, ADR 0022 gate 3 (search frames in flight at a chunk's hardware close and at an abort, search frames ending within 300 us of the close - these three from the backend table, 0xFFFFFFFF where it cannot see them; bounded receive windows armed opening past their start, the largest such lateness in us, bounded windows expired while a scan chunk held the radio; transmits and receive windows refused because their start compare was written behind the counter, from the backend table, 0xFFFFFFFF on backends without that check; reserved and 0xFFFFFFFF until 2026-11-14); 8 timing, worst cases since boot except the two counts (frames in the longest receive drain, longest work on one receive entry with the core callback excluded, longest software CRC, longest synchronous receive callback - all in us, 0xFFFFFFFF on backends without a drain loop such as nRF; longest scheduler pass with interrupts off in us, most pass steps in one pass, passes over 100 us; receive drains over 250 us); 9 pass breakdown, worst cases since boot except the last (per pass: expiry sweep, arm decision, backend arm calls, done callbacks, book_ahead - in us on the core's cycle counter, 0xFFFFFFFF where it does not run; the pass's now to the backend's now at its early arm check in us; the smallest slack at that check on an accepted arm in us as an i32, 0x7FFFFFFF until the first; arms that check refused ETIME); 10 receive integrity (CRC frames repaired, unrepairable, repairs refuted, repairs implausible - 0xFFFFFFFF without CRC repair; frames the nRF late-ISR guard dropped; worst nRF END-interrupt lateness in us; longest cc26xx rx_t_sync and longest match plus copies of one receive entry in us); 11 scheduler contention (windows merged, operations preempted, windows replanned, arm refusals other than busy, transmits armed, stale events; tracked slots the scheduler dropped and reported as EVENT_CHANNEL_COLLISION; receives let go to alternate the loser, ADR 0024); 12 page 11's stale events by site (receive events carrying a frame for a retired operation, other receive events for one, frames with a filter index the window did not have, transmit events, energy detect events - 0xFFFFFFFF without ED scan; three reserved, 0xFFFFFFFF); 13 slave acknowledged-data outcomes (transfers the watchdog terminated; held commands that expired with no opener while tracking or, if accepted in search, while still searching, that failed because the channel dropped to search, that were sent from the reacquiring frame; transfers failed on a wrong acknowledgement, transfers the engine or radio refused to start; two reserved, 0xFFFFFFFF). VERSIONING: pinned at 1; a field's meaning never changes and a new meaning is a new page. docs/decisions.md#adr-0023 has the reasoning and radiant/include/radiant/radiant_diag.h the layout.",
    },
    0xF8: {
        "name": 'MESG_RADIANT_SEC_VERDICT_ID',
        "direction": 'd2h',
        "payload_len": 7,
        "desc": "One window's verdict on a secured channel, sent unsolicited, but ONLY on a channel whose 0xF1 set bit 4 (with X_AUTH); without that bit the byte stream is identical to a build without this message. [0] channel; [1] verdict - 1 verified, 2 unverified (never 0; any other value is refused by a reader); [2..3] window_start, the 16-bit counter of the window's first packet (u16 LE); [4] W, 2, 4 or 8; [5..6] seq (u16 LE), this channel's verdict count: one more per verdict, never reset while the channel keeps its key, and one more again whenever the firmware throws away a window that was waiting for its verdict (a host 0xF1 that changes the policy, the host's 0xF3, an epoch advance, a new device-number candidate, a channel close or open), so any verdict that will never come shows as a gap. VERSIONING: as 0xF4, fields are only appended and a reader decodes the fields it knows from a longer body. The window covers counters window_start .. window_start+W-1. COVERAGE: a verdict covers only BROADCAST_DATA on the same channel whose page byte [0] is inside the secured range (0xF4 [4..5]); a page outside it is cleartext, never judged, whatever its byte [1]. A covered packet maps to the window by payload byte [1], the counter's low 8 bits: (byte1 - window_start) mod 256 < W, unambiguous since W <= 8. Sent after every packet it covers, in the same queue; under the drop policy (0xF1 bit 2) a verified window's held packets are released immediately before it. Data delivery is unchanged by this bit. THE HOST RULE, which is what makes the event safe to act on: (1) a packet is resolved by the FIRST covering 0xF8 that arrives after it, and is never re-resolved by a later one - window_start values repeat and arrive out of order (a forged packet with a past or future counter reopens or opens a window, giving that window an UNVERIFIED and later, for the genuine packets, possibly a VERIFIED; only the first one after a packet is that packet's); (2) a seq gap, EVENT_QUE_OVERFLOW (0x35, sent as channel 0 but meaning every channel, and it can arrive BEFORE packets queued ahead of the loss) or EVENT_SERIAL_QUE_OVERFLOW (0x34), or any loss the host's own transport reports makes every packet still pending unverified (on every channel for the two events) - settled BEFORE the 0xF8 that revealed a gap is applied, so a lost UNVERIFIED cannot be replaced by a later VERIFIED for the same window_start; (3) a genuine verdict for window k comes on the last packet of window k+1, so a packet pending longer than 2W-1 channel periods (plus transport slack) is unverified, and this deadline is checked before EVERY 0xF8 is applied - a host that stops reading for longer than it settles everything it held. A genuine window just before a run of clear-only windows is judged later than that (its tag rides on to the next window with secured packets), so the deadline settles its packets unverified first: fail-safe, genuine data marked unverified, never the reverse; (4) pending packets are settled unverified on CHANNEL_CLOSED, on the host's own 0xF3 for the channel, on its own 0xF1 for the channel unless it knows that tuple is already installed, and on reset. An identical 0xF1 throws nothing away and spends no seq, so a flush on it only marks genuine packets unverified; a 0xF1 that changes the policy, or one sent while the host is unsure which tuple is installed (a retry of an unanswered 0xF1 that may have changed it), is flushed. Also settled is everything pending when the first 0xF8 after any of these (or after the host starts listening) arrives: that first verdict only sets the seq baseline and binds nothing, because packets still in flight from before the flush may be judged by no verdict at all. A host using 0xF8 must not filter EVENT_CHANNEL_CLOSED (0x07) with MESG_EVENT_FILTER_CONFIG (0x79). tools/ant_sec.py VerdictResolver implements this rule.",
    },
}
RADIANT_RESERVED_RANGE = '0xF9-0xFA'

MESSAGE_NAMES = {mid: info["name"] for mid, info in MESSAGES.items()}
MESSAGE_IDS = {info["name"]: mid for mid, info in MESSAGES.items()}

# Message ids the bridge's dispatch() implements today.
BRIDGED_MESSAGE_IDS = frozenset(
    mid for mid, info in MESSAGES.items() if info["bridged"]
)

CHANNEL_TYPES = {
    'CHANNEL_TYPE_SLAVE': 0x00,
    'CHANNEL_TYPE_MASTER': 0x10,
    'CHANNEL_TYPE_SHARED_SLAVE': 0x20,
    'CHANNEL_TYPE_SHARED_MASTER': 0x30,
    'CHANNEL_TYPE_SLAVE_RX_ONLY': 0x40,
    'CHANNEL_TYPE_MASTER_TX_ONLY': 0x50,
}
CHANNEL_TYPES_BY_VALUE = {value: name for name, value in CHANNEL_TYPES.items()}

EXT_ASSIGN = {
    'EXT_PARAM_ALWAYS_SEARCH': 0x01,
    'EXT_PARAM_FREQUENCY_AGILITY': 0x04,
    'EXT_PARAM_AUTO_SHARED_SLAVE': 0x08,
    'EXT_PARAM_FAST_INITIATION_MODE': 0x10,
    'EXT_PARAM_ASYNC_TX_MODE': 0x20,
}
EXT_ASSIGN_BY_VALUE = {value: name for name, value in EXT_ASSIGN.items()}

CHANNEL_STATUS = {
    'STATUS_UNASSIGNED_CHANNEL': 0x00,
    'STATUS_ASSIGNED_CHANNEL': 0x01,
    'STATUS_SEARCHING_CHANNEL': 0x02,
    'STATUS_TRACKING_CHANNEL': 0x03,
    'STATUS_CHANNEL_STATE_MASK': 0x03,
}
# No CHANNEL_STATUS_BY_VALUE: two names in this group share a value on purpose,
# and a reverse lookup would silently pick one.

RADIO_TX_POWER = {
    'RADIO_TX_POWER_LVL_0': 0x00,
    'RADIO_TX_POWER_LVL_1': 0x01,
    'RADIO_TX_POWER_LVL_2': 0x02,
    'RADIO_TX_POWER_LVL_3': 0x03,
    'RADIO_TX_POWER_LVL_4': 0x04,
    'RADIO_TX_POWER_LVL_5': 0x05,
    'RADIO_TX_POWER_LVL_CUSTOM': 0x80,
}
RADIO_TX_POWER_BY_VALUE = {value: name for name, value in RADIO_TX_POWER.items()}

LIB_CONFIG = {
    'LIB_CONFIG_RADIO_CONFIG_ALWAYS': 0x01,
    'LIB_CONFIG_MESG_OUT_INC_TIME_STAMP': 0x20,
    'LIB_CONFIG_MESG_OUT_INC_RSSI': 0x40,
    'LIB_CONFIG_MESG_OUT_INC_DEVICE_ID': 0x80,
    'LIB_CONFIG_DEVICE_ID_ONLY': 0x80,
    'LIB_CONFIG_ALL_EXT_FIELDS': 0xE0,
    'LIB_CONFIG_MASK_ALL': 0xFF,
}
# No LIB_CONFIG_BY_VALUE: two names in this group share a value on purpose, and
# a reverse lookup would silently pick one.

EXT_FLAGS = {
    'EXT_FLAG_CHANNEL_ID': 0x80,
    'EXT_FLAG_RSSI': 0x40,
    'EXT_FLAG_RX_TIMESTAMP': 0x20,
}
EXT_FLAGS_BY_VALUE = {value: name for name, value in EXT_FLAGS.items()}

RSSI = {
    'RSSI_MEASUREMENT_TYPE_DBM': 0x20,
}
RSSI_BY_VALUE = {value: name for name, value in RSSI.items()}

STARTUP_REASONS = {
    'STARTUP_POWER_ON_RESET': 0x00,
    'STARTUP_HARDWARE_RESET_LINE': 0x01,
    'STARTUP_WATCH_DOG_RESET': 0x02,
    'STARTUP_COMMAND_RESET': 0x20,
    'STARTUP_SYNCHRONOUS_RESET': 0x40,
    'STARTUP_SUSPEND_RESET': 0x80,
}
STARTUP_REASONS_BY_VALUE = {value: name for name, value in STARTUP_REASONS.items()}

EVENT_CODES = {
    'EVENT_RX_SEARCH_TIMEOUT': 0x01,
    'EVENT_RX_FAIL': 0x02,
    'EVENT_TX': 0x03,
    'EVENT_TRANSFER_RX_FAILED': 0x04,
    'EVENT_TRANSFER_TX_COMPLETED': 0x05,
    'EVENT_TRANSFER_TX_FAILED': 0x06,
    'EVENT_CHANNEL_CLOSED': 0x07,
    'EVENT_RX_FAIL_GO_TO_SEARCH': 0x08,
    'EVENT_CHANNEL_COLLISION': 0x09,
    'EVENT_TRANSFER_TX_START': 0x0A,
    'EVENT_RX_DATA_OVERFLOW': 0x0B,
    'EVENT_TRANSFER_NEXT_DATA_BLOCK': 0x11,
}
EVENT_CODES_BY_VALUE = {value: name for name, value in EVENT_CODES.items()}

RESPONSE_CODES = {
    'RESPONSE_NO_ERROR': 0x00,
    'CHANNEL_IN_WRONG_STATE': 0x15,
    'CHANNEL_NOT_OPENED': 0x16,
    'CHANNEL_ID_NOT_SET': 0x18,
    'CLOSE_ALL_CHANNELS': 0x19,
    'TRANSFER_IN_PROGRESS': 0x1F,
    'TRANSFER_SEQUENCE_NUMBER_ERROR': 0x20,
    'TRANSFER_IN_ERROR': 0x21,
    'TRANSFER_BUSY': 0x22,
    'MESSAGE_SIZE_EXCEEDS_LIMIT': 0x27,
    'INVALID_MESSAGE': 0x28,
    'INVALID_NETWORK_NUMBER': 0x29,
    'INVALID_LIST_ID': 0x30,
    'INVALID_SCAN_TX_CHANNEL': 0x31,
    'INVALID_PARAMETER_PROVIDED': 0x33,
    'EVENT_SERIAL_QUE_OVERFLOW': 0x34,
    'EVENT_QUE_OVERFLOW': 0x35,
    'RADIANT_PAIR_COMMIT_MISMATCH': 0xF5,
}
RESPONSE_CODES_BY_VALUE = {value: name for name, value in RESPONSE_CODES.items()}

ADV_BURST = {
    'ADV_BURST_MODE_DISABLE': 0x00,
    'ADV_BURST_MODE_ENABLE': 0x01,
    'ADV_BURST_MODES_SIZE_8_BYTES': 0x01,
    'ADV_BURST_MODES_SIZE_16_BYTES': 0x02,
    'ADV_BURST_MODES_SIZE_24_BYTES': 0x03,
    'ADV_BURST_MODES_FREQ_HOP': 0x01,
}
# No ADV_BURST_BY_VALUE: two names in this group share a value on purpose, and
# a reverse lookup would silently pick one.

SDU = {
    'INVALID_SDU_MASK': 0xFF,
    'SDU_MASK_ACK_CONFIG_BIT': 0x80,
}
SDU_BY_VALUE = {value: name for name, value in SDU.items()}

ENCRYPTION = {
    'ENCRYPTION_DISABLED_MODE': 0x00,
    'ENCRYPTION_INFO_SET_CRYPTO_ID': 0x00,
    'ENCRYPTION_INFO_SET_CUSTOM_USER_DATA': 0x01,
    'ENCRYPTION_INFO_SET_RNG_SEED': 0x02,
    'ENCRYPTION_INFO_GET_SUPPORTED_MODE': 0x00,
    'ENCRYPTION_INFO_GET_CRYPTO_ID': 0x01,
    'ENCRYPTION_INFO_GET_CUSTOM_USER_DATA': 0x02,
    'ENCRYPTION_USER_DATA_SIZE': 19,
    'ENCRYPTION_KEY_SIZE': 16,
    'MAX_SUPPORTED_ENCRYPTION_MODE': 0x02,
}
# No ENCRYPTION_BY_VALUE: two names in this group share a value on purpose, and
# a reverse lookup would silently pick one.

BURST_HEADER = {
    'BURST_HEADER_CHANNEL_MASK': 0x1F,
    'BURST_HEADER_SEQ_SHIFT': 5,
    'BURST_HEADER_SEQ_MASK': 0x03,
    'BURST_HEADER_LAST': 0x80,
}
BURST_HEADER_BY_VALUE = {value: name for name, value in BURST_HEADER.items()}

RADIANT_PAIRING = {
    'RADIANT_PAIR_LEAVE': 0x00,
    'RADIANT_PAIR_ENTER': 0x01,
    'RADIANT_PAIR_SCALAR': 0x02,
    'RADIANT_PAIR_EXCHANGE': 0x03,
    'RADIANT_PAIR_NONCE': 0x04,
    'RADIANT_PAIR_PEER_COMMIT': 0x05,
    'RADIANT_PAIR_PEER_NONCE': 0x06,
}
RADIANT_PAIRING_BY_VALUE = {value: name for name, value in RADIANT_PAIRING.items()}

# Capabilities: byte index -> (field name, ((bit, name, description), ...)).
CAPABILITY_BYTES = {
    0: ('max_channels', (
    )),
    1: ('max_networks', (
    )),
    2: ('standard_options', (
        (0x01, 'CAPABILITIES_NO_RECEIVE_CHANNELS', 'Cannot receive.'),
        (0x02, 'CAPABILITIES_NO_TRANSMIT_CHANNELS', 'Cannot transmit.'),
        (0x04, 'CAPABILITIES_NO_RECEIVE_MESSAGES', 'No receive messages.'),
        (0x08, 'CAPABILITIES_NO_TRANSMIT_MESSAGES', 'No transmit messages.'),
        (0x10, 'CAPABILITIES_NO_ACKD_MESSAGES', 'No acknowledged data.'),
        (0x20, 'CAPABILITIES_NO_BURST_MESSAGES', 'No burst.'),
    )),
    3: ('advanced_options', (
        (0x02, 'CAPABILITIES_NETWORK_ENABLED', 'MESG_NETWORK_KEY is supported.'),
        (0x08, 'CAPABILITIES_SERIAL_NUMBER_ENABLED', 'The device has a readable serial number.'),
        (0x10, 'CAPABILITIES_PER_CHANNEL_TX_POWER_ENABLED', 'MESG_CHANNEL_RADIO_TX_POWER (0x60) is supported.'),
        (0x20, 'CAPABILITIES_LOW_PRIORITY_SEARCH_ENABLED', 'MESG_SET_LP_SEARCH_TIMEOUT is supported.'),
        (0x40, 'CAPABILITIES_SCRIPT_ENABLED', 'SensRcore scripting.'),
        (0x80, 'CAPABILITIES_SEARCH_LIST_ENABLED', 'Inclusion/exclusion lists (0x59, 0x5A).'),
    )),
    4: ('advanced_options_2', (
        (0x01, 'CAPABILITIES_LED_ENABLED', 'MESG_ENABLE_LED_FLASH. Reported OFF here, which is why a host that has ANT_EnableLED never sends 0x68.'),
        (0x02, 'CAPABILITIES_EXT_MESSAGE_ENABLED', 'Extended output fields - the whole lib config mechanism.'),
        (0x04, 'CAPABILITIES_SCAN_MODE_ENABLED', 'MESG_OPEN_RX_SCAN_MODE. Reported OFF in this generated reply, which is why a host that has ANT_OpenRxScanMode never sends 0x5B on this build. radiant reports the bit on instead, and as of 2026-08-10 0x5B is bridged there to match - see the 0x5B message row and docs/backends.md.'),
        (0x10, 'CAPABILITIES_PROX_SEARCH_ENABLED', 'MESG_PROX_SEARCH_CONFIG. radiant sets it where the radio reports RSSI, which is where the threshold is enforced.'),
        (0x20, 'CAPABILITIES_EXT_ASSIGN_ENABLED', 'The optional fourth byte of MESG_ASSIGN_CHANNEL.'),
        (0x40, 'CAPABILITIES_FS_ANTFS_ENABLED', 'ANT-FS file system.'),
        (0x80, 'CAPABILITIES_FIT1_ENABLED', 'FIT1 support.'),
    )),
    5: ('max_sensrcore_channels', (
    )),
    6: ('advanced_options_3', (
        (0x01, 'CAPABILITIES_ADVANCED_BURST_ENABLED', "MESG_CONFIG_ADV_BURST (0x78). The capabilities form of 0x78 reports 8 bytes as the maximum packet size. On the core and stub backends, packets on air are 8 bytes; host blocks (16/24) are accepted and fragmented. sdk-ant passes the SoftDevice's reply through. ANT Message Protocol and Usage Rev 5.1: sec 9.5.7.7 p.123, sec 9.5.2.27 pp.82-83."),
        (0x02, 'CAPABILITIES_EVENT_BUFFERING_ENABLED', 'MESG_EVENT_BUFFERING_CONFIG (0x74). The one bit this firmware honestly reports as zero, because sdk-ant has no API for it.'),
        (0x04, 'CAPABILITIES_EVENT_FILTERING_ENABLED', 'MESG_EVENT_FILTER_CONFIG (0x79). RadiANT honours it.'),
        (0x08, 'CAPABILITIES_HIGH_DUTY_SEARCH_ENABLED', 'MESG_HIGH_DUTY_SEARCH_MODE (0x77). Advertised and not bridged, on purpose - see the README.'),
        (0x10, 'CAPABILITIES_SEARCH_SHARING_ENABLED', 'MESG_ACTIVE_SEARCH_SHARING (0x81). The sdk-ant reference sets it; RadiANT reports 0 (the command is accepted and stored, nothing acts on it).'),
        (0x20, 'CAPABILITIES_RADIO_COEX_CONFIG_ENABLED', 'Radio coexistence configuration. No host API reaches it.'),
        (0x40, 'CAPABILITIES_SELECTIVE_DATA_UPDATE_ENABLED', 'MESG_SDU_CONFIG / MESG_SDU_SET_MASK (0x7A, 0x7B). The sdk-ant reference sets it; RadiANT reports 0 (accepted and stored, never applied).'),
        (0x80, 'CAPABILITIES_ENCRYPTED_CHANNEL_ENABLED', 'Single-channel encryption (0x7D-0x7F). Advertised whether or not the write side was compiled in: the bit describes what the radio layer can do, not what the bridge chose to expose. The sdk-ant reference sets it; RadiANT reports 0, because it declines AES-CTR (enable is refused).'),
    )),
    7: ('advanced_options_4', (
        (0x01, 'CAPABILITIES_RFACTIVE_NOTIFICATION_ENABLED', 'RF-active notification: an event when the time to the next synchronous RF activity exceeds a configured threshold. Set in the observed reply.'),
        (0x02, 'CAPABILITIES_DATA_FILTERING_ENABLED', 'Data filtering. Clear in the observed reply.'),
        (0x04, 'CAPABILITIES_SEARCH_UPLINK_ENABLED', 'Search uplink. Set in the observed reply.'),
        (0x08, 'CAPABILITIES_GROUP_TRANSMITTER_INITIATION_ENABLED', 'Group transmitter initiation - the master-side meaning of the channel search timeout. Set in the observed reply.'),
        (0x10, 'CAPABILITIES_TIME_BASE_ENABLED', 'Extended time base: a 4-byte RTC timestamp instead of the 2-byte ANT one. Clear in the observed reply.'),
        (0x20, 'CAPABILITIES_TIME_SYNC_ENABLED', 'Time sync. Clear in the observed reply.'),
        (0x40, 'CAPABILITIES_PA_LNA_SUPPORT_ENABLED', 'External PA/LNA GPIO control during radio events. Clear in the observed reply.'),
    )),
    8: ('advanced_options_5', (
        (0x01, 'CAPABILITIES_CHANNEL_START_OFFSET_ENABLED', 'Channel start offset - the second parameter of radiant_ant_channel_open_with_offset(). Set in the observed reply, which is the capability behind the offset form existing at all.'),
        (0x02, 'CAPABILITIES_SEARCHING_CHANNEL_UPLINK_ENABLED', 'Background searching channel uplink. Set in the observed reply.'),
        (0x04, 'CAPABILITIES_ID_MATCH_FIX_ON_SHARED_CHANNEL_RXBURST', 'ID-match fix for a shared-channel RX burst transfer. Set in the observed reply.'),
    )),
}

# The reply this firmware actually gives, for tools that want to diff it.
OBSERVED_CAPABILITIES = bytes.fromhex('080800b23200fd8d0f')

# Constants whose value is not recoverable without sdk-ant. Name -> why.
UNRESOLVED = {
    'MESG_RSSI_SEARCH_THRESHOLD_ID': "Proximity search threshold expressed in RSSI rather than in the proximity bins MESG_PROX_SEARCH_CONFIG (0x71) uses. Implied by the ANT_DLL export ANT_RSSI_SetSearchThreshold. Believed to sit in the 0xC0 block of AP2-era extension messages, but no value in that block is corroborated by anything in this repository - the whole host-callable API in archive/host-api/ant_dll_exports.json tops out at 0x7B - so no number is recorded here. The Wave 2 shim looked and came back empty as well: sdk-ant v2.1.0's headers define no such id, so this stays unresolved rather than merely unverified.",
}

# Constants with no witness in this repository. The Wave 2 shim asserts them.
VERIFY_IN_SHIM = (
    'SYNC_RX',
    'MESG_INVALID_ID',
    'MESG_CHANNEL_CRC_MODE_ID',
    'MESG_GET_SERIAL_NUM_ID',
    'MESG_SERIAL_NUM_SET_CHANNEL_ID_ID',
    'MESG_XTAL_ENABLE_ID',
    'MESG_SET_SEARCH_CH_PRIORITY_ID',
    'MESG_USER_CONFIG_PAGE_ID',
    'MESG_ACTIVE_SEARCH_SHARING_ID',
    'MESG_ECS_ENABLE_ID',
    'MESG_PENDING_TRANSMIT_CLEAR_ID',
    'MESG_SERIAL_ERROR_ID',
    'MESG_RSSI_SEARCH_THRESHOLD_ID',
    'MESG_SLEEP_ID',
    'MESG_VERSION_SIZE',
    'MESG_CHANNEL_STATUS_SIZE',
    'MESG_CHANNEL_CRC_MODE_SIZE',
    'MESG_SET_SEARCH_CH_PRIORITY_SIZE',
    'MESG_PENDING_TRANSMIT_GET_SIZE',
    'MESG_ACTIVE_SEARCH_SHARING_REQ_SIZE',
    'MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE',
    'CHANNEL_TYPE_SHARED_SLAVE',
    'CHANNEL_TYPE_SHARED_MASTER',
    'CHANNEL_TYPE_SLAVE_RX_ONLY',
    'CHANNEL_TYPE_MASTER_TX_ONLY',
    'EXT_PARAM_ALWAYS_SEARCH',
    'EXT_PARAM_FREQUENCY_AGILITY',
    'EXT_PARAM_AUTO_SHARED_SLAVE',
    'STATUS_ASSIGNED_CHANNEL',
    'STATUS_SEARCHING_CHANNEL',
    'STATUS_TRACKING_CHANNEL',
    'STATUS_CHANNEL_STATE_MASK',
    'LIB_CONFIG_RADIO_CONFIG_ALWAYS',
    'LIB_CONFIG_MASK_ALL',
    'EVENT_TRANSFER_NEXT_DATA_BLOCK',
    'CHANNEL_IN_WRONG_STATE',
    'CHANNEL_NOT_OPENED',
    'CHANNEL_ID_NOT_SET',
    'CLOSE_ALL_CHANNELS',
    'TRANSFER_IN_PROGRESS',
    'TRANSFER_SEQUENCE_NUMBER_ERROR',
    'TRANSFER_IN_ERROR',
    'TRANSFER_BUSY',
    'MESSAGE_SIZE_EXCEEDS_LIMIT',
    'INVALID_NETWORK_NUMBER',
    'INVALID_LIST_ID',
    'INVALID_SCAN_TX_CHANNEL',
    'EVENT_SERIAL_QUE_OVERFLOW',
    'EVENT_QUE_OVERFLOW',
    'ADV_BURST_MODES_SIZE_8_BYTES',
    'ADV_BURST_MODES_SIZE_16_BYTES',
    'SDU_MASK_ACK_CONFIG_BIT',
    'MAX_SUPPORTED_ENCRYPTION_MODE',
    'CAPABILITIES_NO_RECEIVE_CHANNELS',
    'CAPABILITIES_NO_TRANSMIT_CHANNELS',
    'CAPABILITIES_NO_RECEIVE_MESSAGES',
    'CAPABILITIES_NO_TRANSMIT_MESSAGES',
    'CAPABILITIES_NO_ACKD_MESSAGES',
    'CAPABILITIES_NO_BURST_MESSAGES',
    'CAPABILITIES_SCRIPT_ENABLED',
    'CAPABILITIES_SEARCH_LIST_ENABLED',
    'CAPABILITIES_PROX_SEARCH_ENABLED',
    'CAPABILITIES_FS_ANTFS_ENABLED',
    'CAPABILITIES_FIT1_ENABLED',
    'CAPABILITIES_RFACTIVE_NOTIFICATION_ENABLED',
    'CAPABILITIES_DATA_FILTERING_ENABLED',
    'CAPABILITIES_SEARCH_UPLINK_ENABLED',
    'CAPABILITIES_GROUP_TRANSMITTER_INITIATION_ENABLED',
    'CAPABILITIES_TIME_BASE_ENABLED',
    'CAPABILITIES_TIME_SYNC_ENABLED',
    'CAPABILITIES_PA_LNA_SUPPORT_ENABLED',
    'CAPABILITIES_CHANNEL_START_OFFSET_ENABLED',
    'CAPABILITIES_SEARCHING_CHANNEL_UPLINK_ENABLED',
    'CAPABILITIES_ID_MATCH_FIX_ON_SHARED_CHANNEL_RXBURST',
)

# ---------------------------------------------------------------------------
# The one rule that is not a constant
# ---------------------------------------------------------------------------


def checksum(data: bytes) -> int:
    """XOR of every byte handed in, SYNC included.

    Pass the whole frame except the checksum byte itself. Seeding at 0 and
    starting after SYNC - which is the natural-looking mistake - produces a
    value exactly 0xA4 off, and two implementations that both make it agree
    with each other and with nobody else. That cost this project a week.
    """
    total = 0
    for byte in data:
        total ^= byte
    return total


def frame(msg_id: int, payload: bytes = b"") -> bytes:
    """Wrap a message: SYNC, LEN, ID, payload, XOR."""
    head = bytes([SYNC_TX, len(payload), msg_id]) + bytes(payload)
    return head + bytes([checksum(head)])


def unframe(buf: bytes):
    """(msg_id, payload) for one complete frame, or None if it is not valid.

    Rejects on SYNC, on length, and on the checksum. It does not resynchronise:
    that is the caller's ring buffer's job.
    """
    if len(buf) < MSG_OVERHEAD or buf[0] != SYNC_TX:
        return None
    total = buf[1] + MSG_OVERHEAD
    if len(buf) < total or checksum(buf[: total - 1]) != buf[total - 1]:
        return None
    return buf[2], bytes(buf[3 : total - 1])
