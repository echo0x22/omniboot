// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv_h264dec.md (section 2)
 * and specs/libviddrv_h264dec_playback.md
 *
 * Plugin record, viddec_h264_attach and the decore entry. One decoder
 * instance at a time; commands that need it return 3 without one.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "h264dec.h"
#include "h264_os.h"
#include "cr_vdec.h"
#include <hcuapi/viddec.h>

void *dev_alloc(const char *name, uint32_t class, uint32_t size);
int dev_register(void *dev);
void *hc_dev_get_by_type(void *start, uint32_t class);
int hc_dis_win_mode(void *dev, uint8_t mode, void *mp, void *pip);
#define CR_DIS_CLASS	0x01030000u

/* g_sysdts.ve (specs/libviddrv/boot-path.md 5): the words used here */
struct cr_sysdts_ve {
	uint32_t clock, ve_dig_pll_clk, dynamic_resolution_support,
		 video_in_support, mm_fb_size, mm_vbv_size, mm_mf_size,
		 mm_vin_fb_size, avc_extra_fb_num, avc_mb_nei_size,
		 avc_cmd_queue_size, avc_vbv_size, avc_mem_size,
		 avc_mem_full_use, ve_scale_disable, ve_dynamic_contrast_disable;
};
extern struct cr_sysdts_ve g_sysdts;

__attribute__((section(".pvdec.plugin"), used))
static const struct pvdec_plugin h264_plugin = { 0, h264_decore };

static void fatal(const char *what)
{
	printf("viddec_h264: fatal: %s\n", what);
#ifdef CR_HOST_TEST
	abort();
#else
	for (;;)
		;
#endif
}

void viddec_h264_attach(void)
{
	uint8_t *dev = dev_alloc("DECV_AVC_0", 0x01010000u, 100);

	if (!dev)
		fatal("DECV_AVC_0 allocation");
	memset(dev + 48, 0, 12 * 4);	/* words at byte offsets 48..92 */
	if (dev_register(dev))
		fatal("DECV_AVC_0 registration");
}

static struct h264_player *instance;
static uint32_t saved_pts;
static uint8_t options[3];
static uint32_t output_mode;

/* The host status test installs a frozen snapshot instead of an instance. */
static const struct h264_player_state *test_state;
#ifdef CR_HOST_TEST
void cr_h264_test_player(const struct h264_player_state *player)
{
	test_state = player;
}

struct h264_player *cr_h264_instance(void)
{
	return instance;
}

int cr_h264_no_task;
#endif

/* Main-layer source record (playback 4.1): request/release from the DE
 * interrupt; an all-zero record unregisters. */
static struct cr_dis_source source;

static void *display(void)
{
	return hc_dev_get_by_type(NULL, CR_DIS_CLASS);
}

static void detach(void *ctx)
{
	memset(&source, 0, sizeof(source));
	(void)hc_dis_win_mode(display(), 1, &source, &source);
}

static int create(const struct cr_vdec_create *c)
{
	const struct video_config *cfg;
	struct h264_create hc;
	int rc;

	if (!c || !c->cfg || !c->read)
		return -22;
	if (instance)
		return -16;
	cfg = c->cfg;
	memset(&hc, 0, sizeof(hc));
	hc.ops.read = c->read;
	hc.ops.input = c->input;
	hc.ops.detach = detach;
	hc.frame_rate = (uint32_t)cfg->frame_rate;
	hc.quick_mode = (uint32_t)cfg->quick_mode;
	hc.extra_fb = g_sysdts.avc_extra_fb_num;
	hc.queue_size = g_sysdts.avc_cmd_queue_size;
	hc.vbv_size = g_sysdts.avc_vbv_size;
	hc.nei_size = g_sysdts.avc_mb_nei_size;
	hc.mem_size = g_sysdts.avc_mem_size;
	hc.rotate_enable = (uint32_t)cfg->rotate_enable;
	hc.rotate_by_cfg = (uint32_t)cfg->rotate_by_cfg;
	hc.rotate_type = (uint32_t)cfg->rotate_type;
	hc.mirror_type = (uint32_t)cfg->mirror_type;
	hc.task_prio = H264_TASK_PRIO;
	hc.task_stack = H264_TASK_STACK;
#ifdef CR_HOST_TEST
	hc.no_task = cr_h264_no_task;
#endif
	if (!hc.queue_size || !hc.vbv_size || !hc.nei_size || !hc.mem_size) {
		printf("viddec_h264: /hcrtos/video-engine sizes missing\n");
		return -22;
	}
	output_mode = cfg->preview ? 2 : 0;
	instance = h264_player_create(&hc);
	if (!instance)
		return 5;
	source.handle = instance;
	source.request = h264_player_request;
	source.release = h264_player_frame_release;
	source.reserved = NULL;
	rc = hc_dis_win_mode(display(), 1, &source, &source);
	if (!rc)
		rc = h264_player_extradata(instance, c->extra, c->extra_size);
	if (rc) {
		(void)h264_player_release(instance);
		instance = NULL;
		return rc;
	}
	return 0;
}

static int status(void *out)
{
	struct h264_player_state st;

	if (!instance)
		return h264_player_status(test_state, out);
	h264_player_snapshot(instance, &st);
	st.output_mode = output_mode;
	return h264_player_status(&st, out);
}

int h264_decore(void *handle, int cmd, void *p1, void *p2)
{
	int rc;

	switch (cmd) {
	case 0:
		return create(p2);
	case 6:
		return h264_ve_stop() ? -1 : 0;	/* also without an instance */
	case 7:
		return status(p1);
	}
	if (!instance)
		return 3;		/* no instance */
	switch (cmd) {
	case 1:
		rc = h264_player_release(instance);
		instance = NULL;
		return rc;
	case 2:
		return h264_player_pause(instance, (int)(intptr_t)p1,
					 (int)(intptr_t)p2);
	case 8:
		if (!p1)
			return -22;
		saved_pts = *(const uint32_t *)p1;
		return 0;
	case 0x18:
	case 0x19:
		options[cmd - 0x18] = (uint8_t)(uintptr_t)p1;
		return 0;
	case 0x1a:
		if (!p1)
			return -22;
		options[2] = (uint8_t)*(const uint32_t *)p1;
		return 0;
	default:
		printf("viddec_h264: decore command %d not implemented\n", cmd);
		return -1;
	}
}
