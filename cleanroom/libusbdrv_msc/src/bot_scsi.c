// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libusbdrv_msc.md
 * (spec pending when written; written from the public USB Mass Storage
 *  Class Bulk-Only Transport rev 1.0 and the SCSI SPC/SBC command
 *  definitions -- see SOURCES.md)
 *
 * Bulk-Only Transport: CBW -> optional data -> CSW, with the error
 * handling of BOT 1.0 sections 5.3 and 6.6 (stall -> clear halt; invalid
 * CSW or phase error -> reset recovery).  On top of it the handful of SCSI
 * block commands a boot loader needs.
 */
#include <string.h>
#include "cr_io.h"
#include "cr_msc.h"

#define CTRL_TIMEOUT_MS		1000
#define CMD_TIMEOUT_MS		5000
#define RW_TIMEOUT_MS		10000
#define RW_RETRIES		3

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

int cr_msc_match(const struct cr_usb_intf *intf)
{
	return intf->cls == USB_CLASS_MASS_STORAGE &&
	       intf->subcls == MSC_SUBCLASS_SCSI &&
	       intf->proto == MSC_PROTO_BOT;
}

int cr_msc_bind(struct cr_msc *s, struct cr_usb_dev *dev,
		struct cr_usb_intf *intf)
{
	int i;

	memset(s, 0, sizeof(*s));
	s->dev = dev;
	s->ifnum = intf->number;
	s->tag = 1;
	for (i = 0; i < intf->n_ep; i++) {
		struct cr_usb_ep *ep = &intf->ep[i];

		if ((ep->attr & USB_ENDPOINT_XFER_MASK) !=
		    USB_ENDPOINT_XFER_BULK)
			continue;
		if ((ep->addr & USB_DIR_IN) && !s->in)
			s->in = ep;
		else if (!(ep->addr & USB_DIR_IN) && !s->out)
			s->out = ep;
	}
	if (!s->in || !s->out)
		return -CR_EINVAL;
	return 0;
}

/* BOT 3.2 GET MAX LUN (a device with one LUN may stall it); the
 * libusbdrv_msc spec gives it a 10000 ms timeout */
int cr_msc_get_max_lun(struct cr_msc *s)
{
	uint8_t lun = 0;
	int ret;

	ret = cr_usb_control(s->dev, USB_DIR_IN | USB_TYPE_CLASS |
			     USB_RECIP_INTERFACE, MSC_REQ_GET_MAX_LUN, 0,
			     s->ifnum, &lun, 1, 10000);
	if (ret == -CR_ENODEV)
		return ret;
	s->max_lun = (ret == 1 && lun < 16) ? lun : 0;
	return 0;
}

/* BOT 5.3.4 reset recovery */
static int reset_recovery(struct cr_msc *s)
{
	int ret;

	ret = cr_usb_control(s->dev, USB_DIR_OUT | USB_TYPE_CLASS |
			     USB_RECIP_INTERFACE, MSC_REQ_RESET, 0, s->ifnum,
			     NULL, 0, CTRL_TIMEOUT_MS);
	if (ret < 0)
		return ret;
	ret = cr_usb_clear_halt(s->dev, s->in);
	if (ret < 0)
		return ret;
	return cr_usb_clear_halt(s->dev, s->out);
}

static int read_csw(struct cr_msc *s, uint8_t *csw, unsigned int timeout_ms)
{
	uint32_t got;
	int ret, tries;

	for (tries = 0; tries < 2; tries++) {
		ret = cr_usb_bulk(s->dev, s->in, csw, CSW_LEN, &got,
				  timeout_ms);
		if (ret == -CR_EPIPE) {
			/* BOT 6.7.2 / 6.7.3: stalled CSW, clear and retry */
			ret = cr_usb_clear_halt(s->dev, s->in);
			if (ret < 0)
				return ret;
			continue;
		}
		if (ret < 0)
			return ret;
		return got == CSW_LEN ? 0 : -CR_EIO;
	}
	return -CR_EPIPE;
}

/*
 * Run one SCSI command.  Returns MSC_XFER_GOOD, MSC_XFER_FAILED (the
 * caller should REQUEST SENSE) or a negative error; after a negative
 * error other than ENODEV the device has been through reset recovery.
 */
int cr_msc_transport(struct cr_msc *s, const uint8_t *cdb, uint8_t cdb_len,
		     void *data, uint32_t len, int dir_in, uint32_t *residue,
		     unsigned int timeout_ms)
{
	uint8_t cbw[CBW_LEN], csw[CSW_LEN];
	uint32_t got = 0, moved = 0, tag, res;
	int ret;

	if (residue)
		*residue = len;
	if (cdb_len < 1 || cdb_len > 16)
		return -CR_EINVAL;

	tag = s->shared_tag ? (*s->shared_tag)++ : s->tag++;
	memset(cbw, 0, sizeof(cbw));
	put_le32(cbw, CBW_SIGNATURE);
	put_le32(cbw + 4, tag);
	put_le32(cbw + 8, len);
	cbw[12] = (len && dir_in) ? 0x80 : 0x00;
	cbw[13] = s->lun & 0x0f;
	cbw[14] = cdb_len;
	memcpy(cbw + 15, cdb, cdb_len);

	ret = cr_usb_bulk(s->dev, s->out, cbw, CBW_LEN, &got, CMD_TIMEOUT_MS);
	if (ret == -CR_ENODEV)
		return ret;
	if (ret < 0 || got != CBW_LEN)
		goto recover;

	if (len) {
		ret = cr_usb_bulk(s->dev, dir_in ? s->in : s->out, data, len,
				  &moved, timeout_ms);
		if (ret == -CR_EPIPE) {
			/* BOT 6.7.2/6.7.3: stall ends the data stage */
			ret = cr_usb_clear_halt(s->dev,
						dir_in ? s->in : s->out);
			if (ret < 0)
				goto recover;
		} else if (ret == -CR_ENODEV) {
			return ret;
		} else if (ret < 0) {
			goto recover;
		}
	}

	ret = read_csw(s, csw, timeout_ms);
	if (ret == -CR_ENODEV)
		return ret;
	if (ret < 0)
		goto recover;

	/* BOT 6.3: a valid and meaningful CSW */
	if (get_le32(csw) != CSW_SIGNATURE || get_le32(csw + 4) != tag)
		goto recover;
	if (csw[12] == CSW_STATUS_PHASE || csw[12] > CSW_STATUS_PHASE)
		goto recover;
	/* residue: the CSW's, or the bytes that did not move if more (Linux
	 * v4.4 keeps the larger of the two as well) */
	res = get_le32(csw + 8);
	if (res > len)
		res = len;
	if (len - moved > res)
		res = len - moved;
	if (residue)
		*residue = res;
	return csw[12] == CSW_STATUS_GOOD ? MSC_XFER_GOOD : MSC_XFER_FAILED;

recover:
	if (ret == -CR_ENODEV)
		return ret;
	ret = reset_recovery(s);
	if (ret == -CR_ENODEV)
		return ret;
	return -CR_EIO;
}

int cr_msc_request_sense(struct cr_msc *s)
{
	uint8_t cdb[6] = { SCSI_REQUEST_SENSE, 0, 0, 0, 18, 0 };
	uint8_t sense[18];
	uint32_t residue;
	int ret;

	memset(sense, 0, sizeof(sense));
	ret = cr_msc_transport(s, cdb, 6, sense, sizeof(sense), 1, &residue,
			       CMD_TIMEOUT_MS);
	if (ret != MSC_XFER_GOOD)
		return ret < 0 ? ret : -CR_EIO;
	if ((sense[0] & 0x7f) == 0x70 || (sense[0] & 0x7f) == 0x71) {
		s->sense_key = sense[2] & 0x0f;
		s->asc = sense[12];
		s->ascq = sense[13];
	} else {
		s->sense_key = s->asc = s->ascq = 0;
	}
	return 0;
}

/*
 * One command with automatic sense: a CHECK CONDITION is followed by
 * REQUEST SENSE (sense kept in s->sense_key/asc/ascq, cleared before the
 * command).  Returns MSC_XFER_GOOD, MSC_XFER_FAILED or a negative error.
 */
int cr_msc_command(struct cr_msc *s, const uint8_t *cdb, uint8_t cdb_len,
		   void *data, uint32_t len, int dir_in, uint32_t *residue,
		   unsigned int timeout_ms)
{
	int ret;

	s->sense_key = s->asc = s->ascq = 0;
	ret = cr_msc_transport(s, cdb, cdb_len, data, len, dir_in, residue,
			       timeout_ms);
	if (ret == MSC_XFER_FAILED && cr_msc_request_sense(s) == -CR_ENODEV)
		return -CR_ENODEV;
	return ret;
}

/* Command with up to 'tries' attempts; failed attempts fetch sense. */
static int scsi_cmd(struct cr_msc *s, const uint8_t *cdb, uint8_t cdb_len,
		    void *data, uint32_t len, int dir_in, uint32_t *residue,
		    unsigned int timeout_ms, int tries)
{
	int ret = -CR_EIO;

	while (tries-- > 0) {
		ret = cr_msc_transport(s, cdb, cdb_len, data, len, dir_in,
				       residue, timeout_ms);
		if (ret == MSC_XFER_GOOD || ret == -CR_ENODEV)
			return ret;
		if (ret == MSC_XFER_FAILED &&
		    cr_msc_request_sense(s) == -CR_ENODEV)
			return -CR_ENODEV;
	}
	return ret;
}

static void copy_trimmed(char *dst, const uint8_t *src, int n)
{
	int i;

	for (i = 0; i < n; i++)
		dst[i] = (src[i] >= 0x20 && src[i] < 0x7f) ? (char)src[i] : ' ';
	while (n > 0 && dst[n - 1] == ' ')
		n--;
	dst[n] = '\0';
}

/*
 * Bring up one logical unit: INQUIRY, wait for TEST UNIT READY (spinning
 * up / unit attention after reset are normal), READ CAPACITY(10) or (16),
 * MODE SENSE(6) for the write-protect bit.
 */
int cr_msc_init_lun(struct cr_msc *s, uint8_t lun)
{
	uint8_t cdb[16], buf[36];
	uint32_t residue, start, max_lba10;
	int ret;

	s->lun = lun;
	s->nblocks = 0;
	s->blksz = 0;

	memset(cdb, 0, sizeof(cdb));
	cdb[0] = SCSI_INQUIRY;
	cdb[4] = 36;
	memset(buf, 0, sizeof(buf));
	ret = scsi_cmd(s, cdb, 6, buf, 36, 1, &residue, CMD_TIMEOUT_MS, 2);
	if (ret != MSC_XFER_GOOD)
		return ret < 0 ? ret : -CR_EIO;
	if ((buf[0] & 0x1f) != 0x00 && (buf[0] & 0x1f) != 0x0e)
		return -CR_EINVAL;	/* not a direct-access block device */
	s->removable = (buf[1] & 0x80) ? 1 : 0;
	copy_trimmed(s->vendor, buf + 8, 8);
	copy_trimmed(s->product, buf + 16, 16);

	start = cr_now_ms();
	for (;;) {
		memset(cdb, 0, sizeof(cdb));
		cdb[0] = SCSI_TEST_UNIT_READY;
		ret = cr_msc_transport(s, cdb, 6, NULL, 0, 0, NULL,
				       CMD_TIMEOUT_MS);
		if (ret == MSC_XFER_GOOD)
			break;
		if (ret == -CR_ENODEV)
			return ret;
		if (ret == MSC_XFER_FAILED) {
			ret = cr_msc_request_sense(s);
			if (ret == -CR_ENODEV)
				return ret;
			/* no medium (ASC 3Ah): give up right away */
			if (s->sense_key == SENSE_NOT_READY && s->asc == 0x3a)
				return -CR_ENODEV;
		}
		if (cr_now_ms() - start >= s->ready_timeout_ms)
			return -CR_ETIMEDOUT;
		cr_msleep(100);
	}

	memset(cdb, 0, sizeof(cdb));
	cdb[0] = SCSI_READ_CAPACITY10;
	ret = scsi_cmd(s, cdb, 10, buf, 8, 1, &residue, CMD_TIMEOUT_MS, 3);
	if (ret != MSC_XFER_GOOD)
		return ret < 0 ? ret : -CR_EIO;
	max_lba10 = get_be32(buf);
	s->blksz = get_be32(buf + 4);
	if (max_lba10 == 0xffffffffu) {
		memset(cdb, 0, sizeof(cdb));
		cdb[0] = SCSI_SERVICE_ACTION_IN16;
		cdb[1] = SCSI_SAI_READ_CAPACITY16;
		put_be32(cdb + 10, 32);
		memset(buf, 0, sizeof(buf));
		ret = scsi_cmd(s, cdb, 16, buf, 32, 1, &residue,
			       CMD_TIMEOUT_MS, 3);
		if (ret != MSC_XFER_GOOD)
			return ret < 0 ? ret : -CR_EIO;
		s->nblocks = ((uint64_t)get_be32(buf) << 32 |
			      get_be32(buf + 4)) + 1;
		s->blksz = get_be32(buf + 8);
	} else {
		s->nblocks = (uint64_t)max_lba10 + 1;
	}
	if (s->blksz < 512 || s->blksz > 4096 || (s->blksz & (s->blksz - 1)))
		return -CR_EINVAL;

	/* write protect: MODE SENSE(6), all pages, header byte 2 bit 7.
	 * Devices that reject it are treated as writable. */
	memset(cdb, 0, sizeof(cdb));
	cdb[0] = SCSI_MODE_SENSE6;
	cdb[2] = 0x3f;
	cdb[4] = 4;
	memset(buf, 0, 4);
	ret = scsi_cmd(s, cdb, 6, buf, 4, 1, &residue, CMD_TIMEOUT_MS, 1);
	if (ret == -CR_ENODEV)
		return ret;
	s->write_protect = (ret == MSC_XFER_GOOD && residue <= 1 &&
			    (buf[2] & 0x80)) ? 1 : 0;
	return 0;
}

static int rw_blocks(struct cr_msc *s, uint64_t lba, uint32_t nblk,
		     void *buf, int write)
{
	uint8_t cdb[16];
	uint32_t n, residue;
	uint8_t *p = buf;
	int ret, use16;

	if (!s->blksz)
		return -CR_ENODEV;
	if (lba + nblk > s->nblocks || lba + nblk < lba)
		return -CR_EINVAL;
	while (nblk) {
		n = nblk > MSC_MAX_BLOCKS_PER_CMD ? MSC_MAX_BLOCKS_PER_CMD
						  : nblk;
		use16 = (lba + n - 1) > 0xffffffffull;
		memset(cdb, 0, sizeof(cdb));
		if (use16) {
			cdb[0] = write ? SCSI_WRITE16 : SCSI_READ16;
			put_be32(cdb + 2, (uint32_t)(lba >> 32));
			put_be32(cdb + 6, (uint32_t)lba);
			put_be32(cdb + 10, n);
		} else {
			cdb[0] = write ? SCSI_WRITE10 : SCSI_READ10;
			put_be32(cdb + 2, (uint32_t)lba);
			cdb[7] = (uint8_t)(n >> 8);
			cdb[8] = (uint8_t)n;
		}
		ret = scsi_cmd(s, cdb, use16 ? 16 : 10, p, n * s->blksz,
			       !write, &residue, RW_TIMEOUT_MS, RW_RETRIES);
		if (ret != MSC_XFER_GOOD)
			return ret < 0 ? ret : -CR_EIO;
		if (residue)
			return -CR_EIO;	/* short transfer */
		p += n * s->blksz;
		lba += n;
		nblk -= n;
	}
	return 0;
}

int cr_msc_read(struct cr_msc *s, uint64_t lba, uint32_t nblk, void *buf)
{
	return rw_blocks(s, lba, nblk, buf, 0);
}

int cr_msc_write(struct cr_msc *s, uint64_t lba, uint32_t nblk,
		 const void *buf)
{
	if (s->write_protect)
		return -CR_EINVAL;
	return rw_blocks(s, lba, nblk, (void *)buf, 1);
}
