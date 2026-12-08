/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libusbdrv.md
 * (spec pending when written; see SOURCES.md)
 *
 * Polled MUSB host controller core.  One root port per controller; hubs
 * (usb_hub.c) extend it to a tree of up to 127 devices.  PIO only.  Hardware endpoint 0 does
 * control transfers, hardware endpoint 1 does bulk (TX side for OUT, RX
 * side for IN), each with a 512-byte single-buffered FIFO.
 */
#ifndef CR_MUSB_H
#define CR_MUSB_H

#include <stdint.h>
#include "cr_usb.h"

#define CR_MUSB_BULK_HWEP	1
#define CR_MUSB_EP0_FIFO_BYTES	64
#define CR_MUSB_BULK_FIFO_BYTES	512

/* where a transfer goes: function address, speed, and for a full/low
 * speed device behind a high-speed hub the hub/port of its transaction
 * translator (the controller then issues split transactions) */
struct cr_usb_target {
	uint8_t addr;
	uint8_t speed;
	uint8_t tt_hub;
	uint8_t tt_port;
};

struct cr_musb {
	uintptr_t base;		/* KSEG1 address of the MUSB core */
	int port;		/* 0 or 1 */
	uint8_t speed;		/* CR_USB_SPEED_* after cr_musb_port_reset */
	volatile uint8_t usb_ev; /* latched INTRUSB bits not yet consumed */
	struct cr_usb_dev *dev;	/* enumerated device or NULL */
	void *lock;		/* OS mutex (target glue), may be NULL */
	unsigned int poll_spins; /* busy polls before sleeping (tests: 0) */
	uint32_t addr_map[4];	/* function addresses in use on this bus */
	uint8_t busnum;		/* 1.. in registration order (Linux bus number) */
	uint8_t gave_up;	/* attached device failed every attempt */
};

/* musb_host.c */
void cr_musb_hw_init(struct cr_musb *m);
int cr_musb_attached(struct cr_musb *m);
uint8_t cr_musb_take_events(struct cr_musb *m);
int cr_musb_port_reset(struct cr_musb *m);
int cr_musb_control(struct cr_musb *m, const struct cr_usb_target *t,
		    uint16_t mps0, const uint8_t setup[8], void *data,
		    unsigned int timeout_ms);
int cr_musb_bulk(struct cr_musb *m, const struct cr_usb_target *t,
		 struct cr_usb_ep *ep, void *buf, uint32_t len,
		 uint32_t *actual, unsigned int timeout_ms);

/* usb_core.c */
#define CR_USB_MONITOR_PERIOD_MS	100
#define CR_USB_CONNECT_SETTLE_MS	100	/* USB 2.0 7.1.7.3 */
#define CR_USB_ENUM_TRIES		4	/* v4.4 hub_port_init, spec 9 */
int cr_usb_add_hc(struct cr_musb *m);
int cr_usb_enumerate(struct cr_musb *m);
void cr_usb_disconnect(struct cr_musb *m);
void cr_usb_service(struct cr_musb *m);	/* poll hubs in the tree */
void cr_usb_port_service(struct cr_musb *m);	/* one monitor pass */

/* OS hooks: target glue (hcd_rtos.c) or the host test harness */
void cr_musb_lock(struct cr_musb *m);
void cr_musb_unlock(struct cr_musb *m);
void cr_usb_device_event(struct cr_usb_dev *dev, int connected);

#endif /* CR_MUSB_H */
