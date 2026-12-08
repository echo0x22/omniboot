/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libusbdrv_msc.md
 *
 * Portable disk layer ("hcdisk", spec sections 5-9): LUN scan, disk probe
 * sequence, naming, block-driver read/write/geometry/ioctl semantics,
 * events and removal.  The OS is reached only through the msc_os_*
 * hooks (RTOS glue in msc_rtos.c, mocks in the host tests).
 */
#ifndef CR_MSC_DISK_H
#define CR_MSC_DISK_H

#include <stdint.h>
#include "cr_msc.h"

/* event values, spec section 3 (checked against the SDK macros) */
#define MSC_EV_DEV_CONNECT	0x40042274u	/* "udisk" */
#define MSC_EV_DEV_DISCONNECT	0x40042275u	/* "udisk" */
#define MSC_EV_CONNECT		0x40202264u	/* "sda1" / "sda" */
#define MSC_EV_DISCONNECT	0x40202265u

#define MSC_IOC_GEOMETRY	0xA00Cu
#define MSC_IOC_PORT_INFO	0x4020A00Fu

#define MSC_MAX_DISKS		8
#define MSC_MAX_RECS		16	/* whole disk + 15 partitions */
#define MSC_SCAN_DELAY_MS	1000
#define MSC_UNREG_RETRY_MS	2000

struct msc_disk;

/* one registered block driver: the whole disk or a partition */
struct msc_rec {
	struct msc_disk *disk;
	uint64_t first;		/* in device sectors */
	uint64_t count;
	char name[16];		/* "sda", "sda1" */
	int opens;
	int registered;
};

struct msc_unit;

struct msc_disk {
	struct cr_msc msc;	/* LUN view of the unit's transport */
	struct msc_unit *unit;
	int used;
	int index;		/* sd name index */
	char name[12];
	int media;
	int changed;
	volatile int gone;
	uint8_t type, removable;
	uint64_t capacity;
	uint32_t log_bs, phys_bs;
	int use16;
	int wp, wce;
	int nrec;
	struct msc_rec rec[MSC_MAX_RECS];	/* rec[0] = whole disk */
};

/* one bound USB mass-storage interface */
struct msc_unit {
	struct cr_msc proto;
	void *lock;		/* serialises whole BOT transactions */
	uint32_t tag;		/* CBW tag counter shared by the LUNs */
	uint32_t probe_ms;
	int scanned;
	volatile int gone;
	char port_name[32];	/* "usb-storage 1-1.3:1.0" */
	struct msc_disk *lun_disk[16];
};

struct msc_geo {
	int available, changed, writeenabled;
	uint64_t nsectors;
	uint32_t sectorsize;
};

/* ---- disk layer (msc_disk.c) ---- */
int msc_unit_init(struct msc_unit *u, struct cr_usb_dev *dev,
		  struct cr_usb_intf *intf, const char *ifname, uint32_t now);
int msc_unit_scan_due(const struct msc_unit *u, uint32_t now);
void msc_unit_scan(struct msc_unit *u);
void msc_unit_disconnect(struct msc_unit *u);
int msc_disk_add_partition(struct msc_disk *d, uint64_t first,
			   uint64_t count);
int msc_disk_unregister_step(struct msc_disk *d);	/* 0: all gone */
int msc_rec_read(struct msc_rec *r, uint8_t *buf, uint64_t start,
		 uint32_t n);
int msc_rec_write(struct msc_rec *r, const uint8_t *buf, uint64_t start,
		  uint32_t n);
int msc_rec_geometry(struct msc_rec *r, struct msc_geo *g);
void msc_rec_open(struct msc_rec *r);
void msc_rec_close(struct msc_rec *r);

/* ---- OS hooks ---- */
void msc_os_lock(void *lock);
void msc_os_unlock(void *lock);
void *msc_os_lock_create(void);
int msc_os_register(struct msc_rec *r);		/* "/dev/<name>" */
int msc_os_unregister(struct msc_rec *r);
void msc_os_notify(uint32_t ev, const char *name);
void msc_os_parse_partitions(struct msc_disk *d);
void msc_os_defer_unregister(struct msc_disk *d);	/* retry later */

#endif /* CR_MSC_DISK_H */
