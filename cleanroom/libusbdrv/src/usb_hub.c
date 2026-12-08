// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv.md
 * (spec pending when written; written from the USB 2.0 specification,
 *  chapter 11 "Hub Specification" -- see SOURCES.md)
 *
 * Hub class driver.  Port state is read with GET_STATUS(port) on every
 * monitor pass instead of through the status-change interrupt endpoint
 * (both are legal per 11.12; polling needs no interrupt pipe).
 *
 * Per port: power on at bind time (11.11 / 11.24.2.13), debounce a new
 * connection for 100 ms (7.1.7.3), reset (11.24.2.13 PORT_RESET), wait
 * for C_PORT_RESET (slow hubs are given up to 1 s), read the speed from
 * the port status (11.24.2.7), 10 ms reset recovery (7.1.7.5), then hand
 * the port to the core for enumeration.  A disconnect or an enable change
 * removes the subtree.
 *
 * Full/low-speed devices behind a high-speed hub are addressed through
 * that hub's transaction translator: the core sets the target's TT hub
 * address and port, and the MUSB core performs the split transactions
 * (single-TT use; a multi-TT hub works with one TT).  A low-speed device
 * behind a full-speed hub on a full-speed root port would need PRE
 * packets, which this driver does not issue; such a device is reported
 * and left alone.
 */
#include <stdlib.h>
#include <string.h>
#include "cr_io.h"
#include "cr_musb.h"

#define HUB_CTRL_TIMEOUT	1000
#define HUB_DEBOUNCE_MS		100
#define HUB_RESET_TIMEOUT_MS	1000
#define HUB_RESET_POLL_MS	10
#define HUB_RESET_RECOVERY_MS	10
#define HUB_ENUM_TRIES		4	/* Linux v4.4 hub_port_init attempts (spec 9) */

/* 11.24.2: hub class requests and port feature selectors */
#define RT_HUB_GET	(USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_DEVICE)
#define RT_PORT_GET	(USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_OTHER)
#define RT_PORT_SET	(USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_OTHER)

#define PORT_ENABLE		1
#define PORT_RESET		4
#define PORT_POWER		8
#define C_PORT_CONNECTION	16
#define C_PORT_ENABLE		17
#define C_PORT_SUSPEND		18
#define C_PORT_OVER_CURRENT	19
#define C_PORT_RESET		20

/* 11.24.2.7.1 wPortStatus, 11.24.2.7.2 wPortChange */
#define PS_CONNECTION		0x0001
#define PS_ENABLE		0x0002
#define PS_OVERCURRENT		0x0008
#define PS_RESET		0x0010
#define PS_LOW_SPEED		0x0200
#define PS_HIGH_SPEED		0x0400
#define PC_CONNECTION		0x0001
#define PC_ENABLE		0x0002
#define PC_SUSPEND		0x0004
#define PC_OVERCURRENT		0x0008
#define PC_RESET		0x0010

struct hub_port {
	uint32_t connect_since;	/* ms timestamp, 0 = not debouncing */
	uint8_t failures;
	uint8_t reported;	/* "not supported" message given */
};

struct cr_hub {
	struct cr_usb_dev *dev;
	uint8_t nports;
	struct hub_port port[CR_USB_MAX_PORTS + 1];
};

static int port_status(struct cr_usb_dev *hub, int p, uint16_t *st,
		       uint16_t *chg)
{
	uint8_t b[4];
	int ret;

	ret = cr_usb_control(hub, RT_PORT_GET, USB_REQ_GET_STATUS, 0,
			     (uint16_t)p, b, 4, HUB_CTRL_TIMEOUT);
	if (ret < 0)
		return ret;
	if (ret < 4)
		return -CR_EIO;
	*st = (uint16_t)(b[0] | b[1] << 8);
	*chg = (uint16_t)(b[2] | b[3] << 8);
	return 0;
}

static int port_feature(struct cr_usb_dev *hub, int set, int feature, int p)
{
	int ret = cr_usb_control(hub, RT_PORT_SET,
				 set ? USB_REQ_SET_FEATURE :
				       USB_REQ_CLEAR_FEATURE,
				 (uint16_t)feature, (uint16_t)p, NULL, 0,
				 HUB_CTRL_TIMEOUT);

	return ret < 0 ? ret : 0;
}

static int hub_match(const struct cr_usb_dev *dev,
		     const struct cr_usb_intf *intf)
{
	return intf->cls == USB_CLASS_HUB ? 0 : -1;
}

static int hub_probe(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
		     void **priv)
{
	uint8_t d[9];
	struct cr_hub *h;
	unsigned int n, p, settle;
	int ret;

	memset(d, 0, sizeof(d));
	/* 11.24.2.10 GetHubDescriptor */
	ret = cr_usb_control(dev, RT_HUB_GET, USB_REQ_GET_DESCRIPTOR,
			     USB_DT_HUB << 8, 0, d, sizeof(d),
			     HUB_CTRL_TIMEOUT);
	if (ret < 7 || d[1] != USB_DT_HUB) {
		cr_log("hub %d: no hub descriptor (%d)\n", dev->addr, ret);
		return -1;
	}
	n = d[2];
	if (n > CR_USB_MAX_PORTS) {
		cr_log("hub %d: %u ports, managing the first %d\n", dev->addr,
		       n, CR_USB_MAX_PORTS);
		n = CR_USB_MAX_PORTS;
	}
	h = calloc(1, sizeof(*h));
	if (!h)
		return -1;
	h->dev = dev;
	h->nports = (uint8_t)n;

	for (p = 1; p <= n; p++)
		if (port_feature(dev, 1, PORT_POWER, (int)p) == -CR_ENODEV) {
			free(h);
			return -1;
		}
	/* bPwrOn2PwrGood is in 2 ms units (11.23.2.1) */
	settle = d[5] * 2u;
	if (settle < 20)
		settle = 20;
	cr_msleep(settle);
	cr_log("hub %d: %u ports\n", dev->addr, n);
	*priv = h;
	return 0;
}

static void hub_remove_child(struct cr_hub *h, int p)
{
	if (h->dev->child[p])
		cr_usb_remove_dev(h->dev->child[p]);
}

/* Reset port p and wait for the hub to finish it.  Returns the speed or
 * a negative error. */
static int hub_port_reset(struct cr_hub *h, int p)
{
	uint16_t st = 0, chg = 0;
	uint32_t start;
	int ret;

	ret = port_feature(h->dev, 1, PORT_RESET, p);
	if (ret)
		return ret;
	start = cr_now_ms();
	for (;;) {
		cr_msleep(HUB_RESET_POLL_MS);
		ret = port_status(h->dev, p, &st, &chg);
		if (ret)
			return ret;
		if ((chg & PC_RESET) || !(st & PS_RESET))
			break;
		if (cr_now_ms() - start >= HUB_RESET_TIMEOUT_MS)
			return -CR_ETIMEDOUT;
	}
	if (chg & PC_RESET)
		port_feature(h->dev, 0, C_PORT_RESET, p);
	if (!(st & PS_CONNECTION))
		return -CR_ENODEV;
	if (!(st & PS_ENABLE))
		return -CR_EIO;
	cr_msleep(HUB_RESET_RECOVERY_MS);
	if (st & PS_HIGH_SPEED)
		return CR_USB_SPEED_HIGH;
	if (st & PS_LOW_SPEED)
		return CR_USB_SPEED_LOW;
	return CR_USB_SPEED_FULL;
}

static void hub_port_connect(struct cr_hub *h, int p)
{
	struct hub_port *hp = &h->port[p];
	int speed;

	speed = hub_port_reset(h, p);
	if (speed < 0) {
		cr_log("hub %d port %d: reset failed (%d)\n", h->dev->addr, p,
		       speed);
		goto failed;
	}
	if (speed == CR_USB_SPEED_LOW &&
	    h->dev->speed == CR_USB_SPEED_FULL) {
		if (!hp->reported)
			cr_log("hub %d port %d: low-speed device behind a "
			       "full-speed hub is not supported\n",
			       h->dev->addr, p);
		hp->reported = 1;
		hp->failures = HUB_ENUM_TRIES;
		port_feature(h->dev, 0, PORT_ENABLE, p);
		return;
	}
	if (cr_usb_enumerate_child(h->dev, (uint8_t)p, (uint8_t)speed)) {
		hp->failures = 0;
		return;
	}
failed:
	hp->failures++;
	hp->connect_since = cr_now_ms();	/* retry after a debounce */
	port_feature(h->dev, 0, PORT_ENABLE, p);
	if (hp->failures >= HUB_ENUM_TRIES)
		cr_log("hub %d port %d: giving up until replugged\n",
		       h->dev->addr, p);
}

static void hub_poll(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
		     void *priv)
{
	struct cr_hub *h = priv;
	uint16_t st, chg;
	int p;

	for (p = 1; p <= h->nports && !dev->gone; p++) {
		struct hub_port *hp = &h->port[p];

		if (port_status(dev, p, &st, &chg))
			return;		/* hub itself is in trouble */
		if (chg & PC_CONNECTION) {
			port_feature(dev, 0, C_PORT_CONNECTION, p);
			hub_remove_child(h, p);	/* replaced or gone */
			hp->connect_since = 0;
			hp->failures = 0;
			hp->reported = 0;
		}
		if (chg & PC_ENABLE) {
			port_feature(dev, 0, C_PORT_ENABLE, p);
			hub_remove_child(h, p);
		}
		if (chg & PC_OVERCURRENT) {
			port_feature(dev, 0, C_PORT_OVER_CURRENT, p);
			cr_log("hub %d port %d: over-current\n", dev->addr, p);
		}
		if (chg & PC_SUSPEND)
			port_feature(dev, 0, C_PORT_SUSPEND, p);
		if (chg & PC_RESET)
			port_feature(dev, 0, C_PORT_RESET, p);

		if (!(st & PS_CONNECTION)) {
			hub_remove_child(h, p);
			hp->connect_since = 0;
			hp->failures = 0;
			continue;
		}
		if (dev->child[p] || hp->failures >= HUB_ENUM_TRIES)
			continue;
		if (!hp->connect_since) {
			hp->connect_since = cr_now_ms() | 1;
			continue;
		}
		if (cr_now_ms() - hp->connect_since < HUB_DEBOUNCE_MS)
			continue;
		hub_port_connect(h, p);
	}
}

static void hub_disconnect(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
			   void *priv)
{
	/* the core has already removed the children */
	free(priv);
}

static struct cr_usb_class_driver hub_driver = {
	.name = "hub",
	.match = hub_match,
	.probe = hub_probe,
	.disconnect = hub_disconnect,
	.poll = hub_poll,
};

int cr_usb_hub_init(void)
{
	return cr_usb_register_class(&hub_driver);
}
