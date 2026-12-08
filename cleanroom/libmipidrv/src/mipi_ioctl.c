// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libmipidrv.md
 *
 * Driver state and the /dev/mipi ioctl semantics (spec 4.1 steps 5-6,
 * 4.5).  Portable; the device node and device-tree parsing are in
 * mipi_dev.c.
 */
#include <stdlib.h>
#include <string.h>
#include "mipi_ioctl.h"

#define DCS_CMDS_BYTES	(4 + MIPI_MAX_PACKET_SIZE)	/* 4036 */

/* panel enable (4.4 tail): command mode, init sequence, video mode */
static void full_enable(struct cr_mipi_drv *d, int power_up, int send_seq,
			int src_sel)
{
	cr_mipi_hal_load(&d->hal, &d->cfg);
	if (power_up)
		cr_mipi_panel_power_up(&d->cfg);
	(void)cr_mipi_bringup(&d->hal);		/* result ignored, as spec */
	cr_mipi_cmd_mode(&d->hal);
	if (send_seq && d->cfg.init_seq)
		(void)cr_mipi_send_list(d->cfg.host, d->cfg.init_seq,
					d->cfg.init_seq_len);
	cr_mipi_video_mode(&d->hal);
	if (src_sel)
		cr_mipi_set_src_sel(&d->cfg);
	cr_mipi_set_enabled_flag(d->cfg.host);
}

/* mipi_init step 6; the caller has loaded the HAL (step 5) */
void cr_mipi_start(struct cr_mipi_drv *d)
{
	if (!cr_mipi_enabled_flag(d->cfg.host) && !d->cfg.default_off)
		full_enable(d, 1, 1, 1);
}

int cr_mipi_ioctl(struct cr_mipi_drv *d, unsigned int cmd,
		  unsigned long arg)
{
	uint8_t *b = (uint8_t *)arg;
	uint32_t count;
	int was;

	switch (cmd) {
	case CR_MIPI_DSI_SET_ON:
		cr_mipi_video_mode(&d->hal);
		return 0;
	case CR_MIPI_DSI_SET_OFF:
		cr_mipi_cmd_mode(&d->hal);
		return 0;
	case CR_MIPI_DSI_SET_FORMAT:
		cr_mipi_set_format(&d->cfg, &d->hal, (uint32_t)arg);
		return 0;
	case CR_MIPI_DSI_SET_CFG:
		cr_mipi_set_cfg(&d->cfg, &d->hal, (uint32_t)arg);
		return 0;
	case CR_MIPI_DSI_INIT:
		was = cr_mipi_enabled_flag(d->cfg.host);
		full_enable(d, 1, 1, !was);
		return 0;
	case CR_MIPI_DSI_TIMING_INIT:
		was = cr_mipi_enabled_flag(d->cfg.host);
		full_enable(d, 0, 0, !was);
		return 0;
	case CR_MIPI_DSI_DCS_READ:
		if (!b)
			return -1;
		cr_mipi_cmd_mode(&d->hal);
		return cr_mipi_dcs_read(d->cfg.host, b[0], b[1], b[2], b[3],
					b[4], b + 5);
	case CR_MIPI_DSI_DCS_WRITE:
		if (!b)
			return -1;
		return cr_mipi_send_packet(d->cfg.host, b[0], b[1], b[2],
					   b + 3);
	case CR_MIPI_DSI_SEND_DCS_CMDS:
		if (!b)
			return -1;	/* the original does not check */
		cr_mipi_cmd_mode(&d->hal);
		memcpy(&count, b, sizeof(count));
		if (count > MIPI_MAX_PACKET_SIZE)
			count = MIPI_MAX_PACKET_SIZE;
		return cr_mipi_send_list(d->cfg.host, b + 4, count);
	case CR_MIPI_DSI_SEND_DCS_INIT_SEQUENCE:
		if (!d->cfg.init_seq)
			return 0;
		return cr_mipi_send_list(d->cfg.host, d->cfg.init_seq,
					 d->cfg.init_seq_len);
	case CR_MIPI_DSI_SET_TIMING:
		if (b)
			memcpy(&d->cfg.t, b, sizeof(d->cfg.t));
		return 0;
	case CR_MIPI_DSI_GET_TIMING:
		if (b)
			memcpy(b, &d->cfg.t, sizeof(d->cfg.t));
		return 0;
	case CR_MIPI_DSI_GPIO_ENABLE:
		cr_mipi_gpio_enable(&d->cfg, arg);
		return 0;
	case CR_MIPI_DSI_SET_DCS_INIT_SEQUENCE:
		if (!b)
			return 0;
		if (!d->seq_buf) {
			d->seq_buf = malloc(DCS_CMDS_BYTES);
			if (!d->seq_buf)
				return 0;
		}
		memcpy(d->seq_buf, b, DCS_CMDS_BYTES);
		memcpy(&count, d->seq_buf, sizeof(count));
		d->cfg.init_seq = d->seq_buf + 4;
		d->cfg.init_seq_len = count > MIPI_MAX_PACKET_SIZE ?
				      MIPI_MAX_PACKET_SIZE : count;
		return 0;
	default:
		return 0;
	}
}
