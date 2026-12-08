/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation: internal interface between the clean-room
 * libviddrv (viddec framework, display) and libviddrv_h264dec (plugin)
 *
 * The plugin record and command numbers are the original's
 * (specs/libviddrv_h264dec.md 2.1, 2.2). The create argument is this
 * clean-room pair's own: both archives must be the clean-room ones.
 */
#ifndef CR_VDEC_H
#define CR_VDEC_H

#include <stddef.h>
#include <stdint.h>

struct pvdec_plugin {			/* section .pvdec.plugin, 8 bytes */
	uint32_t codec_type;		/* 0 = H.264 */
	int (*decore)(void *handle, int cmd, void *p1, void *p2);
};

enum {
	CR_VDEC_CREATE = 0, CR_VDEC_RELEASE = 1, CR_VDEC_PAUSE = 2,
	CR_VDEC_STOP = 6, CR_VDEC_STATUS = 7, CR_VDEC_SET_PTS = 8,
};

struct video_config;

/* decore(handle, CR_VDEC_CREATE, NULL, struct cr_vdec_create *) */
struct cr_vdec_create {
	const struct video_config *cfg;	/* borrowed for the call */
	const void *extra;		/* live until release */
	uint32_t extra_size;
	/* one input record: the 16-byte header, then its body */
	int (*read)(void *input, void *dst, size_t len);
	void *input;
};

/* Main-layer pull source, registered with hc_dis_win_mode(dis, 1, src, src)
 * and called from the DE line-meet-0 interrupt. request returns 0 with a
 * new frame in *f (the frame it replaces leaves the decoder's hands), 1 when
 * there is none. release is called before each request that follows a
 * shown frame; the frame stays on screen until a request replaces it.
 * Field order is the original's 16-byte record (playback.md 4.1). */
struct cr_dis_frame {
	uint32_t index;			/* decoder buffer */
	uint32_t y, c;			/* physical, 16x32 tiles, CbCr after Y */
	uint16_t width, height;		/* pixels */
	uint16_t stride;		/* tiles per row */
	uint16_t tile_mode;		/* 1 */
	uint32_t frame_rate;		/* 1/1000 fps, 0 unknown */
};

struct cr_dis_source {
	void *handle;
	int (*request)(void *handle, struct cr_dis_frame *f);
	int (*release)(void *handle, uint32_t index);
	void *reserved;
};

#endif /* CR_VDEC_H */
