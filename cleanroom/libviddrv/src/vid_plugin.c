// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/viddec-session.md and
 * specs/libviddrv_h264dec.md (2.1, 2.2)
 *
 * The /dev/viddec output backend over a registered codec plugin: INIT
 * creates the decoder and pauses it with display pause clear, START and
 * PAUSE map to command 2 with (0, 0) and (1, 1), CHECK_EOS reads the
 * command 7 status record, release is command 1.
 */
#include "vid_stream.h"
#include "vid_dev.h"
#include "cr_vdec.h"
#include <hcuapi/vidmp.h>

#ifdef CR_HOST_TEST
const struct pvdec_plugin *cr_vid_plugins;	/* set by the tests */
unsigned int cr_vid_nplugins;
#define PLUGINS_START	cr_vid_plugins
#define PLUGINS_END	(cr_vid_plugins + cr_vid_nplugins)
#else
#define PLUGINS_START	((const struct pvdec_plugin *)&_pvdec_start)
#define PLUGINS_END	((const struct pvdec_plugin *)&_pvdec_end)
#endif

static const struct pvdec_plugin *find_plugin(uint32_t codec_type)
{
	const struct pvdec_plugin *p;

	for (p = PLUGINS_START; p && p < PLUGINS_END; p++)
		if (p->codec_type == codec_type && p->decore)
			return p;
	return NULL;
}

static int read_input(void *input, void *dst, size_t len)
{
	return vid_input_read(input, dst, len);
}

/* decore results: 0 ok, 5 allocation failure, other values as given */
static int result(int rc)
{
	return rc == 5 ? -ENOMEM : rc > 0 ? -EIO : rc;
}

static int out_init(const struct video_config *cfg, const void *extra,
		    struct vid_input *input, void **ctx)
{
	const struct pvdec_plugin *p = find_plugin(0);
	struct cr_vdec_create c = {
		.cfg = cfg, .extra = extra,
		.extra_size = extra ? (uint32_t)cfg->extradata_size : 0,
		.read = read_input, .input = input,
	};
	int rc;

	if (!p) {
		printf("/dev/viddec: no H.264 plugin linked\n");
		return -ENOSYS;
	}
	rc = p->decore(NULL, CR_VDEC_CREATE, NULL, &c);
	if (rc)
		return result(rc);
	*ctx = (void *)p;
	/* pause decoding, display pause clear */
	return p->decore(NULL, CR_VDEC_PAUSE, (void *)1, (void *)0);
}

static int out_running(void *ctx, bool running)
{
	const struct pvdec_plugin *p = ctx;
	uintptr_t pause = running ? 0 : 1;

	return p->decore(NULL, CR_VDEC_PAUSE, (void *)pause, (void *)pause);
}

static int out_status(void *ctx, struct cr_vid_status *status)
{
	const struct pvdec_plugin *p = ctx;
	struct vdec_decore_status st;
	int rc;

	memset(&st, 0, sizeof(st));
	rc = p->decore(NULL, CR_VDEC_STATUS, &st, NULL);
	if (rc)
		return rc < 0 ? rc : -EIO;
	status->eos_drained = st.get_pkt_eos != 0;
	status->first_shown = st.first_pic_showed != 0;
	return 0;
}

static void out_release(void *ctx, const vdec_rls_param_t *how)
{
	const struct pvdec_plugin *p = ctx;
	int rc = p->decore(NULL, CR_VDEC_RELEASE, NULL, NULL);

	if (rc < 0)
		printf("/dev/viddec: codec release failed (%d)\n", rc);
}

static const struct cr_vid_output plugin_output = {
	.init = out_init,
	.running = out_running,
	.status = out_status,
	.release = out_release,
};

/* The backend /dev/viddec registers with, or NULL without a plugin. */
const struct cr_vid_output *cr_vid_plugin_output(void)
{
	return find_plugin(0) ? &plugin_output : NULL;
}
