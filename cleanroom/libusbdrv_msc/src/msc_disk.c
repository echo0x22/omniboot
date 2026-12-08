// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv_msc.md
 *
 * Disk layer: scan (5, 6.5), disk probe (7), block-driver semantics (8),
 * removal (9) and the events of section 3.
 *
 * Kept quirks of the original (spec "[quirk]", callers may rely on them):
 * one TEST UNIT READY only; geometry always reports "write enabled";
 * an I/O failure returns 0 sectors (not a negative value); requests are
 * segmented as specified (read limit halving, two attempts per read
 * segment); the last-sector rule shortens commands near the end of the
 * disk and reports the full count.  As in the original (underflow check,
 * spec 6.3 / 8.3), a block command whose data phase ends short fails the
 * attempt even with a GOOD status.
 * Fixed defects (spec "may fix"): internal commands report their real
 * status, so a failing INQUIRY drops the LUN and a failing READ CAPACITY
 * registers no disk; block numbers are in device sectors (not 512-byte
 * units) for media with larger sectors; the last-sector workaround of the
 * transport (6.3) is not implemented.
 */
#include <stdio.h>
#include <string.h>
#include "cr_io.h"
#include "msc_disk.h"

#define T_INQUIRY	20500
#define T_INTERNAL	30000
#define T_BLOCK_IO	5000

static struct msc_disk disks[MSC_MAX_DISKS];

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static int no_medium(const struct cr_msc *s)
{
	return (s->sense_key == SENSE_NOT_READY ||
		s->sense_key == SENSE_UNIT_ATTENTION) && s->asc == 0x3A;
}

static int cmd_res(struct msc_disk *d, const uint8_t *cdb, uint8_t len,
		   void *buf, uint32_t n, int in, unsigned int timeout,
		   uint32_t *residue)
{
	int ret;

	msc_os_lock(d->unit->lock);
	ret = d->gone ? -CR_ENODEV :
	      cr_msc_command(&d->msc, cdb, len, buf, n, in, residue,
			     timeout);
	msc_os_unlock(d->unit->lock);
	return ret;
}

static int cmd(struct msc_disk *d, const uint8_t *cdb, uint8_t len,
	       void *buf, uint32_t n, int in, unsigned int timeout)
{
	uint32_t residue;

	return cmd_res(d, cdb, len, buf, n, in, timeout, &residue);
}

/* ---- unit (USB interface) ---------------------------------------- */

int msc_unit_init(struct msc_unit *u, struct cr_usb_dev *dev,
		  struct cr_usb_intf *intf, const char *ifname, uint32_t now)
{
	int ret;

	memset(u, 0, sizeof(*u));
	ret = cr_msc_bind(&u->proto, dev, intf);
	if (ret)
		return ret;
	u->tag = 1;
	u->proto.shared_tag = &u->tag;
	u->lock = msc_os_lock_create();
	u->probe_ms = now;
	snprintf(u->port_name, sizeof(u->port_name), "usb-storage %s",
		 ifname);
	msc_os_notify(MSC_EV_DEV_CONNECT, "udisk");
	return 0;
}

int msc_unit_scan_due(const struct msc_unit *u, uint32_t now)
{
	return !u->scanned && !u->gone &&
	       now - u->probe_ms >= MSC_SCAN_DELAY_MS;
}

static struct msc_disk *disk_alloc(void)
{
	int i;

	for (i = 0; i < MSC_MAX_DISKS; i++) {
		if (!disks[i].used) {
			memset(&disks[i], 0, sizeof(disks[i]));
			disks[i].used = 1;
			disks[i].index = i;
			return &disks[i];
		}
	}
	return NULL;
}

/* Linux sd_format_disk_name: sda..sdz, sdaa.. */
static void disk_name(int index, char *buf, size_t len)
{
	char tmp[8];
	int n = 0, i;

	do {
		tmp[n++] = (char)('a' + index % 26);
		index = index / 26 - 1;
	} while (index >= 0 && n < (int)sizeof(tmp));
	i = snprintf(buf, len, "sd");
	while (n > 0 && i + 1 < (int)len)
		buf[i++] = tmp[--n];
	buf[i] = '\0';
}

static void sanitize(char *dst, const uint8_t *src, int n)
{
	int i, nul = 0;

	for (i = 0; i < n; i++) {
		if (!src[i])
			nul = 1;
		dst[i] = (nul || src[i] < 0x20 || src[i] > 0x7E) ? ' '
							      : (char)src[i];
	}
	dst[n] = '\0';
}

static int inquiry(struct msc_disk *d)
{
	static const uint8_t cdb[6] = { 0x12, 0, 0, 0, 36, 0 };
	uint8_t b[36];
	int i, ret = -CR_EIO;

	for (i = 0; i < 3; i++) {
		memset(b, 0, sizeof(b));
		ret = cmd(d, cdb, 6, b, 36, 1, T_INQUIRY);
		if (ret == MSC_XFER_GOOD)
			break;
		if (ret == MSC_XFER_FAILED &&
		    d->msc.sense_key == SENSE_UNIT_ATTENTION &&
		    (d->msc.asc == 0x28 || d->msc.asc == 0x29) &&
		    d->msc.ascq == 0)
			continue;
		return ret < 0 ? ret : -CR_EIO;
	}
	if (ret != MSC_XFER_GOOD)
		return -CR_EIO;
	sanitize(d->msc.vendor, b + 8, 8);
	sanitize(d->msc.product, b + 16, 16);
	d->type = b[0] & 0x1F;
	d->removable = b[1] >> 7;
	return 0;
}

static int read_capacity(struct msc_disk *d)
{
	uint8_t cdb[16], b[32];
	uint32_t ss10 = 0;
	int tries, ua = 0, ret = -CR_EIO;

	memset(cdb, 0, sizeof(cdb));
	cdb[0] = SCSI_READ_CAPACITY10;
	for (tries = 0; tries < 3 + ua; tries++) {
		memset(b, 0, 8);
		ret = cmd(d, cdb, 10, b, 8, 1, T_INTERNAL);
		if (ret == MSC_XFER_GOOD || ret < 0)
			break;
		if (no_medium(&d->msc))
			return -CR_ENODEV;
		if (d->msc.sense_key == SENSE_UNIT_ATTENTION &&
		    d->msc.asc == 0x29 && d->msc.ascq == 0 && ua < 10)
			ua++;
	}
	if (ret != MSC_XFER_GOOD)
		return ret < 0 ? ret : -CR_EIO;
	ss10 = be32(b + 4);
	d->capacity = (uint64_t)be32(b) + 1;
	d->phys_bs = ss10;
	if (d->capacity == 0x100000000ull) {
		memset(cdb, 0, sizeof(cdb));
		cdb[0] = SCSI_SERVICE_ACTION_IN16;
		cdb[1] = SCSI_SAI_READ_CAPACITY16;
		put_be32(cdb + 10, 32);
		memset(b, 0, sizeof(b));
		for (tries = 0; tries < 3; tries++) {
			ret = cmd(d, cdb, 16, b, 32, 1, T_INTERNAL);
			if (ret == MSC_XFER_GOOD || ret < 0)
				break;
			if (d->msc.sense_key == 5 &&
			    (d->msc.asc == 0x20 || d->msc.asc == 0x24))
				break;	/* not supported */
		}
		if (ret == MSC_XFER_GOOD) {
			d->phys_bs = be32(b + 8);
			d->capacity = ((uint64_t)be32(b) << 32 | be32(b + 4)) +
				      1;
			d->phys_bs <<= b[13] & 0x0F;
			ss10 = be32(b + 8);
		}
	}
	if (!ss10)
		ss10 = 512;
	if (ss10 != 512 && ss10 != 1024 && ss10 != 2048 && ss10 != 4096) {
		d->capacity = 0;
		ss10 = 512;
	}
	if (!d->phys_bs)
		d->phys_bs = ss10;
	d->log_bs = ss10;
	d->use16 = d->capacity > 0xFFFFFFFFull;
	return 0;
}

/* MODE SENSE(6) as used by Linux v4.4 sd for SCSI-subclass devices */
static int mode_sense(struct msc_disk *d, uint8_t page, uint8_t len,
		      uint8_t *b)
{
	uint8_t cdb[6] = { SCSI_MODE_SENSE6, 0, page, 0, len, 0 };

	memset(b, 0, len);
	return cmd(d, cdb, 6, b, len, 1, T_INTERNAL);
}

static void write_protect_and_cache(struct msc_disk *d)
{
	static uint8_t b[255];
	unsigned int off, plen;

	d->wp = 0;
	if (mode_sense(d, 0x3F, 192, b) == MSC_XFER_GOOD ||
	    mode_sense(d, 0x00, 4, b) == MSC_XFER_GOOD ||
	    mode_sense(d, 0x00, 255, b) == MSC_XFER_GOOD)
		d->wp = (b[2] & 0x80) ? 1 : 0;

	d->wce = 0;
	if (mode_sense(d, 0x3F, 192, b) == MSC_XFER_GOOD) {
		/* pages follow the header and block descriptors */
		for (off = 4u + b[3]; off + 2 < 192 && off < b[0] + 1u;
		     off += plen + 2) {
			plen = b[off + 1];
			if ((b[off] & 0x3F) == 8) {
				d->wce = (b[off + 2] >> 2) & 1;
				break;
			}
			if ((b[off] & 0x3F) == 6) {
				d->wce = !(b[off + 2] & 1);
				break;
			}
			if (!plen)
				break;
		}
	}
	if (d->wp)
		d->wce = 0;
}

static void connect_msg(const char *name)
{
	cr_log("--> usb mass-storage: connect %s\n", name);
	msc_os_notify(MSC_EV_CONNECT, name);
}

int msc_disk_add_partition(struct msc_disk *d, uint64_t first,
			   uint64_t count)
{
	struct msc_rec *r;
	size_t l = strlen(d->name);
	int ret;

	if (!count)
		return 0;		/* empty: no number consumed */
	if (d->nrec >= MSC_MAX_RECS)
		return -CR_EINVAL;
	r = &d->rec[d->nrec];
	memset(r, 0, sizeof(*r));
	r->disk = d;
	r->first = first;
	r->count = count;
	snprintf(r->name, sizeof(r->name), "%s%s%d", d->name,
		 (l && d->name[l - 1] >= '0' && d->name[l - 1] <= '9') ? "p"
								      : "",
		 d->nrec);	/* partitions registered so far + 1 */
	ret = msc_os_register(r);
	if (ret)
		return ret;
	r->registered = 1;
	d->nrec++;
	connect_msg(r->name);
	return 0;
}

/* section 7; returns 0 when a block device was published */
static int disk_probe(struct msc_disk *d)
{
	static const uint8_t tur[6] = { 0 };
	struct msc_rec *r;
	int ret;

	d->media = 1;
	d->log_bs = 512;
	ret = cmd(d, tur, 6, NULL, 0, 0, T_INTERNAL);
	if (ret == -CR_ENODEV)
		return ret;
	if (ret == MSC_XFER_FAILED && no_medium(&d->msc)) {
		if (d->removable)
			d->capacity = 0;
		d->media = 0;
		return -CR_ENODEV;		/* spec: -19 */
	}
	ret = read_capacity(d);
	if (ret)
		return ret;
	write_protect_and_cache(d);

	disk_name(d->index, d->name, sizeof(d->name));
	r = &d->rec[0];
	memset(r, 0, sizeof(*r));
	r->disk = d;
	r->first = 0;
	r->count = d->capacity;
	snprintf(r->name, sizeof(r->name), "%s", d->name);
	ret = msc_os_register(r);
	if (ret)
		return ret;
	r->registered = 1;
	d->nrec = 1;
	msc_os_parse_partitions(d);
	if (d->nrec == 1)
		connect_msg(d->name);
	return 0;
}

void msc_unit_scan(struct msc_unit *u)
{
	struct msc_disk *d;
	int lun, max;

	u->scanned = 1;
	cr_log("usb-storage: starting scan\n");
	msc_os_lock(u->lock);
	if (cr_msc_get_max_lun(&u->proto) == -CR_ENODEV)
		u->gone = 1;
	msc_os_unlock(u->lock);
	max = u->proto.max_lun;
	for (lun = 0; lun <= max && !u->gone; lun++) {
		d = disk_alloc();
		if (!d)
			break;
		d->unit = u;
		d->msc = u->proto;
		d->msc.lun = (uint8_t)lun;
		if (inquiry(d) || d->type != 0 || disk_probe(d)) {
			d->used = 0;
			continue;
		}
		u->lun_disk[lun] = d;
	}
	cr_log("usb-storage: scan complete\n");
}

/* ---- block driver ------------------------------------------------- */

void msc_rec_open(struct msc_rec *r)
{
	msc_os_lock(r->disk->unit->lock);
	r->opens++;
	msc_os_unlock(r->disk->unit->lock);
}

void msc_rec_close(struct msc_rec *r)
{
	msc_os_lock(r->disk->unit->lock);
	if (r->opens > 0)
		r->opens--;
	msc_os_unlock(r->disk->unit->lock);
}

int msc_rec_geometry(struct msc_rec *r, struct msc_geo *g)
{
	struct msc_disk *d = r->disk;

	if (!g)
		return -22;
	if (!d->media)
		return -19;
	g->available = 1;
	g->changed = d->changed;
	g->writeenabled = 1;			/* [quirk] kept */
	g->nsectors = r->count;
	g->sectorsize = d->phys_bs;
	return 0;
}

/* one segment; returns 0 or a failure result (0 = I/O failure, <0) */
static int seg_io(struct msc_disk *d, uint8_t *buf, uint64_t abs,
		  uint32_t n, int write)
{
	uint8_t cdb[16];
	uint64_t thr;
	uint32_t cnt, residue;
	int len, ret, tries;

	if (!d->media || d->changed || d->gone)
		return 1;
	if (abs + n > d->capacity)
		return -14;
	/* last-sector rule (always on for disks) */
	thr = d->capacity - 8u * (d->log_bs / 512u);
	if (abs >= thr)
		cnt = 1;
	else if (abs + n > thr)
		cnt = (uint32_t)(thr - abs);
	else
		cnt = n;

	memset(cdb, 0, sizeof(cdb));
	if (d->use16 || cnt > 0xFFFF) {
		cdb[0] = write ? SCSI_WRITE16 : SCSI_READ16;
		put_be32(cdb + 2, (uint32_t)(abs >> 32));
		put_be32(cdb + 6, (uint32_t)abs);
		put_be32(cdb + 10, cnt);
		len = 16;
	} else {
		cdb[0] = write ? SCSI_WRITE10 : SCSI_READ10;
		put_be32(cdb + 2, (uint32_t)abs);
		cdb[7] = (uint8_t)(cnt >> 8);
		cdb[8] = (uint8_t)cnt;
		len = 10;
	}
	cdb[1] = (uint8_t)(d->msc.lun << 5);
	/* a short data phase fails the attempt: the original's underflow
	 * check (underflow = the whole transfer, spec 6.3 / 8.3) */
	for (tries = write ? 1 : 2; tries > 0; tries--) {
		residue = 0;
		ret = cmd_res(d, cdb, (uint8_t)len, buf, cnt * d->log_bs,
			      !write, T_BLOCK_IO, &residue);
		if (ret == MSC_XFER_GOOD && !residue)
			return 0;
		if (ret == -CR_ENODEV)
			break;
	}
	return 1;
}

static int rec_rw(struct msc_rec *r, uint8_t *buf, uint64_t start,
		  uint32_t n, int write)
{
	struct msc_disk *d = r->disk;
	uint32_t limit, rem = n, seg;
	int ret;

	if (start > r->count || start + n > r->count)
		return 0;
	limit = ((uintptr_t)buf & 31) ? 256 : 1024;
	while (rem) {
		if (!write && rem <= limit)
			while (limit > 8 && limit >= rem)
				limit >>= 1;
		seg = rem < limit ? rem : limit;
		ret = seg_io(d, buf, r->first + start, seg, write);
		if (ret) {
			cr_log(write ? "[udisk_write] failure : start 0x%lx, "
				       "blocks 0x%lx\n"
				     : "[udisk_read] failure : start 0x%lx, "
				       "blocks 0x%lx\n",
			       (unsigned long)start, (unsigned long)seg);
			return ret < 0 ? ret : 0;
		}
		buf += (size_t)seg * d->phys_bs;
		start += seg;
		rem -= seg;
	}
	return (int)n;
}

int msc_rec_read(struct msc_rec *r, uint8_t *buf, uint64_t start, uint32_t n)
{
	return rec_rw(r, buf, start, n, 0);
}

int msc_rec_write(struct msc_rec *r, const uint8_t *buf, uint64_t start,
		  uint32_t n)
{
	return rec_rw(r, (uint8_t *)buf, start, n, 1);
}

/* ---- removal (6.6, 9) -------------------------------------------- */

/* one unregister pass; returns the number of records still registered */
int msc_disk_unregister_step(struct msc_disk *d)
{
	int i, left = 0;

	for (i = 0; i < d->nrec; i++) {
		struct msc_rec *r = &d->rec[i];

		if (!r->registered)
			continue;
		if (msc_os_unregister(r) == 0 || r->opens == 0)
			r->registered = 0;
		else
			left++;
	}
	if (!left)
		d->used = 0;		/* index released */
	return left;
}

static void disk_remove(struct msc_disk *d)
{
	int i;

	d->media = 0;
	d->gone = 1;
	for (i = 0; i < d->nrec; i++) {
		cr_log("--> usb mass-storage: disconnect %s\n",
		       d->rec[i].name);
		msc_os_notify(MSC_EV_DISCONNECT, d->rec[i].name);
	}
	if (msc_disk_unregister_step(d))
		msc_os_defer_unregister(d);
}

void msc_unit_disconnect(struct msc_unit *u)
{
	int lun;

	msc_os_notify(MSC_EV_DEV_DISCONNECT, "udisk");
	msc_os_lock(u->lock);
	u->gone = 1;
	for (lun = 0; lun < 16; lun++)
		if (u->lun_disk[lun])
			u->lun_disk[lun]->gone = 1;
	msc_os_unlock(u->lock);
	for (lun = 0; lun < 16; lun++) {
		if (u->lun_disk[lun])
			disk_remove(u->lun_disk[lun]);
		u->lun_disk[lun] = NULL;
	}
}
