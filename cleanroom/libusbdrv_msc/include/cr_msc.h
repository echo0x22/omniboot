/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libusbdrv_msc.md
 * (spec pending when written; written from the USB Mass Storage Class
 *  Bulk-Only Transport 1.0 and SCSI (SPC/SBC) public specifications --
 *  see SOURCES.md)
 */
#ifndef CR_MSC_H
#define CR_MSC_H

#include <stdint.h>
#include "cr_usb.h"

#define MSC_SUBCLASS_SCSI	0x06
#define MSC_PROTO_BOT		0x50

#define MSC_REQ_RESET		0xff
#define MSC_REQ_GET_MAX_LUN	0xfe

#define CBW_SIGNATURE		0x43425355u	/* "USBC" */
#define CSW_SIGNATURE		0x53425355u	/* "USBS" */
#define CBW_LEN			31
#define CSW_LEN			13

#define CSW_STATUS_GOOD		0
#define CSW_STATUS_FAILED	1
#define CSW_STATUS_PHASE	2

/* SCSI operation codes used */
#define SCSI_TEST_UNIT_READY	0x00
#define SCSI_REQUEST_SENSE	0x03
#define SCSI_INQUIRY		0x12
#define SCSI_MODE_SENSE6	0x1a
#define SCSI_READ_CAPACITY10	0x25
#define SCSI_READ10		0x28
#define SCSI_WRITE10		0x2a
#define SCSI_READ16		0x88
#define SCSI_WRITE16		0x8a
#define SCSI_SERVICE_ACTION_IN16 0x9e
#define SCSI_SAI_READ_CAPACITY16 0x10

/* sense keys */
#define SENSE_NOT_READY		0x02
#define SENSE_UNIT_ATTENTION	0x06

/* transport results (>= 0) */
#define MSC_XFER_GOOD		0
#define MSC_XFER_FAILED		1	/* command failed: CHECK CONDITION */

#define MSC_MAX_BLOCKS_PER_CMD	128

struct cr_msc {
	struct cr_usb_dev *dev;
	struct cr_usb_ep *in;
	struct cr_usb_ep *out;
	uint8_t ifnum;
	uint8_t max_lun;
	uint8_t lun;
	uint32_t tag;
	uint32_t *shared_tag;	/* if set, the CBW tag counter to use */
	uint64_t nblocks;
	uint32_t blksz;
	uint8_t write_protect;
	uint8_t removable;
	uint8_t sense_key, asc, ascq;
	char vendor[9];
	char product[17];
	unsigned int ready_timeout_ms;	/* wait for media in init_lun */
};

int cr_msc_match(const struct cr_usb_intf *intf);
int cr_msc_bind(struct cr_msc *s, struct cr_usb_dev *dev,
		struct cr_usb_intf *intf);
int cr_msc_transport(struct cr_msc *s, const uint8_t *cdb, uint8_t cdb_len,
		     void *data, uint32_t len, int dir_in, uint32_t *residue,
		     unsigned int timeout_ms);
int cr_msc_request_sense(struct cr_msc *s);
int cr_msc_get_max_lun(struct cr_msc *s);
int cr_msc_command(struct cr_msc *s, const uint8_t *cdb, uint8_t cdb_len,
		   void *data, uint32_t len, int dir_in, uint32_t *residue,
		   unsigned int timeout_ms);
int cr_msc_init_lun(struct cr_msc *s, uint8_t lun);
int cr_msc_read(struct cr_msc *s, uint64_t lba, uint32_t nblk, void *buf);
int cr_msc_write(struct cr_msc *s, uint64_t lba, uint32_t nblk,
		 const void *buf);

#endif /* CR_MSC_H */
