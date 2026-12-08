/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef CR_VID_STREAM_H
#define CR_VID_STREAM_H

#include "vid_sdk.h"
#include <errno.h>
#include <hcuapi/codec_id.h>
#include <hcuapi/common.h>
#include <hcuapi/viddec.h>

#ifdef CR_HOST_TEST
/* Host pointer width and ioctl encoding differ. Drive the MIPS requests with
 * native pointers to the public structs in the host harness. */
#undef VIDDEC_INIT
#undef VIDDEC_RLS
#undef VIDDEC_PAUSE
#undef VIDDEC_START
#undef VIDDEC_CHECK_EOS
#define VIDDEC_INIT       0x82840400u
#define VIDDEC_RLS        0x80020401u
#define VIDDEC_PAUSE      0x20000402u
#define VIDDEC_START      0x20000403u
#define VIDDEC_CHECK_EOS  0x40040405u
#else
_Static_assert(VIDDEC_INIT == 0x82840400u && VIDDEC_START == 0x20000403u &&
	       VIDDEC_PAUSE == 0x20000402u && VIDDEC_RLS == 0x80020401u && VIDDEC_CHECK_EOS == 0x40040405u,
	       "MIPS loader ioctl ABI");
#endif
_Static_assert(sizeof(AvPktHd) == 16, "AvPktHd ABI");
_Static_assert(sizeof(vdec_rls_param_t) == 2, "VIDDEC_RLS ABI");

struct vid_input;

/* Read one complete input record. The single consumer reads a 16-byte
 * header, then header.size bytes (if nonzero). Empty returns -EAGAIN.
 * The destination belongs to the consumer. This is not a VFS read. */
int vid_input_read(struct vid_input *input, void *dst, size_t len);

struct cr_vid_status {
	bool eos_drained;       /* decoder processed EOS and retired pending output */
	bool first_shown;
};

/* init creates the codec and pauses decode with display pause clear. A
 * negative result with a returned ctx means creation succeeded but the pause
 * failed. This prepared instance still needs release. Other init failures
 * clean up locally and leave ctx NULL. cfg is borrowed for the call; extra
 * and input live until release returns. running maps to codec command 2 with
 * both pause flags set to !running. release joins the consumer and reports
 * any codec release error locally. It receives the effective window flags.
 * The consumer may read input without taking the fd lock. */
struct cr_vid_output {
	int (*init)(const struct video_config *cfg, const void *extra,
		    struct vid_input *input, void **ctx);
	int (*running)(void *ctx, bool running);
	int (*status)(void *ctx, struct cr_vid_status *status);
	void (*release)(void *ctx, const vdec_rls_param_t *how);
};

struct vid_stream;
struct vid_stream *vid_stream_open(uint32_t limit, const struct cr_vid_output *out);
void vid_stream_close(struct vid_stream *s);
int vid_stream_ioctl(struct vid_stream *s, unsigned int cmd, unsigned long arg);
int vid_stream_write(struct vid_stream *s, const char *buf, size_t len);

/* The backend over the linked codec plugin, NULL without one (vid_plugin.c). */
const struct cr_vid_output *cr_vid_plugin_output(void);

#endif
