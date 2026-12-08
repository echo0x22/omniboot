/* SPDX-License-Identifier: GPL-2.0-only */
/* clean-room implementation from specs/libmipidrv.md: driver state */
#ifndef CR_MIPI_IOCTL_H
#define CR_MIPI_IOCTL_H

#include "mipi_core.h"

struct cr_mipi_drv {
	struct cr_mipi_cfg cfg;
	struct cr_mipi_hal hal;
	uint8_t *seq_buf;	/* SET_DCS_INIT_SEQUENCE copy, kept forever */
};

void cr_mipi_start(struct cr_mipi_drv *d);
int cr_mipi_ioctl(struct cr_mipi_drv *d, unsigned int cmd,
		  unsigned long arg);

#endif
