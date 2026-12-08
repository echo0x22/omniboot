// SPDX-License-Identifier: GPL-2.0-only
/*
 * The boot clip end to end in the host model: the loader's requests at the
 * registered /dev/viddec file operations, the packet FIFO, the plugin
 * backend, the H.264 instance with the VE register model, and the display
 * taking frames at vblank.
 */
#include "vid_stream.h"
#include "vid_dev.h"
#include "cr_vdec.h"
#include "h264dec.h"
#undef printf
#include "harness/test.h"
#include "harness/regfile.h"
#include "harness/h264_host.h"
#include "viddec_vectors.h"

extern const struct pvdec_plugin *cr_vid_plugins;
extern unsigned int cr_vid_nplugins;
extern int cr_h264_no_task;
struct h264_player *cr_h264_instance(void);
int cr_vid_session_state(const struct vid_stream *s);

#define WRITE(p, n) ops->write(fd, (const char *)(p), (n))
#define IO(req, p) ops->ioctl(fd, req, (unsigned long)(p))

static unsigned int kicks;

/* Run the worker until it waits for input, completing each queue. */
static void drive(void)
{
	struct h264_player *pl = cr_h264_instance();
	unsigned int guard = 0;

	if (!pl)
		return;
	for (;;) {
		int r = h264_player_step(pl);

		if (++guard > 1000) {
			CHECK(0 && "worker does not settle");
			return;
		}
		if (r == H264_STEP_VE) {
			kicks++;
			h264_host_ve_finish(1, 3600);
			h264_player_irq(pl);
		} else if (r != H264_STEP_PROGRESS) {
			CHECK_EQ(r, H264_STEP_IDLE);
			return;
		}
	}
}

void vid_test_boot(void);
void vid_test_pq_start(void);
const struct file_operations *vid_test_fops(const char *path);
void cr_vid_de_isr(void);

/* One display frame: vblank, then line-meet 0, parity toggling. */
static void display_frame(void)
{
	static uint32_t parity;

	rf_poke32(0xb8808004u, 0x414u | parity);
	cr_vid_de_isr();
	rf_poke32(0xb8808004u, 0x1014u | parity);
	cr_vid_de_isr();
	parity ^= 1u << 19;
}

static int eos(const struct file_operations *ops, struct file *fd)
{
	int done = -1;

	CHECK_EQ(IO(VIDDEC_CHECK_EOS, &done), 0);
	return done;
}

void test_vid_play(const struct file_operations *ops)
{
	uint32_t shown[4];
	static const struct pvdec_plugin plug = { 0, h264_decore };
	static const uint32_t sizes[] = {2776, 17, 5};
	static const uint8_t eos_hdr[16] = { [11] = 0x80 };
	const vdec_rls_param_t rls = { .closevp = 1 };
	struct video_config cfg;
	struct file file = {0}, *fd = &file;
	struct h264_player *pl;

	vid_test_boot();
	vid_test_pq_start();
	ops = vid_test_fops("/dev/viddec");
	cr_vid_plugins = &plug;
	cr_vid_nplugins = 1;
	file.inode_priv = cr_vid_plugin_output();
	CHECK(file.inode_priv != NULL);
	h264_host_reset();
	h264_host_ve_attach();
	cr_h264_no_task = 1;
	kicks = 0;

	memset(&cfg, 0, sizeof(cfg));
	cfg.codec_id = HC_AVCODEC_ID_H264;
	cfg.decode_mode = VDEC_WORK_MODE_KSHM;
	cfg.rotate_enable = 1;
	cfg.frame_rate = 25000;
	cfg.pic_width = 1280;
	cfg.pic_height = 720;
	cfg.pixel_aspect_x = cfg.pixel_aspect_y = 1;
	cfg.quick_mode = 3;
	cfg.kshm_size = 0x200000;

	CHECK_EQ(ops->open(fd), 0);
	CHECK_EQ(IO(VIDDEC_INIT, &cfg), 0);
	CHECK_EQ(cr_vid_session_state(fd->f_priv), 4);		/* paused */
	pl = cr_h264_instance();
	CHECK(pl != NULL);
	if (!pl)
		return;
	CHECK_EQ(pl->paused, 1);
	CHECK_EQ(pl->display_paused, 0);
	CHECK_EQ(IO(VIDDEC_START, 0), 0);
	CHECK_EQ(cr_vid_session_state(fd->f_priv), 8);		/* running */
	CHECK_EQ(pl->paused, 0);

	for (int play = 0; play < 2; play++) {
		size_t off = 0;

		for (unsigned int i = 0; i < 3; i++) {
			CHECK_EQ(WRITE(raw_headers + 16 * i, 16), 16);
			CHECK_EQ(WRITE(i == 2 ? raw_tail : raw_clip + off, sizes[i]),
				 sizes[i]);
			off += sizes[i];
			drive();		/* the worker keeps up with the feeder */
		}
		CHECK_EQ(kicks, 2u * (play + 1));
		CHECK_EQ(pl->decoded, 2u * (play + 1));
		/* the main layer takes each frame at a due fetch of the
		 * cadence (first fetch on the fourth line-meet after the
		 * source registration, then 25 fps on 60 Hz) */
		for (int f = 0; f < 12 && pl->displayed < 2u * (play + 1); f++) {
			uint32_t before = pl->displayed;

			display_frame();
			if (pl->displayed != before)
				shown[pl->displayed - 1] = rf_peek32(0xb8808164);
		}
		CHECK_EQ(pl->displayed, 2u * (play + 1));
		CHECK_EQ(shown[2 * play], pl->dpb.f[play ? 2 : 0].y);
		CHECK_EQ(shown[2 * play + 1], pl->dpb.f[play ? 0 : 1].y);
		CHECK_EQ(rf_peek32(0xb880816c), shown[2 * play + 1] + 0xe6000);
		CHECK_EQ(rf_peek32(0xb8808190) & 0x20a24103u, 0x20a24102u & 0x20a24103u);
		CHECK_EQ(pl->displayed, 2u * (play + 1));
		CHECK_EQ(eos(ops, fd), 0);			/* no EOS queued */
	}
	CHECK_EQ(pl->decode_error, 0);

	/* finite stream: EOS header, decoder drains, CHECK_EOS completes */
	CHECK_EQ(WRITE(eos_hdr, 16), 16);
	CHECK_EQ(eos(ops, fd), 0);		/* queued, not yet taken */
	drive();
	CHECK_EQ(pl->packet_eos, 1);
	CHECK_EQ(eos(ops, fd), 1);		/* first picture shown, queue empty */

	CHECK_EQ(IO(VIDDEC_RLS, &rls), 0);
	display_frame();			/* window off applied */
	CHECK_EQ(rf_peek32(0xb8808190) & (1u << 21), 0);
	CHECK(cr_h264_instance() == NULL);
	CHECK_EQ(h264_host_live(), 0);
	CHECK_EQ(cr_vid_session_state(fd->f_priv), 1);		/* stopped */
	CHECK_EQ(ops->close(fd), 0);
	rf_hook = NULL;
	cr_vid_plugins = NULL;
	cr_vid_nplugins = 0;
}
