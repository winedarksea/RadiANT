/* SPDX-License-Identifier: Apache-2.0 */
/* ch572_usb.h - one USB serial port (CDC ACM) for the console. */

#ifndef CH572_USB_H_
#define CH572_USB_H_

#include <stdbool.h>
#include <stdint.h>

/* Off the bus, then on it again after `off_ms`, so a host sees a new device. */
void ch572_usb_start(uint32_t off_ms);
/* Off the bus. */
void ch572_usb_stop(void);
/* Move buffered output; main loop. */
void ch572_usb_poll(void);
/* A host has configured the device since the last start. */
bool ch572_usb_configured(void);
/* A host opened the port at 1200 baud and closed it: "go to the loader",
 * as Arduino boards take it. */
bool ch572_usb_touched(void);
void ch572_usb_putc(char c);
int ch572_usb_getc(void);
#ifdef BLE_SECURITY
/* The console's 512 bytes of output, for a while; NULL: they are out. */
void *ch572_usb_lend(bool take);
#endif

#endif /* CH572_USB_H_ */
