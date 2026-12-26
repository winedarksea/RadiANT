/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ch572_usb.c - a USB serial port (CDC ACM) on the CH572's full-speed device
 * controller, for the console.
 *
 * Provenance: the CH572 datasheet V1.1, chapter "USB", and WCH's CH572SFR.h for
 * the register names; USB 2.0 chapter 9 and the CDC PSTN 1.2 requests.
 *
 * Endpoint 0 control, endpoint 1 bulk both ways, endpoint 2 the notifications
 * that a CDC device must declare and this one never sends. The interrupt does
 * the protocol; the main loop fills endpoint 1 (ch572_usb_poll()).
 */

#include <string.h>

#include "CH57x_common.h"

#include "ch572_board.h"
#include "ch572_usb.h"
#ifdef BLE_SECURITY
#include "ble_smp.h"
#endif

#define EP0_SIZE 64u
#define BULK_SIZE 64u
#define TX_RING 512u /* powers of two */
#ifndef CH572_USB_RX_RING
#define CH572_USB_RX_RING 128u /* 64, one packet, is the least */
#endif
#define RX_RING CH572_USB_RX_RING

/* pid.codes' test identity: for our own benches, never for a product. */
#define USB_VID 0x1209u
#define USB_PID 0x0001u

#define LO(x) ((uint8_t)((x) & 0xFFu))
#define HI(x) ((uint8_t)((x) >> 8))

static const uint8_t dev_desc[18] = {
	18, 1, 0x00, 0x02, 2, 0, 0, EP0_SIZE, LO(USB_VID), HI(USB_VID), LO(USB_PID), HI(USB_PID),
	0x00, 0x01, 1, 2, 3, 1,
};

#define CFG_LEN 67u
static const uint8_t cfg_desc[CFG_LEN] = {
	9, 2, CFG_LEN, 0, 2, 1, 0, 0x80, 50, /* 100 mA */
	9, 4, 0, 0, 1, 2, 2, 1, 0,           /* communication, ACM */
	5, 0x24, 0, 0x10, 0x01,              /* CDC header */
	5, 0x24, 1, 0, 1,                    /* call management */
	4, 0x24, 2, 2,                       /* ACM: line coding and state */
	5, 0x24, 6, 0, 1,                    /* union */
	7, 5, 0x82, 3, 8, 0, 255,            /* notifications */
	9, 4, 1, 0, 2, 0x0A, 0, 0, 0,        /* data */
	7, 5, 0x01, 2, BULK_SIZE, 0, 0,
	7, 5, 0x81, 2, BULK_SIZE, 0, 0,
};

/* No hyphen in the serial number: pyserial would drop it. */
#ifndef CH572_USB_PRODUCT
#define CH572_USB_PRODUCT "RadiANT CH572 console"
#endif
static const char *const strings[] = {"RadiANT", CH572_USB_PRODUCT, "RADIANTCH572"};

/* Endpoint 1's buffer is OUT then IN, 64 bytes each. */
static uint8_t ep0[EP0_SIZE] __attribute__((aligned(4)));
static uint8_t ep1[2u * BULK_SIZE] __attribute__((aligned(4)));
static uint8_t ep2[8] __attribute__((aligned(4)));

static char tx_ring[TX_RING] __attribute__((aligned(4)));
static uint8_t rx_ring[RX_RING];
static uint32_t tx_head, tx_tail;             /* main loop only */
static volatile uint32_t rx_head, rx_tail;    /* interrupt, main loop */

static volatile bool in_busy;     /* endpoint 1 IN is loaded */
static volatile bool out_held;    /* endpoint 1 OUT waits for room */
static volatile uint8_t config;
static volatile bool touched;
static bool dtr;

/* The control transfer under way. */
static const uint8_t *ctl_p;
static uint16_t ctl_left;
static bool ctl_zlp;
static uint8_t new_addr;
static bool addr_due;
static bool coding_due;
static uint8_t line_coding[7] = {0x00, 0xC2, 0x01, 0x00, 0, 0, 8}; /* 115200 8N1 */

/* ── Endpoint 0 ───────────────────────────────────────────────────────── */

static void ep0_in(uint8_t len, uint8_t tog)
{
	R8_UEP0_T_LEN = len;
	R8_UEP0_CTRL = (uint8_t)(RB_UEP_R_TOG | tog | UEP_R_RES_ACK | UEP_T_RES_ACK);
}

static void ep0_next(uint8_t tog)
{
	uint8_t n = (uint8_t)(ctl_left < EP0_SIZE ? ctl_left : EP0_SIZE);

	if (n != 0u) {
		memcpy(ep0, ctl_p, n);
		ctl_p += n;
		ctl_left = (uint16_t)(ctl_left - n);
		ctl_zlp = ctl_zlp && n == EP0_SIZE;
	} else {
		ctl_zlp = false;
	}
	ep0_in(n, tog);
}

static void ep0_stall(void)
{
	R8_UEP0_CTRL = RB_UEP_R_TOG | RB_UEP_T_TOG | UEP_R_RES_STALL | UEP_T_RES_STALL;
}

/* A string descriptor, built in the endpoint's own buffer. */
static uint16_t string_desc(uint8_t i)
{
	const char *s;
	uint8_t n = 2u;

	if (i == 0u) {
		ep0[2] = 0x09u;
		ep0[3] = 0x04u;
		n = 4u;
	} else if (i <= sizeof(strings) / sizeof(strings[0])) {
		for (s = strings[i - 1u]; *s != '\0' && n < EP0_SIZE - 2u; s++) {
			ep0[n++] = (uint8_t)*s;
			ep0[n++] = 0u;
		}
	} else {
		return 0u;
	}
	ep0[0] = n;
	ep0[1] = 3u;
	return n;
}

static void ep1_reset(void)
{
	R8_UEP1_CTRL = UEP_R_RES_ACK | UEP_T_RES_NAK;
	R8_UEP2_CTRL = UEP_T_RES_NAK;
	in_busy = false;
	out_held = false;
}

static void setup(void)
{
	uint8_t type = ep0[0];
	uint8_t req = ep0[1];
	uint16_t value = (uint16_t)(ep0[2] | (ep0[3] << 8));
	uint16_t want = (uint16_t)(ep0[6] | (ep0[7] << 8));
	uint16_t len = 0u;
	static uint8_t small[2];

	addr_due = false;
	coding_due = false;
	ctl_left = 0u;
	ctl_zlp = false;
	if ((type & 0x60u) == 0x20u) { /* class: CDC */
		switch (req) {
		case 0x20: /* SET_LINE_CODING, 7 bytes follow */
			coding_due = true;
			R8_UEP0_CTRL = RB_UEP_R_TOG | RB_UEP_T_TOG | UEP_R_RES_ACK | UEP_T_RES_NAK;
			return;
		case 0x21: /* GET_LINE_CODING */
			ctl_p = line_coding;
			len = sizeof(line_coding);
			break;
		case 0x22: { /* SET_CONTROL_LINE_STATE */
			uint32_t baud = line_coding[0] | ((uint32_t)line_coding[1] << 8) |
					((uint32_t)line_coding[2] << 16);

			if (dtr && (value & 1u) == 0u && baud == 1200u) {
				touched = true;
			}
			dtr = (value & 1u) != 0u;
			break;
		}
		case 0x23: /* SEND_BREAK */
			break;
		default:
			ep0_stall();
			return;
		}
	} else if ((type & 0x60u) == 0u) {
		switch (req) {
		case 6: /* GET_DESCRIPTOR */
			if (HI(value) == 1u) {
				ctl_p = dev_desc;
				len = sizeof(dev_desc);
			} else if (HI(value) == 2u) {
				ctl_p = cfg_desc;
				len = sizeof(cfg_desc);
			} else if (HI(value) == 3u) {
				len = string_desc(LO(value));
				if (len != 0u) {
					ep0_in((uint8_t)(len < want ? len : want), RB_UEP_T_TOG);
					return;
				}
			}
			if (len == 0u) {
				ep0_stall();
				return;
			}
			break;
		case 5: /* SET_ADDRESS, from after its status stage */
			new_addr = (uint8_t)(value & 0x7Fu);
			addr_due = true;
			break;
		case 9: /* SET_CONFIGURATION */
			config = LO(value);
			ep1_reset();
			break;
		case 8: /* GET_CONFIGURATION */
			small[0] = config;
			ctl_p = small;
			len = 1u;
			break;
		case 0: /* GET_STATUS */
			small[0] = 0u;
			small[1] = 0u;
			ctl_p = small;
			len = 2u;
			break;
		case 10: /* GET_INTERFACE */
			small[0] = 0u;
			ctl_p = small;
			len = 1u;
			break;
		case 1: /* CLEAR_FEATURE: a halted endpoint starts again at DATA0 */
			if (type == 2u && (ep0[4] & 0x0Fu) == 1u) {
				if ((ep0[4] & 0x80u) != 0u) {
					R8_UEP1_CTRL = (uint8_t)((R8_UEP1_CTRL &
							~(RB_UEP_T_TOG | MASK_UEP_T_RES)) | UEP_T_RES_NAK);
					in_busy = false;
				} else {
					R8_UEP1_CTRL &= (uint8_t)~RB_UEP_R_TOG;
				}
			}
			break;
		case 3:  /* SET_FEATURE */
		case 11: /* SET_INTERFACE */
			break;
		default:
			ep0_stall();
			return;
		}
	} else {
		ep0_stall();
		return;
	}
	ctl_left = len < want ? len : want;
	ctl_zlp = len < want && len != 0u;
	/* The first data packet, or the status stage if there is no data. */
	ep0_next(RB_UEP_T_TOG);
}

static void ep0_out(void)
{
	if (coding_due && R8_USB_RX_LEN >= sizeof(line_coding)) {
		memcpy(line_coding, ep0, sizeof(line_coding));
		coding_due = false;
		ep0_in(0u, RB_UEP_T_TOG);
		return;
	}
	/* The status stage of a read. */
	R8_UEP0_CTRL = RB_UEP_R_TOG | RB_UEP_T_TOG | UEP_R_RES_ACK | UEP_T_RES_NAK;
}

static void ep0_in_done(void)
{
	if (addr_due) {
		addr_due = false;
		R8_USB_DEV_AD = new_addr;
	}
	if (ctl_left != 0u || ctl_zlp) {
		ep0_next((uint8_t)((R8_UEP0_CTRL & RB_UEP_T_TOG) ^ RB_UEP_T_TOG));
	} else {
		R8_UEP0_CTRL = RB_UEP_R_TOG | RB_UEP_T_TOG | UEP_R_RES_ACK | UEP_T_RES_NAK;
	}
}

/* ── Interrupt ────────────────────────────────────────────────────────── */

static uint32_t rx_room(void)
{
	return RX_RING - (rx_head - rx_tail);
}

static void bulk_out(void)
{
	uint32_t n = R8_USB_RX_LEN;

	if ((R8_USB_INT_ST & RB_UIS_TOG_OK) == 0u) {
		return; /* a repeat of a packet already taken */
	}
	for (uint32_t i = 0u; i < n; i++) {
		rx_ring[(rx_head + i) % RX_RING] = ep1[i];
	}
	rx_head += n;
	R8_UEP1_CTRL ^= RB_UEP_R_TOG;
	if (rx_room() < BULK_SIZE) {
		R8_UEP1_CTRL = (uint8_t)((R8_UEP1_CTRL & ~MASK_UEP_R_RES) | UEP_R_RES_NAK);
		out_held = true;
	}
}

static void usb_event(void)
{
	uint8_t flags = R8_USB_INT_FG;

	if ((flags & RB_UIF_TRANSFER) != 0u) {
		uint8_t st = R8_USB_INT_ST;

		if ((st & MASK_UIS_TOKEN) != MASK_UIS_TOKEN) {
			switch (st & (MASK_UIS_TOKEN | MASK_UIS_ENDP)) {
			case UIS_TOKEN_IN | 0:
				ep0_in_done();
				break;
			case UIS_TOKEN_OUT | 0:
				ep0_out();
				break;
			case UIS_TOKEN_IN | 1:
				R8_UEP1_CTRL = (uint8_t)(((R8_UEP1_CTRL ^ RB_UEP_T_TOG) &
							  ~MASK_UEP_T_RES) | UEP_T_RES_NAK);
				in_busy = false;
				break;
			case UIS_TOKEN_OUT | 1:
				bulk_out();
				break;
			default:
				break;
			}
		}
		if ((R8_USB_INT_ST & RB_UIS_SETUP_ACT) != 0u) {
			setup();
		}
		R8_USB_INT_FG = RB_UIF_TRANSFER;
	} else if ((flags & RB_UIF_BUS_RST) != 0u) {
		config = 0u;
		addr_due = false;
		coding_due = false;
		dtr = false;
		R8_USB_DEV_AD = 0u;
		R8_UEP0_CTRL = UEP_R_RES_ACK | UEP_T_RES_NAK;
		ep1_reset();
		R8_USB_INT_FG = RB_UIF_BUS_RST;
	} else {
		R8_USB_INT_FG = flags;
	}
}

/* The radio's interrupts may interrupt this one, and overwrite the two
 * registers put back here. */
__attribute__((interrupt)) void USB_IRQHandler(void)
{
	uint32_t epc, status;

	__asm volatile("csrr %0, mepc" : "=r"(epc));
	__asm volatile("csrr %0, mstatus" : "=r"(status));
	__asm volatile("csrsi mstatus, 8" : : : "memory");
	usb_event();
	__asm volatile("csrci mstatus, 8" : : : "memory");
	__asm volatile("csrw mepc, %0" : : "r"(epc));
	__asm volatile("csrw mstatus, %0" : : "r"(status));
}

/* ── Main loop ────────────────────────────────────────────────────────── */

void ch572_usb_stop(void)
{
	PFIC_DisableIRQ(USB_IRQn);
	R16_PIN_ALTERNATE &= (uint16_t)~(RB_UDP_PU_EN | RB_PIN_USB_EN);
	R8_USB_INT_EN = 0u;
	R8_UDEV_CTRL = 0u;
	R8_USB_CTRL = RB_UC_RESET_SIE | RB_UC_CLR_ALL;
	config = 0u;
}

void ch572_usb_start(uint32_t off_ms)
{
	ch572_usb_stop();
	ch572_wait_us(off_ms * 1000u);
	R8_USB_CTRL = 0u;
	R8_UEP4_1_MOD = RB_UEP1_RX_EN | RB_UEP1_TX_EN;
	R8_UEP2_3_MOD = RB_UEP2_TX_EN;
	R16_UEP0_DMA = (uint16_t)(uintptr_t)ep0;
	R16_UEP1_DMA = (uint16_t)(uintptr_t)ep1;
	R16_UEP2_DMA = (uint16_t)(uintptr_t)ep2;
	R8_UEP0_CTRL = UEP_R_RES_ACK | UEP_T_RES_NAK;
	ep1_reset();
	R8_USB_DEV_AD = 0u;
	R8_USB_CTRL = RB_UC_DEV_PU_EN | RB_UC_INT_BUSY | RB_UC_DMA_EN;
	R16_PIN_ALTERNATE |= RB_PIN_USB_EN | RB_UDP_PU_EN;
	R8_USB_INT_FG = 0xFFu;
	R8_UDEV_CTRL = RB_UD_PD_DIS | RB_UD_PORT_EN;
	R8_USB_INT_EN = RB_UIE_BUS_RST | RB_UIE_TRANSFER;
	/* Below the radio's: it waits, and the host retries. */
	PFIC_SetPriority(USB_IRQn, 0x80u);
	PFIC_EnableIRQ(USB_IRQn);
}

void ch572_usb_poll(void)
{
	uint32_t key;
	uint8_t n = 0u;

	if (config == 0u) {
		return;
	}
	if (out_held && rx_room() >= BULK_SIZE) {
		key = __risc_v_disable_irq();
		out_held = false;
		R8_UEP1_CTRL = (uint8_t)((R8_UEP1_CTRL & ~MASK_UEP_R_RES) | UEP_R_RES_ACK);
		__risc_v_enable_irq(key);
	}
	if (in_busy || !dtr || tx_head == tx_tail) {
		return;
	}
	/* Never a full packet: a short one ends the host's read. */
	while (tx_head != tx_tail && n < BULK_SIZE - 1u) {
		ep1[BULK_SIZE + n++] = (uint8_t)tx_ring[tx_tail++ % TX_RING];
	}
	key = __risc_v_disable_irq();
	if (config != 0u) {
		in_busy = true;
		R8_UEP1_T_LEN = n;
		R8_UEP1_CTRL = (uint8_t)((R8_UEP1_CTRL & ~MASK_UEP_T_RES) | UEP_T_RES_ACK);
	}
	__risc_v_enable_irq(key);
}

bool ch572_usb_configured(void)
{
	return config != 0u;
}

bool ch572_usb_touched(void)
{
	return touched;
}

#ifdef BLE_SECURITY
/* Lent to a pairing (port/ble/ble_smp.h): the console is mute meanwhile. */
static bool lent;

void *ch572_usb_lend(bool take)
{
	_Static_assert(sizeof(tx_ring) >= BLE_SMP_POOL, "too small to lend");
	if (take && lent) {
		return NULL;
	}
	lent = take;
	tx_head = tx_tail; /* nothing of a borrower's goes out, nor of ours over it */
	return tx_ring;
}
#endif

void ch572_usb_putc(char c)
{
#ifdef BLE_SECURITY
	if (lent) {
		return;
	}
#endif
	if (tx_head - tx_tail < TX_RING) {
		tx_ring[tx_head++ % TX_RING] = c;
	}
}

int ch572_usb_getc(void)
{
	int c;

	if (rx_head == rx_tail) {
		return -1;
	}
	c = rx_ring[rx_tail % RX_RING];
	rx_tail++;
	return c;
}
