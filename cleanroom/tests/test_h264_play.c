// SPDX-License-Identifier: GPL-2.0-only
/*
 * The boot fixture through the plugin entry: create, start, two plays of
 * IDR, P and the terminal AUD, VE completion from the register model,
 * frames taken at modeled vblanks, retirement, EOS drain and release.
 */
#include <errno.h>
#include <string.h>
#include "h264dec.h"
#include "cr_vdec.h"
#include <hcuapi/viddec.h>
#include <hcuapi/vidmp.h>
#include <hcuapi/avsync.h>
#include "harness/test.h"
#include "harness/regfile.h"
#include "harness/h264_host.h"
#include "viddec_vectors.h"

struct cr_sysdts_words { uint32_t w[16]; };
struct cr_sysdts_words g_sysdts = { .w = {
	[8] = 3, [9] = 0xf000, [10] = 0x10000, [11] = 0x80000, [12] = 0x31fc000,
} };

/* display side (libviddrv) as seen by the plugin */
static int dis_dev;
static struct cr_dis_source src;
static unsigned int win_modes;
void *hc_dev_get_by_type(void *start, uint32_t class)
{
	CHECK(start == NULL);
	CHECK_EQ(class, 0x01030000);
	return &dis_dev;
}

int hc_dis_win_mode(void *dev, uint8_t mode, void *mp, void *pip)
{
	CHECK(dev == &dis_dev);
	CHECK_EQ(mode, 1);
	CHECK(mp == pip);
	src = *(const struct cr_dis_source *)mp;
	win_modes++;
	return 0;
}

uint32_t avsync_ms_to_stc_tick(enum AVSYNC_STCID id, uint32_t ms)
{
	CHECK_EQ(id, 0);
	return ms * 45;
}

extern int cr_h264_no_task;
struct h264_player *cr_h264_instance(void);

/* Input records as the framework hands them over: header, then body. */
static struct {
	const uint8_t *rec[16];
	uint32_t len[16];
	unsigned int n, next;
} in;

static void push(const void *p, uint32_t len)
{
	in.rec[in.n] = p;
	in.len[in.n++] = len;
}

static int read_rec(void *input, void *dst, size_t len)
{
	CHECK(input == &in);
	if (in.next == in.n)
		return -EAGAIN;
	CHECK_EQ(len, in.len[in.next]);
	if (len != in.len[in.next])
		return -EINVAL;
	memcpy(dst, in.rec[in.next++], len);
	return (int)len;
}

struct qrec {
	uint32_t reg, op, be, val;
};

static unsigned int records(const struct h264_q *q, struct qrec *out, unsigned int max)
{
	unsigned int i, n = q->used / 8;

	for (i = 0; i < n && i < max; i++) {
		const uint8_t *r = q->buf + 8 * i;
		out[i].val = r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 |
			     (uint32_t)r[3] << 24;
		out[i].be = r[4] & 15;
		out[i].reg = (uint32_t)(r[6] & 15) << 12 | (uint32_t)r[5] << 4 | r[4] >> 4;
		out[i].op = r[6] >> 4;
	}
	return n;
}

static uint32_t find(const struct qrec *r, unsigned int n, uint32_t reg, unsigned int nth)
{
	for (unsigned int i = 0; i < n; i++)
		if (r[i].reg == reg && r[i].op == 1 && nth-- == 0)
			return r[i].val;
	return 0xdeadbeef;
}

static uint8_t eos_hdr[16] = { [11] = 0x80 };
static uint8_t q_seen[2][64 * 8];
static unsigned int q_len[2];

/* Run the worker until it waits for input; finish every queue it starts. */
static unsigned int run(struct h264_player *pl, unsigned int *kicks)
{
	unsigned int steps = 0;

	for (;;) {
		int r = h264_player_step(pl);

		CHECK(++steps < 1000);
		if (steps >= 1000)
			return steps;
		if (r == H264_STEP_VE) {
			if (*kicks < 2) {
				memcpy(q_seen[*kicks], pl->q.buf, pl->q.used);
				q_len[*kicks] = pl->q.used;
			}
			CHECK_EQ(rf_peek32(0xb88020c0), (pl->ve.queue_phys & 0x0fffff00u) | 0x10000000u);
			CHECK_EQ(rf_peek32(0xb88020c4) & 0xffff, pl->q.used / 8);
			(*kicks)++;
			CHECK_EQ(h264_host.ve_starts, *kicks);
			CHECK_EQ(h264_player_step(pl), H264_STEP_VE);	/* still running */
			h264_host_ve_finish(1, 3600);
			h264_player_irq(pl);
			CHECK_EQ(rf_peek32(0xb88020cc), 0);		/* acknowledged */
			CHECK_EQ(rf_peek32(0xb88020c0), 0);
			continue;
		}
		if (r != H264_STEP_PROGRESS) {
			CHECK_EQ(r, H264_STEP_IDLE);
			return steps;
		}
	}
}

/* A display fetch of the modeled main layer. */
static int fetch(struct cr_dis_frame *f)
{
	memset(f, 0x5a, sizeof(*f));
	if (src.release)
		CHECK_EQ(src.release(src.handle, 0), 0);
	return src.request ? src.request(src.handle, f) == 0 : 0;
}

extern uint32_t status_tick;

void test_h264_play(void)
{
	struct video_config cfg;
	struct cr_vdec_create c;
	struct vdec_decore_status st;
	struct h264_player *pl;
	struct cr_dis_frame o;
	struct qrec r[80];
	unsigned int kicks = 0, n, i;
	uint32_t y[4];

	rf_reset();
	h264_host_reset();
	h264_host_ve_attach();
	cr_h264_no_task = 1;
	status_tick = UINT32_MAX;	/* frame PTS ticks, converted back */
	memset(&in, 0, sizeof(in));
	memset(&cfg, 0, sizeof(cfg));
	cfg.codec_id = 27;
	cfg.decode_mode = VDEC_WORK_MODE_KSHM;
	cfg.frame_rate = 25000;
	cfg.pic_width = 1280;
	cfg.pic_height = 720;
	memset(&c, 0, sizeof(c));
	c.cfg = &cfg;
	c.read = read_rec;
	c.input = &in;

	CHECK_EQ(h264_decore(NULL, 2, (void *)1, 0), 3);	/* no instance */
	win_modes = 0;
	CHECK_EQ(h264_decore(NULL, 0, NULL, &c), 0);
	CHECK_EQ(h264_decore(NULL, 0, NULL, &c), -16);		/* one instance */
	pl = cr_h264_instance();
	CHECK(pl != NULL);
	if (!pl)
		return;
	/* one pool (playback 1.2), IRQ 9 unmasked with a word access and
	 * installed, VE enabled, the main-layer source registered */
	CHECK_EQ(h264_host.nalloc, 1);
	CHECK_EQ(h264_host.alloc[0].size, 0x329b000);
	CHECK_EQ(h264_host.alloc[0].align, 256);
	CHECK_EQ(pl->ve.queue_phys, h264_host.alloc[0].phys + 0x80000);
	CHECK_EQ(pl->nei_phys, h264_host.alloc[0].phys + 0x90000);
	CHECK_EQ(h264_host.irq, 9);
	CHECK_EQ(rf_peek32(0xb8802000), 1);
	CHECK_EQ(rf_peek32(0xb8800028) & 2, 2);
	CHECK_EQ(win_modes, 1);
	CHECK(src.handle == pl && src.request && src.release);
	CHECK_EQ(fetch(&o), 0);				/* nothing decoded */
	CHECK_EQ(h264_decore(NULL, 2, (void *)1, 0), 0);	/* INIT pause */
	CHECK_EQ(h264_player_step(pl), H264_STEP_PAUSED);
	CHECK_EQ(h264_decore(NULL, 2, 0, 0), 0);		/* START */

	for (int play = 0; play < 2; play++) {
		size_t off = 0;
		static const uint32_t sizes[] = {2776, 17, 5};
		unsigned int before = kicks;

		for (i = 0; i < 3; i++) {
			push(raw_headers + 16 * i, 16);
			push(i == 2 ? raw_tail : raw_clip + off, sizes[i]);
			off += sizes[i];
		}
		run(pl, &kicks);
		CHECK_EQ(kicks - before, 2);
		CHECK_EQ(pl->decoded, 2u * (play + 1));
		CHECK_EQ(pl->decode_error, 0);
		/* both pictures are in the main queue in decode order */
		CHECK_EQ(pl->dq_len, 2);
		for (i = 0; i < 2; i++) {
			CHECK_EQ(fetch(&o), 1);
			CHECK_EQ(o.width, 1280);
			CHECK_EQ(o.height, 720);
			CHECK_EQ(o.stride, 80);
			CHECK_EQ(o.tile_mode, 1);
			CHECK_EQ(o.frame_rate, 25000);
			CHECK_EQ(o.c - o.y, 0xe6000);
			CHECK_EQ(pl->last_pts, 40 * 45 * i);
			y[2 * play + i] = o.y;
		}
		CHECK_EQ(fetch(&o), 0);		/* starved: last frame stays */
		CHECK_EQ(pl->displayed, 2u * (play + 1));
		if (play == 0) {
			/* DPB 3 (VUI max_dec_frame_buffering) + 3 extra + 3:
			 * 9 frame buffers ending at the pool end */
			CHECK_EQ(h264_host.nalloc, 1);
			CHECK_EQ(pl->dpb.count, 9);
			CHECK_EQ(pl->dpb.size, 3);
			for (i = 0; i < 9; i++)
				CHECK_EQ(pl->dpb.f[i].y, pl->pool_phys + 0x264d000 + i * 0x15e000);
			CHECK_EQ(pl->col_phys, pl->pool_phys + 0x1ebf800);
			n = records((const struct h264_q *)&(struct h264_q){q_seen[0], 0, q_len[0], 0, 0}, r, 80);
			CHECK_EQ(n, 36 + 32);
			for (i = 0; i < 9; i++) {
				CHECK_EQ(r[4 * i].val, 0x80000003u | i << 8);
				CHECK_EQ(r[4 * i + 1].val, pl->dpb.f[i].y);
				CHECK_EQ(r[4 * i + 3].val, pl->dpb.f[i].c);
			}
			CHECK_EQ(find(r + 36, n - 36, 0x2200, 0), 0x03ed4f2c);
			CHECK_EQ(find(r + 36, n - 36, 0x2208, 0), 0x00001220);
			/* QP 26 - 3 - 11 = 12 in the fixture */
			CHECK_EQ(find(r + 36, n - 36, 0x221c, 0), 0x003e3e0c);
			CHECK_EQ(find(r + 36, n - 36, 0x2280, 0), 0x00506000);
			CHECK_EQ(find(r + 36, n - 36, 0x224c, 0), 0);	/* CUR_SLOT */
			CHECK_EQ(find(r + 36, n - 36, 0x2234, 0), 412);
			CHECK_EQ(find(r + 36, n - 36, 0x2238, 0), 21794);
			CHECK_EQ(find(r + 36, n - 36, 0x2230, 0),
				 0x70000000u | (pl->vbv_phys & 0x0fffff00u));
			CHECK_EQ(find(r + 36, n - 36, 0x223c, 0), pl->vbv_phys + 0xa00);
			CHECK_EQ(find(r + 36, n - 36, 0x2250, 0), pl->pool_phys + 0x1ebf800);
			CHECK_EQ(find(r + 36, n - 36, 0x2254, 0), pl->pool_phys + 0x90000);
			n = records((const struct h264_q *)&(struct h264_q){q_seen[1], 0, q_len[1], 0, 0}, r, 80);
			CHECK_EQ(n, 43);
			CHECK_EQ(find(r, n, 0x224c, 0), 1);		/* P in slot 1 */
			CHECK_EQ(find(r, n, 0x2240, 0), 0x80000000);	/* ref slot 0 */
			CHECK_EQ(find(r, n, 0x2234, 0), 107);
			CHECK_EQ(find(r, n, 0x2238, 0), 23);
			/* the P packet sits after the IDR packet in the VBV */
			CHECK_EQ(find(r, n, 0x2230, 0), 0x70000000u |
				 ((pl->vbv_phys + 0xc00) & 0x0fffff00u));
		}
	}
	/* Second play: IDR and P reuse buffers off screen; the frame on screen
	 * (play 1's P, buffer 1) is not overwritten. */
	CHECK_EQ(y[0], pl->dpb.f[0].y);
	CHECK_EQ(y[1], pl->dpb.f[1].y);
	CHECK(y[2] != y[1]);
	CHECK(y[3] != y[2]);
	CHECK_EQ(h264_host.nalloc, 1);			/* no reallocation */

	memset(&st, 0, sizeof(st));
	CHECK_EQ(h264_decore(NULL, 7, &st, NULL), 0);
	CHECK_EQ(st.frames_decoded, 4);
	CHECK_EQ(st.frames_displayed, 4);
	CHECK_EQ(st.first_pic_showed, 1);
	CHECK_EQ(st.first_header_got, 1);
	CHECK_EQ(st.get_pkt_eos, 0);
	CHECK_EQ(st.pic_width, 1280);
	CHECK_EQ(st.decode_status, 1);
	CHECK_EQ(st.top_field_first, 0);
	CHECK_EQ(st.frame_last_pts, 40);

	/* EOS: nothing pending, the drain completes at once */
	push(eos_hdr, 16);
	run(pl, &kicks);
	CHECK_EQ(h264_decore(NULL, 7, &st, NULL), 0);
	CHECK_EQ(st.get_pkt_eos, 1);

	/* PAUSE holds the worker; release frees every allocation */
	CHECK_EQ(h264_decore(NULL, 2, (void *)1, (void *)1), 0);
	CHECK_EQ(h264_player_step(pl), H264_STEP_PAUSED);
	CHECK_EQ(h264_decore(NULL, 1, NULL, NULL), 0);
	CHECK(cr_h264_instance() == NULL);
	CHECK_EQ(h264_host_live(), 0);
	CHECK(h264_host.isr == NULL);
	CHECK_EQ(h264_host.irq_depth, 0);
	CHECK_EQ(win_modes, 2);				/* zero record */
	CHECK(src.request == NULL && src.handle == NULL);
	CHECK_EQ(h264_decore(NULL, 1, NULL, NULL), 3);
	rf_hook = NULL;
}

static struct h264_player *start(struct video_config *cfg, struct cr_vdec_create *c)
{
	rf_reset();
	rf_log_clear();
	h264_host_reset();
	h264_host_ve_attach();
	memset(&in, 0, sizeof(in));
	memset(cfg, 0, sizeof(*cfg));
	cfg->codec_id = 27;
	cfg->decode_mode = VDEC_WORK_MODE_KSHM;
	cfg->frame_rate = 25000;
	cfg->pic_width = 1280;
	cfg->pic_height = 720;
	memset(c, 0, sizeof(*c));
	c->cfg = cfg;
	c->read = read_rec;
	c->input = &in;
	if (h264_decore(NULL, 0, NULL, c))
		return NULL;
	CHECK_EQ(h264_decore(NULL, 2, 0, 0), 0);
	return cr_h264_instance();
}

/* Step until the worker starts a queue or waits for input. */
static int until_ve(struct h264_player *pl)
{
	for (unsigned int i = 0; i < 100; i++) {
		int r = h264_player_step(pl);
		if (r != H264_STEP_PROGRESS)
			return r;
	}
	return -1;
}

void test_h264_play_errors(void)
{
	struct video_config cfg;
	struct cr_vdec_create c;
	struct vdec_decore_status st;
	struct h264_player *pl;
	struct cr_dis_frame o;
	size_t i, n;

	cr_h264_no_task = 1;
	status_tick = UINT32_MAX;

	/* CREATE allocation failure: 5, nothing left behind */
	rf_reset();
	h264_host_reset();
	h264_host.fail_alloc = 1;		/* the pool */
	memset(&cfg, 0, sizeof(cfg));
	memset(&c, 0, sizeof(c));
	c.cfg = &cfg;
	c.read = read_rec;
	c.input = &in;
	CHECK_EQ(h264_decore(NULL, 0, NULL, &c), 5);
	CHECK(cr_h264_instance() == NULL);
	CHECK_EQ(h264_host_live(), 0);
	CHECK(h264_host.isr == NULL);

	/* a failed picture: error bit set, MBA read, reset pulse A, the frame
	 * is counted as decoded with an error and is not shown */
	pl = start(&cfg, &c);
	CHECK(pl != NULL);
	if (!pl)
		return;
	push(raw_headers, 16);
	push(raw_clip, 2776);
	push(raw_headers + 16, 16);
	push(raw_clip + 2776, 17);
	CHECK_EQ(until_ve(pl), H264_STEP_VE);	/* IDR started by the P's AUD */
	h264_host.ve_mba = 0x00050011;		/* MBA row 17 */
	rf_log_clear();
	/* CTRL_STATE := 7 clears status bits 0-2 before they are read (W1C
	 * model, as the vectors): too few macroblocks fail the picture */
	h264_host_ve_finish(3, 1700);
	h264_player_irq(pl);
	CHECK_EQ(h264_player_step(pl), H264_STEP_PROGRESS);
	n = rf_log_count();
	/* ISR: status, CTRL off, CTRL_STATE := 7, ack, state, 16-bit MB
	 * count, 8-bit MBA row; then pulse A (byte 2, byte 0 of SYS +0x80),
	 * byte unmask, idle check, enable */
	{
		static const struct { int w; unsigned int width; uint32_t a, v; } want[] = {
			{0, 4, 0xb88020cc, 1}, {1, 4, 0xb88020c0, 0}, {1, 4, 0xb8802288, 7},
			{1, 4, 0xb88020cc, 1}, {0, 4, 0xb8802288, 0}, {0, 2, 0xb880228c, 1700},
			{0, 1, 0xb8802290, 0x11}, {1, 1, 0xb8800080, 2},
			{1, 1, 0xb8800080, 0}, {0, 1, 0xb8800028, 2}, {1, 1, 0xb8800028, 2},
			{0, 4, 0xb8802288, 0}, {1, 4, 0xb8802000, 1},
		};
		CHECK_EQ(n, sizeof(want) / sizeof(want[0]));
		for (i = 0; i < n && i < sizeof(want) / sizeof(want[0]); i++) {
			const struct rf_access *a = rf_log(i);
			CHECK_EQ(a->write, want[i].w);
			CHECK_EQ(a->width, want[i].width);
			CHECK_EQ(a->addr, want[i].a);
			CHECK_EQ(a->val, want[i].v);
		}
	}
	CHECK_EQ(pl->decode_error, 1);
	CHECK_EQ(pl->ve.mba_y, 0x11);
	h264_host.ve_mba = 0;
	CHECK_EQ(pl->decoded, 1);
	CHECK_EQ(pl->dq_len, 0);		/* errored IDR withheld */

	/* the P picture then fails by timeout (no interrupt) */
	CHECK_EQ(until_ve(pl), H264_STEP_IDLE);	/* P waits for the next AUD */
	push(raw_headers + 32, 16);
	push(raw_tail, 5);
	CHECK_EQ(until_ve(pl), H264_STEP_VE);
	h264_player_ve_timeout(pl);
	CHECK_EQ(rf_peek32(0xb88020c0), 0);
	CHECK_EQ(pl->decode_error, 2);
	CHECK_EQ(pl->pic_running, 0);
	CHECK_EQ(until_ve(pl), H264_STEP_IDLE);
	CHECK_EQ(h264_decore(NULL, 7, &st, NULL), 0);
	CHECK_EQ(st.decode_error, 2);
	CHECK_EQ(st.frames_decoded, 2);
	CHECK_EQ(st.first_pic_showed, 0);
	CHECK_EQ(h264_decore(NULL, 1, NULL, NULL), 0);
	CHECK_EQ(h264_host_live(), 0);

	/* EOS with the P picture still open: its queue runs first, then the
	 * DPB drains */
	pl = start(&cfg, &c);
	CHECK(pl != NULL);
	if (!pl)
		return;
	push(raw_headers, 16);
	push(raw_clip, 2776);
	push(raw_headers + 16, 16);
	push(raw_clip + 2776, 17);
	push(eos_hdr, 16);
	for (unsigned int k = 0; k < 2; k++) {
		CHECK_EQ(until_ve(pl), H264_STEP_VE);
		h264_host_ve_finish(1, 3600);
		h264_player_irq(pl);
	}
	CHECK_EQ(until_ve(pl), H264_STEP_IDLE);
	CHECK_EQ(pl->decoded, 2);
	CHECK_EQ(pl->packet_eos, 1);
	CHECK_EQ(pl->dq_len, 2);
	CHECK_EQ(h264_decore(NULL, 7, &st, NULL), 0);
	CHECK_EQ(st.get_pkt_eos, 0);		/* two frames still queued */
	CHECK_EQ(fetch(&o), 1);
	CHECK_EQ(fetch(&o), 1);
	CHECK_EQ(h264_decore(NULL, 7, &st, NULL), 0);
	CHECK_EQ(st.get_pkt_eos, 1);

	/* display pause holds the queue; release stops the VE (busy wait,
	 * pulse A) */
	push(raw_headers, 16);
	push(raw_clip, 2776);
	CHECK_EQ(h264_decore(NULL, 2, (void *)-1, (void *)1), 0);
	CHECK_EQ(pl->paused, 0);		/* -1 keeps the decode state */
	CHECK_EQ(pl->display_paused, 1);
	CHECK_EQ(fetch(&o), 0);
	rf_log_clear();
	CHECK_EQ(h264_decore(NULL, 1, NULL, NULL), 0);
	{
		static const struct { int w; unsigned int width; uint32_t a, v; } stop[] = {
			{0, 4, 0xb8802288, 0}, {0, 4, 0xb8802288, 0}, {1, 1, 0xb8800080, 2},
			{1, 1, 0xb8800080, 0}, {0, 1, 0xb8800028, 2}, {1, 1, 0xb8800028, 2},
			{0, 4, 0xb8802288, 0}, {1, 4, 0xb8802000, 1},
		};
		CHECK_EQ(rf_log_count(), sizeof(stop) / sizeof(stop[0]));
		for (i = 0; i < rf_log_count() && i < sizeof(stop) / sizeof(stop[0]); i++) {
			CHECK_EQ(rf_log(i)->write, stop[i].w);
			CHECK_EQ(rf_log(i)->width, stop[i].width);
			CHECK_EQ(rf_log(i)->addr, stop[i].a);
			CHECK_EQ(rf_log(i)->val, stop[i].v);
		}
	}
	CHECK_EQ(h264_host_live(), 0);
	CHECK(h264_host.isr == NULL);
	CHECK_EQ(h264_host.irq_depth, 0);
	rf_hook = NULL;
}
