// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv.md
 * (spec pending when written; platform bring-up follows HiChip's own GPL
 *  Linux glue drivers/usb/musb/hc16xx.c, GPL-2.0, Copyright (c) 2021
 *  Hichip Technology -- see SOURCES.md)
 *
 * HCRTOS glue for the polled MUSB host: device-tree lookup, controller
 * reset and PHY power-up, a port-monitor task that enumerates and removes
 * devices and polls the hubs of the tree, the per-controller lock and the public hcusb.h mode API
 * (host mode only).
 */
#include <stdio.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <kernel/module.h>
#include <nuttx/fs/fs.h>
#include <errno.h>
#include <kernel/notify.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/drivers/hcusb.h>
#include <kernel/drivers/hc_clk_gate.h>
#include <hcuapi/sys-blocking-notify.h>
#include "cr_io.h"
#include "cr_musb_regs.h"
#include "cr_musb.h"

#define HCUSB_MONITOR_PERIOD_MS	100
#define HCUSB_TASK_STACK	8192
#define HCUSB_TASK_PRIO		(configMAX_PRIORITIES / 2)

/* System controller (hc16xx.c) */
#define HC_SCTRL_CLKRST		0xB8800064
#define HC_SCTRL_DEVRST0	0xB8800080
#define HC_SCTRL_DEVRST1	0xB8800084
#define HC_SCTRL_MISC		0xB880007C
#define HC_USB0_CLKRST_BIT	0x01000000
#define HC_USB1_CLKRST_BIT	0x02000000
#define HC_USB0_DEVRST_BIT	0x10000000
#define HC_USB1_DEVRST_BIT	0x20000000
/* PHY disconnect-threshold bytes, bits 7:4 (0xd = 675 mV) */
#define HC_USB0_PHY_DISC	0xB8845004
#define HC_USB1_PHY_DISC	0xB8845104

struct hcusb_port {
	struct cr_musb musb;
	int present;
	int host;
	SemaphoreHandle_t mutex;
	StaticSemaphore_t mutex_buf;
};

static struct hcusb_port ports[USB_PORT_MAX];
static TaskHandle_t monitor_task;

/* libusbdrv spec section 2: both entries carry usb_port 0 */
struct hcusb_info hcusb_controller[] = {
	{ 0, "musb-hdrc.0.auto" },
	{ 0, "musb-hdrc.1.auto" },
	{ 0, NULL }
};

_Static_assert(USB0_CLK == 50 && USB1_CLK == 51, "USB clock gate ids");

static bool gadget_disc_detect_off[USB_PORT_MAX];

void cr_musb_lock(struct cr_musb *m)
{
	if (m->lock)
		xSemaphoreTake((SemaphoreHandle_t)m->lock, portMAX_DELAY);
}

void cr_musb_unlock(struct cr_musb *m)
{
	if (m->lock)
		xSemaphoreGive((SemaphoreHandle_t)m->lock);
}

/*
 * libusbdrv spec 9 (HiChip devio addition): every device gets the nodes
 * /dev/bus/usb/BBB/DDD (usbfs, device as private data) and
 * /dev/bus/usb/vVVVVpPPPP ("vendor" operations, no private data), mode
 * 0666, plus the system event 0x40202268 / 0x40202269 with the vVVVVpPPPP
 * record and a console line.  The usbfs ioctl set and the vendor node
 * operations are not specified: opening either node fails loudly.
 */
static int usbfs_open(struct file *filep)
{
	printf("usbfs: not implemented in the clean-room libusbdrv\n");
	return -ENOSYS;
}

static int usbfs_close(struct file *filep)
{
	return 0;
}

static const struct file_operations usbfs_fops = {
	.open = usbfs_open,
	.close = usbfs_close,
};

static const struct file_operations usbvendor_fops = {
	.open = usbfs_open,
	.close = usbfs_close,
};

void cr_usb_device_event(struct cr_usb_dev *dev, int connected)
{
	struct removable_notify_info info;
	char node[40], vnode[48];

	memset(&info, 0, sizeof(info));
	snprintf(info.devname, sizeof(info.devname), "v%04Xp%04X",
		 dev->desc.idVendor, dev->desc.idProduct);
	snprintf(node, sizeof(node), "/dev/bus/usb/%3.3u/%3.3u",
		 (unsigned int)dev->hc->busnum, (unsigned int)dev->addr);
	snprintf(vnode, sizeof(vnode), "/dev/bus/usb/%s", info.devname);
	if (connected) {
		register_driver(node, &usbfs_fops, 0666, dev);
		register_driver(vnode, &usbvendor_fops, 0666, NULL);
		printf("--> usb notify connect %s\n", info.devname);
		sys_notify_event(USB_DEV_NOTIFY_CONNECT, &info);
	} else {
		unregister_driver(node);
		unregister_driver(vnode);
		printf("--> usb notify disconnect %s\n", info.devname);
		sys_notify_event(USB_DEV_NOTIFY_DISCONNECT, &info);
	}
}

static void rmw32(uintptr_t a, uint32_t clr, uint32_t set)
{
	cr_wr32(a, (cr_rd32(a) & ~clr) | set);
}

/* Weak and empty as in the original; the SDK provides its own only with
 * CONFIG_USB_PHY_SETTING (not set in the loader build). */
__attribute__((weak)) void hcusb_phy_setting(uint8_t usb_port)
{
	(void)usb_port;
}

__attribute__((weak)) void hcusb_gadget_detect_handler(uint8_t mode)
{
	(void)mode;
}

void hcusb_disable_gadget_disconnect_detect(uint8_t usb_port, bool disable)
{
	if (usb_port < USB_PORT_MAX)
		gadget_disc_detect_off[usb_port] = disable;
}

/* PHY power on, host role bits 0x8C (libusbdrv spec 5.3) */
static void phy_power_on(uintptr_t base)
{
	uintptr_t utmi = base + HC_USB_UTMI;

	rmw32(utmi, 0x91, 0x01 | 0x8C);
	cr_udelay(900);
	rmw32(utmi, 0x01, 0);
}

static void hcusb_platform_reset(struct hcusb_port *p)
{
	uintptr_t base = p->musb.base;
	int port = p->musb.port;
	uint8_t v;

	hc_clk_enable(port ? USB1_CLK : USB0_CLK);
	phy_power_on(base);			/* init hook step 7 */

	rmw32(HC_SCTRL_CLKRST, port ? HC_USB1_CLKRST_BIT : HC_USB0_CLKRST_BIT,
	      0);
	cr_udelay(900);
	rmw32(port ? HC_SCTRL_DEVRST1 : HC_SCTRL_DEVRST0, 0,
	      port ? HC_USB1_DEVRST_BIT : HC_USB0_DEVRST_BIT);
	cr_udelay(900);
	rmw32(port ? HC_SCTRL_DEVRST1 : HC_SCTRL_DEVRST0,
	      port ? HC_USB1_DEVRST_BIT : HC_USB0_DEVRST_BIT, 0);

	v = cr_rd8(port ? HC_USB1_PHY_DISC : HC_USB0_PHY_DISC);
	cr_wr8(port ? HC_USB1_PHY_DISC : HC_USB0_PHY_DISC,
	       (uint8_t)((v & 0x0f) | 0xd0));
	/* byte read and written back unchanged, as the original does */
	cr_wr8(HC_SCTRL_MISC, cr_rd8(HC_SCTRL_MISC));
	hcusb_phy_setting((uint8_t)port);
	phy_power_on(base);

	cr_wr8(base + MUSB_POWER,
	       cr_rd8(base + MUSB_POWER) & ~MUSB_POWER_SOFTCONN);
	cr_udelay(900);
	cr_wr8(base + MUSB_POWER,
	       cr_rd8(base + MUSB_POWER) | MUSB_POWER_SOFTCONN);
	cr_udelay(900);

	/* host role, OTG disabled (hc16xx.c __hcmusb_16xx_set_mode) */
	cr_wr8(base + HC_USB_UTMI, 0x80);
	cr_udelay(1);
	v = cr_rd8(base + HC_USB_UTMI);
	v = (uint8_t)((v | 0x80 | 0x0c) & ~0x10);
	cr_wr8(base + HC_USB_UTMI, v);

	cr_wr8(base + MUSB_DEVCTL,
	       cr_rd8(base + MUSB_DEVCTL) & ~MUSB_DEVCTL_SESSION);
	cr_udelay(1000);
	cr_wr8(base + MUSB_DEVCTL,
	       cr_rd8(base + MUSB_DEVCTL) | MUSB_DEVCTL_SESSION);
	cr_wr8(base + MUSB_POWER,
	       cr_rd8(base + MUSB_POWER) | MUSB_POWER_SOFTCONN);
	cr_udelay(1000);
}

static uint32_t be32(const void *p)
{
	const uint8_t *b = p;

	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 |
	       (uint32_t)b[2] << 8 | b[3];
}

/* /hcrtos/usbN: reg = <base size>, dr_mode, status */
static int hcusb_probe_dt(struct hcusb_port *p, int port)
{
	char path[24];
	const char *s;
	const void *reg;
	int np, len;

	snprintf(path, sizeof(path), "/hcrtos/usb%d", port);
	np = fdt_get_node_offset_by_path(path);
	if (np < 0)
		return -1;
	s = fdt_get_property_data_by_name(np, "status", &len);
	if (s && len > 0 && strncmp(s, "okay", (size_t)len) &&
	    strncmp(s, "ok", (size_t)len))
		return -1;
	reg = fdt_get_property_data_by_name(np, "reg", &len);
	if (!reg || len < 4)
		return -1;
	s = fdt_get_property_data_by_name(np, "dr_mode", &len);
	p->host = !s || len <= 0 || !strncmp(s, "host", (size_t)len) ||
		  !strncmp(s, "otg", (size_t)len);
	p->musb.base = 0xA0000000u | (be32(reg) & 0x1FFFFFFFu);
	p->musb.port = port;
	return 0;
}

/* One root port per pass; the routine is portable (usb_core.c) so the
 * host tests run the same code. */
static void hcusb_monitor(void *arg)
{
	int i;

	(void)arg;
	for (;;) {
		for (i = 0; i < USB_PORT_MAX; i++)
			if (ports[i].present && ports[i].host)
				cr_usb_port_service(&ports[i].musb);
		vTaskDelay(pdMS_TO_TICKS(HCUSB_MONITOR_PERIOD_MS));
	}
}

/* "usb" (system0): USB core and hub driver */
static int usb_init(void)
{
	return cr_usb_hub_init();
}

/* "usb_core" (driverlate0): probe /hcrtos/usb0 and /hcrtos/usb1 */
static int hcusb_host_init(void)
{
	struct hcusb_port *p;
	int i, any = 0;

	for (i = 0; i < USB_PORT_MAX; i++) {
		p = &ports[i];
		memset(p, 0, sizeof(*p));
		if (hcusb_probe_dt(p, i))
			continue;
		p->present = 1;
		if (!p->host) {
			cr_log("usb%d: dr_mode is not host; device mode is "
			       "not implemented, port left alone\n", i);
			continue;
		}
		hc_clk_enable(i ? USB1_CLK : USB0_CLK);
		if (!cr_rd32(p->musb.base + MUSB_HWVERS)) {
			/* spec 4.3 step 5: no controller behind the node */
			p->present = 0;
			continue;
		}
		p->mutex = xSemaphoreCreateMutexStatic(&p->mutex_buf);
		p->musb.lock = p->mutex;
		p->musb.poll_spins = 200;
		hcusb_platform_reset(p);
		cr_musb_hw_init(&p->musb);
		cr_usb_add_hc(&p->musb);
		any = 1;
	}
	if (any && !monitor_task &&
	    xTaskCreate(hcusb_monitor, "hcusb_mon",
			HCUSB_TASK_STACK / sizeof(StackType_t), NULL,
			HCUSB_TASK_PRIO, &monitor_task) != pdPASS)
		return -1;
	return 0;
}

/*
 * Init records named and placed as the original's (libusbdrv spec 2); the
 * loader's fast-boot path excludes these names from module_init2("all").
 * "musb_driver" and "hc16xx_driver" register Linux platform drivers in
 * the original; this implementation has no platform-driver layer, so
 * they only mark the init order.  The three mutex records (core0) are not
 * needed.
 */
static int nop_init(void)
{
	return 0;
}

module_system(usb, usb_init, NULL, 0)
module_driver(musb_driver, nop_init, NULL, 0)
module_driver(hc16xx_driver, nop_init, NULL, 0)
module_driver_late(usb_core, hcusb_host_init, NULL, 0)

/* ---- hcusb.h mode API: host only ----------------------------------- */

int hcusb_set_mode(uint8_t usb_port, enum musb_mode mode)
{
	if (usb_port >= USB_PORT_MAX)
		return -1;
	if (mode == MUSB_OTG)
		cr_log("not support OTG mode now !!!\n");
	if (mode != MUSB_HOST && mode != MUSB_PERIPHERAL)
		return -22;
	if (!ports[usb_port].present)
		return 0;		/* original: no ops -> 0 */
	if (mode == MUSB_HOST && ports[usb_port].host)
		return 0;
	cr_log("usb%u: peripheral mode not implemented (host only)\n",
	       usb_port);
	return -1;
}

enum musb_mode hcusb_get_mode(uint8_t usb_port)
{
	if (usb_port >= USB_PORT_MAX || !ports[usb_port].present)
		return MUSB_UNDEFINED;
	return ports[usb_port].host ? MUSB_HOST : MUSB_UNDEFINED;
}
