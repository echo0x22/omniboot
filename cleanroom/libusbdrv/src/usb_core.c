// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv.md
 * (spec pending when written; enumeration follows USB 2.0 chapter 9,
 *  hub topology chapter 11 -- see SOURCES.md)
 *
 * Device enumeration on the root port or on a hub port, function address
 * allocation, class-driver binding, recursive removal and the periodic
 * walk that lets hub drivers poll their ports.
 */
#include <stdlib.h>
#include <string.h>
#include "cr_io.h"
#include "cr_musb_regs.h"
#include "cr_musb.h"

#define CR_USB_MAX_HC		2
#define CTRL_TIMEOUT_MS		1000
#define CR_USB_MAX_CONFIG	1024

static struct cr_musb *hc_list[CR_USB_MAX_HC];
static struct cr_usb_class_driver *class_list;

int cr_usb_add_hc(struct cr_musb *m)
{
	int i;

	for (i = 0; i < CR_USB_MAX_HC; i++) {
		if (!hc_list[i] || hc_list[i] == m) {
			hc_list[i] = m;
			m->busnum = (uint8_t)(i + 1);
			return 0;
		}
	}
	return -CR_EINVAL;
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

/* ---- function addresses 1..127 per bus ---------------------------- */

static int addr_alloc(struct cr_musb *m)
{
	int a;

	for (a = 1; a < 128; a++) {
		if (!(m->addr_map[a >> 5] & (1u << (a & 31)))) {
			m->addr_map[a >> 5] |= 1u << (a & 31);
			return a;
		}
	}
	return -1;
}

static void addr_free(struct cr_musb *m, int a)
{
	if (a > 0 && a < 128)
		m->addr_map[a >> 5] &= ~(1u << (a & 31));
}

static void dev_target(const struct cr_usb_dev *dev, struct cr_usb_target *t)
{
	t->addr = dev->addr;
	t->speed = dev->speed;
	t->tt_hub = dev->tt_hub;
	t->tt_port = dev->tt_port;
}

int cr_usb_control(struct cr_usb_dev *dev, uint8_t req_type, uint8_t req,
		   uint16_t value, uint16_t index, void *data, uint16_t len,
		   unsigned int timeout_ms)
{
	struct cr_usb_target t;
	uint8_t setup[8];
	int ret;

	if (dev->gone)
		return -CR_ENODEV;
	setup[0] = req_type;
	setup[1] = req;
	setup[2] = (uint8_t)value;
	setup[3] = (uint8_t)(value >> 8);
	setup[4] = (uint8_t)index;
	setup[5] = (uint8_t)(index >> 8);
	setup[6] = (uint8_t)len;
	setup[7] = (uint8_t)(len >> 8);
	dev_target(dev, &t);

	cr_musb_lock(dev->hc);
	ret = cr_musb_control(dev->hc, &t, dev->ep0_mps, setup, data,
			      timeout_ms);
	cr_musb_unlock(dev->hc);
	return ret;
}

int cr_usb_bulk(struct cr_usb_dev *dev, struct cr_usb_ep *ep, void *buf,
		uint32_t len, uint32_t *actual, unsigned int timeout_ms)
{
	struct cr_usb_target t;
	int ret;

	if (actual)
		*actual = 0;
	if (dev->gone)
		return -CR_ENODEV;
	if ((ep->attr & USB_ENDPOINT_XFER_MASK) != USB_ENDPOINT_XFER_BULK)
		return -CR_EINVAL;
	dev_target(dev, &t);
	cr_musb_lock(dev->hc);
	ret = cr_musb_bulk(dev->hc, &t, ep, buf, len, actual, timeout_ms);
	cr_musb_unlock(dev->hc);
	return ret;
}

int cr_usb_clear_halt(struct cr_usb_dev *dev, struct cr_usb_ep *ep)
{
	int ret = cr_usb_control(dev, USB_DIR_OUT | USB_TYPE_STANDARD |
				 USB_RECIP_ENDPOINT, USB_REQ_CLEAR_FEATURE,
				 USB_ENDPOINT_HALT, ep->addr, NULL, 0,
				 CTRL_TIMEOUT_MS);

	/* USB 2.0 9.4.5: ClearFeature(ENDPOINT_HALT) resets the toggle */
	if (ret >= 0)
		ep->toggle = 0;
	return ret < 0 ? ret : 0;
}

static int get_descriptor(struct cr_usb_dev *dev, uint8_t type, uint8_t idx,
			  void *buf, uint16_t len)
{
	return cr_usb_control(dev, USB_DIR_IN | USB_TYPE_STANDARD |
			      USB_RECIP_DEVICE, USB_REQ_GET_DESCRIPTOR,
			      (uint16_t)(type << 8 | idx), 0, buf, len,
			      CTRL_TIMEOUT_MS);
}

/* Fill dev->intf[] from a configuration descriptor (alternate setting 0
 * of each interface only). */
static int parse_config(struct cr_usb_dev *dev, const uint8_t *cfg,
			uint16_t total)
{
	struct cr_usb_intf *cur = NULL;
	uint16_t off = 0;
	uint8_t dlen, dtype;

	dev->n_intf = 0;
	while (off + 2 <= total) {
		dlen = cfg[off];
		dtype = cfg[off + 1];
		if (dlen < 2 || off + dlen > total)
			return -CR_EIO;
		if (dtype == USB_DT_INTERFACE && dlen >= 9) {
			cur = NULL;
			if (cfg[off + 3] == 0 && dev->n_intf < CR_USB_MAX_INTF) {
				cur = &dev->intf[dev->n_intf++];
				memset(cur, 0, sizeof(*cur));
				cur->number = cfg[off + 2];
				cur->alt = cfg[off + 3];
				cur->cls = cfg[off + 5];
				cur->subcls = cfg[off + 6];
				cur->proto = cfg[off + 7];
			}
		} else if (dtype == USB_DT_ENDPOINT && dlen >= 7 && cur &&
			   cur->n_ep < CR_USB_MAX_EP) {
			struct cr_usb_ep *ep = &cur->ep[cur->n_ep++];

			ep->addr = cfg[off + 2];
			ep->attr = cfg[off + 3];
			ep->mps = le16(cfg + off + 4) & 0x7ff;
			ep->interval = cfg[off + 6];
			ep->toggle = 0;
		}
		off += dlen;
	}
	return 0;
}

static void bind_interfaces(struct cr_usb_dev *dev)
{
	struct cr_usb_class_driver *d;
	int i;

	for (i = 0; i < dev->n_intf; i++) {
		if (dev->drv[i])
			continue;
		for (d = class_list; d; d = d->next) {
			void *priv = NULL;

			if (d->match(dev, &dev->intf[i]))
				continue;
			if (d->probe(dev, &dev->intf[i], &priv) == 0) {
				dev->drv[i] = d;
				dev->drv_priv[i] = priv;
				break;
			}
		}
	}
}

static void bind_tree(struct cr_usb_dev *dev)
{
	int p;

	if (!dev || dev->gone)
		return;
	bind_interfaces(dev);
	for (p = 1; p <= CR_USB_MAX_PORTS; p++)
		bind_tree(dev->child[p]);
}

int cr_usb_register_class(struct cr_usb_class_driver *drv)
{
	struct cr_usb_class_driver **pp = &class_list;
	int i;

	while (*pp) {
		if (*pp == drv)
			return -CR_EINVAL;
		pp = &(*pp)->next;
	}
	drv->next = NULL;
	*pp = drv;

	/* bind to devices that were enumerated before the driver came */
	for (i = 0; i < CR_USB_MAX_HC; i++)
		if (hc_list[i])
			bind_tree(hc_list[i]->dev);
	return 0;
}

/*
 * Enumerate the device that answers at address 0 after its port reset:
 * 8-byte device descriptor (learns bMaxPacketSize0), SET_ADDRESS, full
 * device descriptor, configuration 1, SET_CONFIGURATION, then offer every
 * interface to the class drivers.
 */
static struct cr_usb_dev *enumerate(struct cr_musb *m,
				    struct cr_usb_dev *parent, uint8_t port,
				    uint8_t speed)
{
	struct cr_usb_dev *dev, *d, *p;
	uint8_t desc[18], hdr[9], cfg_first[64], *cfg = NULL;
	uint16_t total;
	int ret, addr = -1;

	dev = calloc(1, sizeof(*dev));
	if (!dev)
		return NULL;
	dev->hc = m;
	dev->parent = parent;
	dev->port = port;
	dev->depth = parent ? (uint8_t)(parent->depth + 1) : 0;
	dev->addr = 0;
	dev->speed = speed;
	dev->ep0_mps = speed == CR_USB_SPEED_LOW ? 8 : 64;
	/* a full/low-speed device below a high-speed hub is reached through
	 * the transaction translator of the nearest high-speed hub */
	if (speed != CR_USB_SPEED_HIGH) {
		for (d = dev, p = parent; p; d = p, p = p->parent) {
			if (p->speed == CR_USB_SPEED_HIGH) {
				dev->tt_hub = p->addr;
				dev->tt_port = d->port;
				break;
			}
		}
	}

	/* Linux "new scheme": ask for 64 bytes at address 0; the device
	 * answers with one packet of its own size (at least 8 bytes) */
	ret = get_descriptor(dev, USB_DT_DEVICE, 0, cfg_first, 64);
	if (ret < 8)
		goto fail;
	memcpy(desc, cfg_first, 8);
	if (desc[7] != 8 && desc[7] != 16 && desc[7] != 32 && desc[7] != 64) {
		ret = -CR_EIO;
		goto fail;
	}
	dev->ep0_mps = desc[7];

	addr = addr_alloc(m);
	if (addr < 0) {
		ret = -CR_EINVAL;
		goto fail;
	}
	ret = cr_usb_control(dev, USB_DIR_OUT | USB_TYPE_STANDARD |
			     USB_RECIP_DEVICE, USB_REQ_SET_ADDRESS,
			     (uint16_t)addr, 0, NULL, 0, CTRL_TIMEOUT_MS);
	if (ret < 0)
		goto fail;
	dev->addr = (uint8_t)addr;
	cr_msleep(10);		/* SET_ADDRESS recovery, USB 2.0 9.2.6.3 */

	ret = get_descriptor(dev, USB_DT_DEVICE, 0, desc, 18);
	if (ret < 18 || desc[1] != USB_DT_DEVICE) {
		ret = ret < 0 ? ret : -CR_EIO;
		goto fail;
	}
	dev->desc.bLength = desc[0];
	dev->desc.bDescriptorType = desc[1];
	dev->desc.bcdUSB = le16(desc + 2);
	dev->desc.bDeviceClass = desc[4];
	dev->desc.bDeviceSubClass = desc[5];
	dev->desc.bDeviceProtocol = desc[6];
	dev->desc.bMaxPacketSize0 = desc[7];
	dev->desc.idVendor = le16(desc + 8);
	dev->desc.idProduct = le16(desc + 10);
	dev->desc.bcdDevice = le16(desc + 12);
	dev->desc.iManufacturer = desc[14];
	dev->desc.iProduct = desc[15];
	dev->desc.iSerialNumber = desc[16];
	dev->desc.bNumConfigurations = desc[17];

	ret = get_descriptor(dev, USB_DT_CONFIG, 0, hdr, 9);
	if (ret < 9 || hdr[1] != USB_DT_CONFIG) {
		ret = ret < 0 ? ret : -CR_EIO;
		goto fail;
	}
	total = le16(hdr + 2);
	if (total < 9 || total > CR_USB_MAX_CONFIG) {
		ret = -CR_EIO;
		goto fail;
	}
	cfg = malloc(total);
	if (!cfg) {
		ret = -CR_EINVAL;
		goto fail;
	}
	ret = get_descriptor(dev, USB_DT_CONFIG, 0, cfg, total);
	if (ret < total) {
		ret = ret < 0 ? ret : -CR_EIO;
		goto fail;
	}
	ret = parse_config(dev, cfg, total);
	if (ret)
		goto fail;
	dev->config_value = cfg[5];
	free(cfg);
	cfg = NULL;

	ret = cr_usb_control(dev, USB_DIR_OUT | USB_TYPE_STANDARD |
			     USB_RECIP_DEVICE, USB_REQ_SET_CONFIGURATION,
			     dev->config_value, 0, NULL, 0, CTRL_TIMEOUT_MS);
	if (ret < 0)
		goto fail;

	if (parent)
		parent->child[port] = dev;
	else
		m->dev = dev;
	cr_log("usb%d: %d-%d device %04x:%04x addr %d speed %d%s\n",
	       m->port, dev->depth, port, dev->desc.idVendor,
	       dev->desc.idProduct, dev->addr, dev->speed,
	       dev->tt_hub ? " (via TT)" : "");
	cr_usb_device_event(dev, 1);
	bind_interfaces(dev);
	return dev;

fail:
	cr_log("usb%d: enumeration at depth %d port %d failed (%d)\n",
	       m->port, dev->depth, port, ret);
	free(cfg);
	addr_free(m, addr);
	free(dev);
	return NULL;
}

int cr_usb_enumerate(struct cr_musb *m)
{
	return enumerate(m, NULL, 0, m->speed) ? 0 : -CR_EIO;
}

struct cr_usb_dev *cr_usb_enumerate_child(struct cr_usb_dev *parent,
					  uint8_t port, uint8_t speed)
{
	if (!parent || parent->gone || port < 1 || port > CR_USB_MAX_PORTS ||
	    parent->child[port])
		return NULL;
	if (parent->depth + 1 > CR_USB_MAX_DEPTH) {
		cr_log("usb%d: hub tier limit reached\n", parent->hc->port);
		return NULL;
	}
	return enumerate(parent->hc, parent, port, speed);
}

/* Children first, then the device's own drivers. */
void cr_usb_remove_dev(struct cr_usb_dev *dev)
{
	struct cr_musb *m;
	int i, p;

	if (!dev)
		return;
	m = dev->hc;
	dev->gone = 1;
	for (p = 1; p <= CR_USB_MAX_PORTS; p++)
		if (dev->child[p])
			cr_usb_remove_dev(dev->child[p]);
	for (i = 0; i < dev->n_intf; i++) {
		if (dev->drv[i] && dev->drv[i]->disconnect)
			dev->drv[i]->disconnect(dev, &dev->intf[i],
						dev->drv_priv[i]);
		dev->drv[i] = NULL;
	}
	cr_usb_device_event(dev, 0);
	if (dev->parent)
		dev->parent->child[dev->port] = NULL;
	else if (m->dev == dev)
		m->dev = NULL;
	addr_free(m, dev->addr);
	free(dev);
}

void cr_usb_disconnect(struct cr_musb *m)
{
	cr_usb_remove_dev(m->dev);
	m->dev = NULL;
}

static void service_dev(struct cr_usb_dev *dev)
{
	int i, p;

	for (i = 0; i < dev->n_intf && !dev->gone; i++)
		if (dev->drv[i] && dev->drv[i]->poll)
			dev->drv[i]->poll(dev, &dev->intf[i],
					  dev->drv_priv[i]);
	for (p = 1; p <= CR_USB_MAX_PORTS && !dev->gone; p++)
		if (dev->child[p])
			service_dev(dev->child[p]);
}

void cr_usb_service(struct cr_musb *m)
{
	if (m->dev)
		service_dev(m->dev);
}

/*
 * One port-monitor pass for root port 'm' (the RTOS glue calls it every
 * CR_USB_MONITOR_PERIOD_MS for each host port): handle connect/disconnect
 * and bus events, enumerate a new device, or let the hubs of the tree
 * poll their ports.  It always returns: one task serves both root ports.
 *
 * VBUS error never reaches here (cr_musb_take_events drops it, as HiChip's
 * glue does).  Babble ends the session and loses the FIFO setup in the
 * controller; the tree is removed and the controller set up again (Linux
 * v4.4 musb_recover_from_babble), so the device returns on a later pass.
 */
static void restart_after_babble(struct cr_musb *m)
{
	cr_log("usb%d: babble, restarting the session\n", m->port);
	cr_musb_lock(m);
	cr_musb_hw_init(m);
	cr_musb_unlock(m);
}

void cr_usb_port_service(struct cr_musb *m)
{
	uint8_t ev;
	int attached, tries, ret;

	cr_musb_lock(m);
	ev = cr_musb_take_events(m);
	attached = cr_musb_attached(m);
	cr_musb_unlock(m);

	if (m->dev && ((ev & (MUSB_INTR_DISCONNECT | MUSB_INTR_BABBLE)) ||
		       !attached)) {
		cr_log("usb%d: disconnect\n", m->port);
		cr_usb_disconnect(m);
	}
	if (ev & MUSB_INTR_BABBLE) {
		restart_after_babble(m);
		return;
	}
	if (m->dev) {
		cr_usb_service(m);	/* hub ports in the tree */
		return;
	}
	/* a port given up on is tried again once its device was replugged */
	if (!attached || (ev & (MUSB_INTR_CONNECT | MUSB_INTR_DISCONNECT)))
		m->gave_up = 0;
	if (!attached || m->gave_up)
		return;

	cr_msleep(CR_USB_CONNECT_SETTLE_MS);
	for (tries = 0; tries < CR_USB_ENUM_TRIES; tries++) {
		cr_musb_lock(m);
		ev = cr_musb_take_events(m);
		ret = (ev & MUSB_INTR_BABBLE) ? -CR_EIO : cr_musb_port_reset(m);
		cr_musb_unlock(m);
		if (ev & MUSB_INTR_BABBLE) {
			restart_after_babble(m);
			return;
		}
		if (ret == -CR_ENODEV)
			return;
		if (!ret && !cr_usb_enumerate(m))
			return;
		cr_msleep(200);
	}
	cr_log("usb%d: giving up on the attached device until it is "
	       "replugged\n", m->port);
	m->gave_up = 1;
}
