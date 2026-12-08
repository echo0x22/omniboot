// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv_msc.md
 *
 * HCRTOS glue: the USB class driver (probe, deferred scan, disconnect),
 * the nuttx block_operations of /dev/sdX[N] (section 8), the OS hooks of
 * the disk layer and the two init records with the original names
 * "hcdisk_driver" (driver0) and "usb_storage_driver" (driverlate4) --
 * the loader excludes USB from some boot paths by these names.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nuttx/fs/fs.h>
#include <nuttx/fs/partition.h>
#include <kernel/module.h>
#include <kernel/notify.h>
#include <linux/workqueue.h>
#include <hcuapi/sys-blocking-notify.h>
#include "cr_io.h"
#include "cr_musb.h"
#include "msc_disk.h"

_Static_assert(USB_MSC_DEV_NOTIFY_CONNECT == MSC_EV_DEV_CONNECT, "ev");
_Static_assert(USB_MSC_DEV_NOTIFY_DISCONNECT == MSC_EV_DEV_DISCONNECT, "ev");
_Static_assert(USB_MSC_NOTIFY_CONNECT == MSC_EV_CONNECT, "ev");
_Static_assert(USB_MSC_NOTIFY_DISCONNECT == MSC_EV_DISCONNECT, "ev");

#define MSC_MAX_UNITS	4

struct unit_slot {
	struct msc_unit u;
	int used;
	SemaphoreHandle_t mutex;
	StaticSemaphore_t mutex_buf;
};

static struct unit_slot units[MSC_MAX_UNITS];
static struct delayed_work unreg_work[MSC_MAX_DISKS];
static struct msc_disk *unreg_disk[MSC_MAX_DISKS];

/* ---- OS hooks ---- */

void *msc_os_lock_create(void)
{
	int i;

	for (i = 0; i < MSC_MAX_UNITS; i++)
		if (units[i].used && !units[i].u.lock) {
			if (!units[i].mutex)
				units[i].mutex = xSemaphoreCreateMutexStatic(
						&units[i].mutex_buf);
			return units[i].mutex;
		}
	return NULL;
}

void msc_os_lock(void *lock)
{
	if (lock)
		xSemaphoreTake((SemaphoreHandle_t)lock, portMAX_DELAY);
}

void msc_os_unlock(void *lock)
{
	if (lock)
		xSemaphoreGive((SemaphoreHandle_t)lock);
}

void msc_os_notify(uint32_t ev, const char *name)
{
	struct removable_notify_info info;

	memset(&info, 0, sizeof(info));
	strncpy(info.devname, name, sizeof(info.devname) - 1);
	sys_notify_event(ev, &info);
}

/* ---- block operations ---- */

static struct msc_rec *rec_of(struct inode *inode)
{
	return (struct msc_rec *)inode->i_private;
}

static int bop_open(struct inode *inode)
{
	msc_rec_open(rec_of(inode));
	return 0;
}

static int bop_close(struct inode *inode)
{
	msc_rec_close(rec_of(inode));
	return 0;
}

static ssize_t bop_read(struct inode *inode, unsigned char *buffer,
			blkcnt_t start, unsigned int n)
{
	return msc_rec_read(rec_of(inode), buffer, (uint64_t)start, n);
}

static ssize_t bop_write(struct inode *inode, const unsigned char *buffer,
			 blkcnt_t start, unsigned int n)
{
	return msc_rec_write(rec_of(inode), buffer, (uint64_t)start, n);
}

static int bop_geometry(struct inode *inode, struct geometry *g)
{
	struct msc_geo mg;
	int ret;

	if (!g)
		return -EINVAL;
	ret = msc_rec_geometry(rec_of(inode), &mg);
	if (ret)
		return ret;
	g->geo_available = mg.available;
	g->geo_mediachanged = mg.changed;
	g->geo_writeenabled = mg.writeenabled;
	g->geo_nsectors = (blkcnt_t)mg.nsectors;
	g->geo_sectorsize = (blksize_t)mg.sectorsize;
	return 0;
}

static int bop_ioctl(struct inode *inode, int cmd, unsigned long arg)
{
	struct msc_rec *r = rec_of(inode);
	char *name;

	if ((unsigned int)cmd == MSC_IOC_GEOMETRY)
		return bop_geometry(inode, (struct geometry *)arg);
	if ((unsigned int)cmd == MSC_IOC_PORT_INFO) {
		if (arg < 0x80000000ul || arg >= 0x90000000ul)
			return -1;
		name = (char *)arg;	/* struct port_info: char name[32] */
		strncpy(name, r->disk->unit->port_name, 31);
		name[31] = '\0';
		return 0;
	}
	return -ENOTTY;
}

#ifndef CONFIG_DISABLE_PSEUDOFS_OPERATIONS
static int bop_unlink(struct inode *inode)
{
	return 0;
}
#endif

static const struct block_operations msc_bops = {
	.open = bop_open,
	.close = bop_close,
	.read = bop_read,
	.write = bop_write,
	.geometry = bop_geometry,
	.ioctl = bop_ioctl,
#ifndef CONFIG_DISABLE_PSEUDOFS_OPERATIONS
	.unlink = bop_unlink,
#endif
};

int msc_os_register(struct msc_rec *r)
{
	char path[24];

	snprintf(path, sizeof(path), "/dev/%s", r->name);
	return register_blockdriver(path, &msc_bops, 0, r);
}

int msc_os_unregister(struct msc_rec *r)
{
	char path[24];

	snprintf(path, sizeof(path), "/dev/%s", r->name);
	return unregister_blockdriver(path);
}

static void part_found(struct partition_s *part, void *arg)
{
	msc_disk_add_partition(arg, (uint64_t)part->firstblock,
			       (uint64_t)part->nblocks);
}

void msc_os_parse_partitions(struct msc_disk *d)
{
	char path[24];

	snprintf(path, sizeof(path), "/dev/%s", d->name);
	parse_block_partition(path, part_found, d);
}

static void unreg_retry(struct work_struct *w)
{
	int i;

	for (i = 0; i < MSC_MAX_DISKS; i++) {
		if (&unreg_work[i].work != w || !unreg_disk[i])
			continue;
		if (msc_disk_unregister_step(unreg_disk[i]))
			queue_delayed_work_on(1, system_freezable_wq,
					      &unreg_work[i],
					      MSC_UNREG_RETRY_MS);
		else
			unreg_disk[i] = NULL;
	}
}

void msc_os_defer_unregister(struct msc_disk *d)
{
	int i = d->index;

	if (i < 0 || i >= MSC_MAX_DISKS)
		return;
	unreg_disk[i] = d;
	memset(&unreg_work[i], 0, sizeof(unreg_work[i]));
	unreg_work[i].work.func = unreg_retry;
	queue_delayed_work_on(1, system_freezable_wq, &unreg_work[i],
			      MSC_UNREG_RETRY_MS);
}

/* ---- USB class driver ---- */

/* Linux device name: "<bus>-<port>[.<port>...]" */
static int dev_path(const struct cr_usb_dev *d, char *buf, size_t len)
{
	int n;

	if (!d->parent)
		return snprintf(buf, len, "%d-1", d->hc->port + 1);
	n = dev_path(d->parent, buf, len);
	if (n < 0 || (size_t)n >= len)
		return n;
	return n + snprintf(buf + n, len - (size_t)n, ".%u", d->port);
}

static int us_match(const struct cr_usb_dev *dev,
		    const struct cr_usb_intf *intf)
{
	if (cr_msc_match(intf))
		return 0;
	if (intf->cls == USB_CLASS_MASS_STORAGE)
		cr_log("usb-storage: subclass %02x protocol %02x not "
		       "supported\n", intf->subcls, intf->proto);
	return -1;
}

static int us_probe(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
		    void **priv)
{
	char ifname[24], path[16];
	struct unit_slot *s = NULL;
	int i, j, busy;

	for (i = 0; i < MSC_MAX_UNITS && !s; i++) {
		if (units[i].used)
			continue;
		/* a unit whose disks are still registered stays reserved */
		busy = 0;
		for (j = 0; j < 16; j++)
			busy |= units[i].u.lun_disk[j] != NULL;
		if (!busy)
			s = &units[i];
	}
	if (!s)
		return -1;
	dev_path(dev, path, sizeof(path));
	snprintf(ifname, sizeof(ifname), "%s:%u.%u", path, dev->config_value,
		 intf->number);
	s->used = 1;
	s->u.lock = NULL;
	if (msc_unit_init(&s->u, dev, intf, ifname, cr_now_ms())) {
		s->used = 0;
		return -1;
	}
	*priv = &s->u;
	return 0;
}

static void us_poll(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
		    void *priv)
{
	struct msc_unit *u = priv;

	if (msc_unit_scan_due(u, cr_now_ms()))
		msc_unit_scan(u);
}

static void us_disconnect(struct cr_usb_dev *dev, struct cr_usb_intf *intf,
			  void *priv)
{
	struct msc_unit *u = priv;
	int i;

	msc_unit_disconnect(u);
	for (i = 0; i < MSC_MAX_UNITS; i++)
		if (&units[i].u == u)
			units[i].used = 0;
}

static struct cr_usb_class_driver us_driver = {
	.name = "usb-storage",
	.match = us_match,
	.probe = us_probe,
	.disconnect = us_disconnect,
	.poll = us_poll,
};

/* The disk layer needs no registration of its own; the record keeps the
 * original name so the loader's exclusion lists keep working. */
static int hcdisk_init(void)
{
	return 0;
}

static int hcdisk_exit(void)
{
	return 0;
}

static int usb_storage_init(void)
{
	return cr_usb_register_class(&us_driver);
}

static int usb_storage_exit(void)
{
	return 0;
}

module_driver(hcdisk_driver, hcdisk_init, hcdisk_exit, 0)
module_driver_late(usb_storage_driver, usb_storage_init, usb_storage_exit, 4)
