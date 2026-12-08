/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation (interface between the clean-room libusbdrv
 * and libusbdrv_msc)
 *
 * This is the project's own minimal USB host API.  It is NOT the vendor
 * interface between the HiChip archives; the two clean-room USB archives
 * therefore have to be used together (see STATUS.md).
 *
 * Definitions of USB requests and descriptors follow the USB 2.0
 * specification, chapter 9.
 */
#ifndef CR_USB_H
#define CR_USB_H

#include <stdint.h>
#include <stddef.h>

/* errors (negative return values) */
#define CR_EIO		5	/* transaction error / babble */
#define CR_ENODEV	19	/* device gone */
#define CR_EINVAL	22
#define CR_EPIPE	32	/* endpoint stalled */
#define CR_EOVERFLOW	75	/* device sent more than requested */
#define CR_ETIMEDOUT	110

/* speeds */
#define CR_USB_SPEED_LOW	1
#define CR_USB_SPEED_FULL	2
#define CR_USB_SPEED_HIGH	3

/* chapter 9 */
#define USB_DIR_OUT			0x00
#define USB_DIR_IN			0x80
#define USB_TYPE_STANDARD		0x00
#define USB_TYPE_CLASS			0x20
#define USB_RECIP_DEVICE		0x00
#define USB_RECIP_INTERFACE		0x01
#define USB_RECIP_ENDPOINT		0x02
#define USB_RECIP_OTHER			0x03	/* hub port */

#define USB_REQ_GET_STATUS		0x00
#define USB_REQ_CLEAR_FEATURE		0x01
#define USB_REQ_SET_FEATURE		0x03
#define USB_REQ_SET_ADDRESS		0x05
#define USB_REQ_GET_DESCRIPTOR		0x06
#define USB_REQ_SET_CONFIGURATION	0x09

#define USB_DT_DEVICE			0x01
#define USB_DT_CONFIG			0x02
#define USB_DT_INTERFACE		0x04
#define USB_DT_ENDPOINT			0x05
#define USB_DT_HUB			0x29

#define USB_ENDPOINT_HALT		0x00
#define USB_ENDPOINT_XFER_MASK		0x03
#define USB_ENDPOINT_XFER_BULK		0x02
#define USB_ENDPOINT_XFER_INT		0x03

#define USB_CLASS_MASS_STORAGE		0x08
#define USB_CLASS_HUB			0x09

#define CR_USB_MAX_EP		8	/* endpoints per interface we keep */
#define CR_USB_MAX_INTF		8
#define CR_USB_MAX_PORTS	15	/* downstream ports per hub we manage */
#define CR_USB_MAX_DEPTH	5	/* hub tiers below the root port */

struct cr_usb_ep {
	uint8_t addr;		/* bEndpointAddress (bit 7 = IN) */
	uint8_t attr;		/* bmAttributes */
	uint16_t mps;		/* wMaxPacketSize & 0x7ff */
	uint8_t interval;
	uint8_t toggle;		/* next DATA0/1 for this endpoint */
};

struct cr_usb_intf {
	uint8_t number;
	uint8_t alt;
	uint8_t cls;
	uint8_t subcls;
	uint8_t proto;
	uint8_t n_ep;
	struct cr_usb_ep ep[CR_USB_MAX_EP];
};

struct cr_usb_dev_desc {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bcdUSB;
	uint8_t bDeviceClass;
	uint8_t bDeviceSubClass;
	uint8_t bDeviceProtocol;
	uint8_t bMaxPacketSize0;
	uint16_t idVendor;
	uint16_t idProduct;
	uint16_t bcdDevice;
	uint8_t iManufacturer;
	uint8_t iProduct;
	uint8_t iSerialNumber;
	uint8_t bNumConfigurations;
};

struct cr_musb;
struct cr_usb_class_driver;

struct cr_usb_dev {
	struct cr_musb *hc;	/* root port the device hangs off */
	struct cr_usb_dev *parent;	/* hub, NULL on the root port */
	uint8_t port;		/* port on the parent hub (1-based), 0 = root */
	uint8_t depth;		/* 0 on the root port */
	uint8_t tt_hub;		/* address of the high-speed hub whose TT
				 * serves this full/low-speed device, or 0 */
	uint8_t tt_port;	/* port on that hub */
	struct cr_usb_dev *child[CR_USB_MAX_PORTS + 1];	/* by port number */
	uint8_t addr;
	uint8_t speed;
	uint16_t ep0_mps;
	volatile int gone;	/* set on disconnect; I/O then fails ENODEV */
	struct cr_usb_dev_desc desc;
	uint8_t config_value;
	uint8_t n_intf;
	struct cr_usb_intf intf[CR_USB_MAX_INTF];
	/* one bound class driver per interface */
	const struct cr_usb_class_driver *drv[CR_USB_MAX_INTF];
	void *drv_priv[CR_USB_MAX_INTF];
};

struct cr_usb_class_driver {
	const char *name;
	/* return 0 when the interface is handled by this driver */
	int (*match)(const struct cr_usb_dev *dev,
		     const struct cr_usb_intf *intf);
	/* bind; returns 0 and may set *priv */
	int (*probe)(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
		     void **priv);
	/* device left or driver unbinding; dev->gone tells which */
	void (*disconnect)(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
			   void *priv);
	/* optional: called periodically by the port monitor (hubs) */
	void (*poll)(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
		     void *priv);
	struct cr_usb_class_driver *next;
};

/* ---- provided by libusbdrv ------------------------------------------ */

int cr_usb_register_class(struct cr_usb_class_driver *drv);

/*
 * Control transfer on endpoint 0.  Returns the number of data bytes
 * transferred (>= 0) or a negative CR_E* error.
 */
int cr_usb_control(struct cr_usb_dev *dev, uint8_t req_type, uint8_t req,
		   uint16_t value, uint16_t index, void *data, uint16_t len,
		   unsigned int timeout_ms);

/*
 * Bulk transfer on 'ep' (direction from ep->addr).  Updates ep->toggle.
 * *actual receives the byte count moved, also on error.  Returns 0 or a
 * negative CR_E* error.  An IN transfer ends early on a short packet.
 */
int cr_usb_bulk(struct cr_usb_dev *dev, struct cr_usb_ep *ep, void *buf,
		uint32_t len, uint32_t *actual, unsigned int timeout_ms);

/* CLEAR_FEATURE(ENDPOINT_HALT) and reset the host-side toggle. */
int cr_usb_clear_halt(struct cr_usb_dev *dev, struct cr_usb_ep *ep);

/*
 * Enumerate the device behind port 'port' of hub 'parent' (port already
 * reset and enabled, speed from the port status).  Returns the new device
 * (bound to class drivers) or NULL.  Removal: cr_usb_remove_dev().
 */
struct cr_usb_dev *cr_usb_enumerate_child(struct cr_usb_dev *parent,
					  uint8_t port, uint8_t speed);
void cr_usb_remove_dev(struct cr_usb_dev *dev);

/* hub class driver (usb_hub.c), registered by the platform glue */
int cr_usb_hub_init(void);

#endif /* CR_USB_H */
