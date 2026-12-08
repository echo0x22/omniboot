// SPDX-License-Identifier: GPL-2.0-only
/*
 * The schedules of specs/libviddrv/vectors/h264-boot-playback.json on the
 * clean-room stack: loader requests through /dev/viddec and /dev/dis, the
 * FIFO, the plugin backend, the H.264 instance, the VE model (completion
 * one tick after the kick) and the DE interrupt (vblank, then line-meet 0,
 * every 16 ticks from tick 18, parity toggling), with the worker run to
 * its next wait every tick. Each variant writes a trace in the vectors'
 * event vocabulary; h264_playback_compare.py compares the two.
 */
#include "vid_stream.h"
#include "vid_dev.h"
#include "cr_vdec.h"
#include "h264dec.h"
#undef printf
#include "harness/test.h"
#include "harness/regfile.h"
#include "harness/h264_host.h"
#include <hcuapi/vidmp.h>
#include "h264_playback_steps.h"

#ifndef TRACE_DIR
#define TRACE_DIR "build"
#endif

extern const struct pvdec_plugin *cr_vid_plugins;
extern unsigned int cr_vid_nplugins;
extern int cr_h264_no_task;
struct h264_player *cr_h264_instance(void);
void cr_vid_de_isr(void);
void *cr_vid_slot(int k);
void vid_test_boot(void);
void vid_test_pq_start(void);
const struct file_operations *vid_test_fops(const char *path);

static FILE *tr;
static uint32_t now, ve_kick_t;
static int ve_pending;
static unsigned int kicks;

static uint32_t phys_of(const void *p)
{
	return (uint32_t)(uintptr_t)p & 0x1fffffffu;
}

/* Symbolic value: inside the decoder pool, the coefficient table or the
 * VC buffer (the roles the vectors name A8, B14, B5). */
static void value(char *s, size_t n, uint32_t v)
{
	struct h264_player *pl = cr_h264_instance();
	static uint32_t pool, pool_size;
	uint32_t coef = phys_of(cr_vid_slot(4)), vc = phys_of(cr_vid_slot(0));

	if (pl) {
		pool = pl->pool_phys;
		pool_size = pl->pool_size;
	}
	/* host pointers masked to 29 bits can alias: the exact table address
	 * first, then the pool range */
	if (v == coef)
		snprintf(s, n, "COEF");
	else if (pool && v >= pool && v - pool < pool_size)
		snprintf(s, n, "P+0x%x", v - pool);
	else if (v >= vc && v - vc < 1695744u)
		snprintf(s, n, "VC+0x%x", v - vc);
	else
		snprintf(s, n, "0x%08x", v);
}

/* An address value with its flag bits above bit 27, as "P+0x..|0x7..".
 * reg is the register it is written to (0 for VE queue records): host
 * pointers masked to 29 bits can alias across buffers, so the buffer the
 * register holds is tried first (VC+0x020/0x024: VC buffer, +0x1E4: table). */
static void address(char *s, size_t n, uint32_t v, uint32_t reg)
{
	uint32_t vc = phys_of(cr_vid_slot(0)), coef = phys_of(cr_vid_slot(4));
	uint32_t p = v & 0x1fffffffu;
	size_t l;

	/* host pointers of the display buffers may have bit 28 set */
	if ((reg == 0x18809020u || reg == 0x18809024u) && p >= vc && p - vc < 1695744u) {
		snprintf(s, n, "VC+0x%x", p - vc);
		return;
	}
	if (reg == 0x188081e4u && p == coef) {
		snprintf(s, n, "COEF");
		return;
	}
	if (p == coef || (p >= vc && p - vc < 1695744u)) {
		value(s, n, p);
		return;
	}
	value(s, n, v & 0x0fffffffu);
	l = strlen(s);
	if ((v & 0xf0000000u) && l < n)
		snprintf(s + l, n - l, "|0x%08x", v & 0xf0000000u);
}

/* Registers that hold addresses (the only values the vectors symbolise). */
static int address_reg(uint32_t a)
{
	return (a >= 0x18808160u && a <= 0x18808170u) || a == 0x188081e4u ||
	       a == 0x18809020u || a == 0x18809024u || a == 0x188020c0u ||
	       a == 0x18802430u || a == 0x18802434u;	/* scaler copy (rotation) */
}

/* Register accesses since the last flush, in the given context. The
 * chip-id reads of the display accessors are left out, as in the vectors. */
static void flush(const char *ctx)
{
	char v[32];

	for (size_t i = 0; i < rf_log_count(); i++) {
		const struct rf_access *a = rf_log(i);
		uint32_t addr = (uint32_t)a->addr & 0x1fffffffu;

		if (!a->write && addr == 0x18800000u)
			continue;
		if (address_reg(addr))
			address(v, sizeof(v), a->val, addr);
		else
			snprintf(v, sizeof(v), "0x%08x", a->val);
		fprintf(tr, "{\"t\": %u, \"ctx\": \"%s\", \"k\": \"%c\", \"a\": \"0x%08x\", "
			"\"w\": %u, \"v\": \"%s\"}\n", now, ctx, a->write ? 'W' : 'R',
			addr, a->width, v);
	}
	rf_log_clear();
}

static void queue_event(struct h264_player *pl)
{
	char v[32];
	uint32_t sub = 0;

	fprintf(tr, "{\"t\": %u, \"ctx\": \"AVC\", \"k\": \"queue\", \"n\": %u, "
		"\"slot\": %u, \"pkt\": \"P+0x%x\", \"records\": [", now, pl->q.used / 8,
		pl->dpb.f[pl->dpb.cur].slot, pl->pkt_off);
	for (unsigned int i = 0; i < pl->q.used / 8; i++) {
		const uint8_t *r = pl->q.buf + 8 * i;
		uint32_t val = r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 |
			       (uint32_t)r[3] << 24;
		uint32_t reg = (uint32_t)(r[6] & 15) << 12 | (uint32_t)r[5] << 4 | r[4] >> 4;

		/* addresses: window registers, MBCOL/MBNEIGH, STORAGE_DATA
		 * after an address sub-index (3 Y, 4 C) */
		if (reg == 0x2230 || reg == 0x223c || reg == 0x2250 || reg == 0x2254 ||
		    (reg == 0x2248 && (sub == 3 || sub == 4)))
			address(v, sizeof(v), val, 0);
		else
			snprintf(v, sizeof(v), "0x%08x", val);
		if (reg == 0x2244)
			sub = val & 7;
		fprintf(tr, "%s[\"%04x\", %u, %u, \"%s\"]", i ? ", " : "", reg, r[6] >> 4,
			r[4] & 15, v);
	}
	fprintf(tr, "]}\n");
}

static void worker(void)
{
	struct h264_player *pl = cr_h264_instance();

	for (unsigned int guard = 0; pl && guard < 1000; guard++) {
		int r;

		if (pl->pic_running && !pl->ve.done)
			break;
		r = h264_player_step(pl);
		if (r == H264_STEP_VE && !ve_pending) {
			flush("AVC");
			queue_event(pl);
			ve_pending = 1;
			ve_kick_t = now;
			kicks++;
			break;
		}
		if (r != H264_STEP_PROGRESS)
			break;
	}
	flush("AVC");
}

static void de_frame(uint32_t status, const char *why)
{
	fprintf(tr, "{\"t\": %u, \"ctx\": \"isr:10\", \"k\": \"irq\", \"irq\": 10, "
		"\"why\": \"%s\"}\n", now, why);
	rf_poke32(0xb8808004u, status);
	rf_log_clear();
	cr_vid_de_isr();
	flush("isr:10");
	fprintf(tr, "{\"t\": %u, \"ctx\": \"harness\", \"k\": \"irq-end\", \"irq\": 10}\n", now);
}

static void tick(int trace)
{
	if (ve_pending && now >= ve_kick_t + 1) {
		struct h264_player *pl = cr_h264_instance();

		fprintf(tr, "{\"t\": %u, \"ctx\": \"isr:9\", \"k\": \"irq\", \"irq\": 9, "
			"\"why\": \"ve-complete\"}\n", now);
		h264_host_ve_finish(1, 3600);
		rf_log_clear();
		if (pl)
			h264_player_irq(pl);
		flush("isr:9");
		ve_pending = 0;
	}
	if (now >= 18 && (now - 18) % 16 == 0) {
		uint32_t parity = ((now - 18) / 16) % 2 ? 0 : 1u << 19;

		de_frame(0x414u | parity, "de-vblank");
		de_frame(0x1014u | parity, "de-line-meet-0");
	}
	worker();
	(void)trace;
}

static void advance(uint32_t t)
{
	while (now < t) {
		now++;
		tick(1);
	}
}

static void probe(unsigned int n)
{
	struct vdec_decore_status st;
	int rc;

	memset(&st, 0, sizeof(st));
	rc = h264_decore(NULL, 7, &st, NULL);
	fprintf(tr, "{\"t\": %u, \"k\": \"status\", \"n\": %u, \"record\": {\"return\": %d, "
		"\"decode_status\": %u, \"width\": %u, \"height\": %u, \"sar_w\": %u, "
		"\"sar_h\": %u, \"frame_rate\": %u, \"interlaced\": %d, "
		"\"top_field_first\": %d, \"first_header\": %d, \"first_picture_shown\": %d, "
		"\"frames_decoded\": %u, \"frames_displayed\": %u, \"last_pts_ms\": %lld, "
		"\"decode_error\": %u, \"output_mode\": %u, \"packet_eos\": %u}}\n",
		now, n, rc, st.decode_status, st.pic_width, st.pic_height, st.sar_width,
		st.sar_height, st.frame_rate, st.interlaced_frame, st.top_field_first,
		st.first_header_got, st.first_pic_showed, st.frames_decoded,
		st.frames_displayed, (long long)st.frame_last_pts, st.decode_error,
		st.output_mode, st.get_pkt_eos);
}

/* t_rotated: the VF320's /hcrtos/rotate (180 + left-right) given as
 * 1 = INIT fields with rotate_by_cfg, 2 = INIT fields only, 3 = INIT fields
 * and every packet header, as the loader passes it (playback spec 10.1) */
static int rot_test;

static void config(struct video_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->codec_id = HC_AVCODEC_ID_H264;
	cfg->decode_mode = VDEC_WORK_MODE_KSHM;
	cfg->rotate_enable = 1;
	cfg->frame_rate = 25000;
	cfg->pic_width = 1280;
	cfg->pic_height = 720;
	cfg->pixel_aspect_x = cfg->pixel_aspect_y = 1;
	cfg->quick_mode = 3;
	cfg->kshm_size = 0x200000;
	if (rot_test) {
		cfg->rotate_by_cfg = rot_test == 1;
		cfg->rotate_type = ROTATE_TYPE_180;
		cfg->mirror_type = MIRROR_TYPE_LEFTRIGHT;
	}
}

static const struct file_operations *vd, *dis;
static struct file file;

/* Run variant v from boot through its steps; with stop_at_rls the steps end
 * before its first VIDDEC_RLS (the session is then still playing out), or
 * before the first step after tick stop_at_rls when that is above 1. */
static void run_steps(const struct hpv_variant *v, const char *path, int stop_at_rls)
{
	static const struct pvdec_plugin plug = { 0, h264_decore };
	struct video_config cfg;
	unsigned int i;

	tr = fopen(path, "w");
	CHECK(tr != NULL);
	if (!tr)
		return;
	memset(&file, 0, sizeof(file));
	/* boot: display init entries, PQ_START, idle to tick 42 untraced */
	vid_test_boot();
	vid_test_pq_start();
	dis = vid_test_fops("/dev/dis");
	vd = vid_test_fops("/dev/viddec");
	h264_host_reset();
	h264_host_ve_attach();
	cr_h264_no_task = 1;
	cr_vid_plugins = &plug;
	cr_vid_nplugins = 1;
	file.inode_priv = cr_vid_plugin_output();
	now = 18;		/* the PQ vblank above was the tick-18 frame */
	ve_pending = 0;
	kicks = 0;
	{
		FILE *keep = tr;
		tr = fopen("/dev/null", "w");
		advance(41);
		fclose(tr);
		tr = keep;
	}
	rf_log_clear();
	for (i = 0; i < v->n; i++) {
		const struct hpv_step *s = &v->steps[i];
		struct dis_win_onoff off = { DIS_TYPE_HD, DIS_LAYER_MAIN, false };
		vdec_rls_param_t rls = { s->a, s->b };
		int done = -1, rc = 0;

		if (stop_at_rls && (s->op == HS_RLS ||
				    (stop_at_rls > 1 && s->t > (uint32_t)stop_at_rls)))
			return;
		advance(s->t);
		switch (s->op) {
		case HS_DIS_OPEN:
		case HS_DIS_CLOSE:
			break;
		case HS_FREE_BACKUP:
			rc = dis->ioctl(NULL, (int)DIS_FREE_BACKUP_MP, DIS_TYPE_HD);
			break;
		case HS_BACKUP:
			rc = dis->ioctl(NULL, (int)DIS_BACKUP_MP, DIS_TYPE_HD);
			break;
		case HS_WIN_OFF:
			rc = dis->ioctl(NULL, (int)DIS_SET_WIN_ONOFF, (unsigned long)&off);
			break;
		case HS_OPEN:
			rc = vd->open(&file);
			break;
		case HS_CLOSE:
			rc = vd->close(&file);
			break;
		case HS_INIT:
			config(&cfg);
			rc = vd->ioctl(&file, (int)VIDDEC_INIT, (unsigned long)&cfg);
			break;
		case HS_START:
			rc = vd->ioctl(&file, (int)VIDDEC_START, 0);
			break;
		case HS_CHECK_EOS:
			rc = vd->ioctl(&file, (int)VIDDEC_CHECK_EOS, (unsigned long)&done);
			fprintf(tr, "{\"t\": %u, \"k\": \"api-out\", \"value\": %d}\n", now, done);
			CHECK_EQ(done, s->expect);
			break;
		case HS_RLS:
			rc = vd->ioctl(&file, (int)VIDDEC_RLS, (unsigned long)&rls);
			break;
		case HS_WRITE:
			if (rot_test == 3 && s->n == 16) {	/* AvPktHd 12, 14 */
				uint8_t h[16];

				memcpy(h, s->data, 16);
				h[12] = ROTATE_TYPE_180;
				h[13] = 0;
				h[14] = MIRROR_TYPE_LEFTRIGHT;
				h[15] = 0;
				rc = vd->write(&file, (const char *)h, 16) == 16 ? 0 : -1;
				break;
			}
			rc = vd->write(&file, (const char *)s->data, s->n) == (int)s->n ? 0 : -1;
			break;
		case HS_PROBE:
			flush("main");
			probe(s->a);
			continue;
		}
		CHECK_EQ(rc, 0);
		flush("main");
		if (s->op == HS_INIT || s->op == HS_RLS || s->op == HS_CLOSE)
			fprintf(tr, "{\"t\": %u, \"k\": \"alloc\", \"live\": %u, \"pool\": %u}\n",
				now, h264_host_live(),
				h264_host.nalloc ? h264_host.alloc[0].size : 0);
		worker();
	}
}

static void finish(void)
{
	if (tr)
		fclose(tr);
	tr = NULL;
	rf_hook = NULL;
	cr_vid_plugins = NULL;
	cr_vid_nplugins = 0;
}

static void run_variant(const struct hpv_variant *v)
{
	char path[128];

	snprintf(path, sizeof(path), TRACE_DIR "/h264-playback-%s.trace", v->name);
	run_steps(v, path, 0);
	if (!tr)
		return;
	advance(v->end);
	finish();
}

/*
 * The loader's own main-layer stores in its Linux hand-off
 * (showlogo_handoff_plane_show() of OmniBoot cmd/showlogo.c: a black 640x360
 * tile-mode-1 frame at 0x04B01000/0x04B3D000, scaled to 1280x720, coefficient
 * table at 0x04B00000; +0x194 bit 0 cleared, +0x190 layer on).
 */
#define LDE(o)	(0xb8808000u + (o))
static void loader_plane_show(void)
{
	uint32_t ctrl = rf_peek32(LDE(0x190));

	rf_poke32(LDE(0x190), ctrl | 1);
	rf_poke32(LDE(0x160), 0);
	rf_poke32(LDE(0x164), 0x04b01000u);
	rf_poke32(LDE(0x168), 0x04b01000u);
	rf_poke32(LDE(0x16c), 0x04b3d000u);
	rf_poke32(LDE(0x170), 0x04b3d000u);
	rf_poke32(LDE(0x178), (rf_peek32(LDE(0x178)) & 0xfe00ffffu) | 40u << 16);
	rf_poke32(LDE(0x1e0), 0);
	rf_poke32(LDE(0x194), rf_peek32(LDE(0x194)) & ~1u);
	rf_poke32(LDE(0x17c), 360u << 16 | 640u);
	rf_poke32(LDE(0x178), (rf_peek32(LDE(0x178)) & ~0x1ffu) | 40u);
	rf_poke32(LDE(0x180), 1279u);
	rf_poke32(LDE(0x184), 719u);
	rf_poke32(LDE(0x1e4), 0x04b00000u);
	ctrl &= ~(7u << 1 | 1u << 4 | 3u << 6 | 3u << 9 | 1u << 15 | 1u << 16 | 3u << 17 |
		  1u << 24 | 1u << 26 | 1u << 28);
	ctrl |= 1u << 1 | 1u << 14 | 1u << 17 | 1u << 21 | 1u << 29;
	rf_poke32(LDE(0x190), ctrl | 1);
	rf_poke32(LDE(0x190), ctrl & ~1u);
}

/*
 * +0x194 bit 0 after an outside writer cleared it (black-box run of the
 * original, 28 Nov): the line-meet interrupt sets bit 0 only on the
 * interrupt that follows a handed-over frame and otherwise writes back what
 * it read, with or without a registered source. So a writer that cleared
 * the bit (the loader's hand-off does) keeps it cleared.
 */
static void t_outside_writer(void)
{
	vdec_rls_param_t rls = { 0, 0 };
	char path[128];

	snprintf(path, sizeof(path), TRACE_DIR "/h264-handoff-steady.trace");
	run_steps(&hpv_variants[0], path, 1);		/* rls-00: ends playing out */
	if (!tr)
		return;
	advance(now + 32);
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 1);	/* the session's own value */
	rf_poke32(LDE(0x194), rf_peek32(LDE(0x194)) & ~1u);
	advance(now + 64);			/* four line-meets, fetches due */
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 0);
	CHECK_EQ(vd->ioctl(&file, (int)VIDDEC_RLS, (unsigned long)&rls), 0);
	advance(now + 48);			/* also after the release */
	rf_poke32(LDE(0x194), rf_peek32(LDE(0x194)) & ~1u);
	advance(now + 48);
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 0);
	CHECK_EQ(vd->close(&file), 0);
	finish();
}

/* showlogo_shutdown_for_linux(): plane show, VIDDEC_RLS 01 01, close,
 * DIS_FREE_BACKUP_MP, plane show again, 400 ms chime wait. With a line-meet
 * between the release and the second plane show (as on the device), the
 * hand-off frame stays: layer on, 0x04B01000 scanned, +0x194 bit 0 clear. */
static void t_linux_handoff(void)
{
	vdec_rls_param_t rls = { 1, 1 };
	char path[128];

	snprintf(path, sizeof(path), TRACE_DIR "/h264-handoff-linux-loader.trace");
	run_steps(&hpv_variants[0], path, 1);
	if (!tr)
		return;
	advance(now + 16);
	loader_plane_show();
	CHECK_EQ(vd->ioctl(&file, (int)VIDDEC_RLS, (unsigned long)&rls), 0);
	CHECK_EQ(vd->close(&file), 0);
	/* no backup was taken: the original's DIS_FREE_BACKUP_MP touches no
	 * register (black-box run, 28 Nov) */
	flush("main");
	CHECK_EQ(dis->ioctl(NULL, (int)DIS_FREE_BACKUP_MP, DIS_TYPE_HD), 0);
	CHECK_EQ(rf_log_count(), 0);
	advance(now + 20);			/* the release reaches the display */
	loader_plane_show();
	advance(now + 400);
	CHECK_EQ(rf_peek32(LDE(0x190)) >> 21 & 1, 1);
	CHECK_EQ(rf_peek32(LDE(0x164)), 0x04b01000u);
	CHECK_EQ(rf_peek32(LDE(0x16c)), 0x04b3d000u);
	CHECK_EQ(rf_peek32(LDE(0x1e4)), 0x04b00000u);
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 0);
	finish();
}

/* The same hand-off while the clip is still playing: right after the
 * frame of tick 210, without a line-meet before the second plane show. As
 * the original in the emulator (busy release, 28 Nov): the release's
 * interrupt (226) re-initialises the cadence and writes +0x194 back, the
 * next one (not due after a fetch that gave a frame) sets bit 0, the
 * pending window off clears the layer, the hand-off addresses stay. */
static void t_busy_handoff(void)
{
	vdec_rls_param_t rls = { 1, 1 };
	char path[128];

	snprintf(path, sizeof(path), TRACE_DIR "/h264-handoff-busy.trace");
	run_steps(&hpv_variants[0], path, 211);
	if (!tr)
		return;
	advance(211);
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 0);		/* frame of tick 210 */
	loader_plane_show();
	CHECK_EQ(vd->ioctl(&file, (int)VIDDEC_RLS, (unsigned long)&rls), 0);
	CHECK_EQ(vd->close(&file), 0);
	CHECK_EQ(dis->ioctl(NULL, (int)DIS_FREE_BACKUP_MP, DIS_TYPE_HD), 0);
	loader_plane_show();
	advance(226);
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 0);
	advance(242);
	CHECK_EQ(rf_peek32(LDE(0x194)) & 1, 1);
	advance(400);
	CHECK_EQ(rf_peek32(LDE(0x190)) >> 21 & 1, 0);
	CHECK_EQ(rf_peek32(LDE(0x164)), 0x04b01000u);
	finish();
}

/* Rotate 180 + left-right mirror (the VF320 DT /hcrtos/rotate): with a
 * copy, before every queue start the secondary scaler gets a copy address,
 * the width and orientation 0x18000000 (upside down), and the display scans
 * the copies, not the decoder's frame stores (playback spec 10.2-10.4).
 * want 0: no copy at all, every picture shown from its frame store. */
static void rotated_run(int mode, uint32_t want)
{
	vdec_rls_param_t rls = { 0, 0 };
	char path[128], line[512], copies[64][32], val[32], reg[16];
	size_t j, ncopies = 0, orient = 0, starts = 0, shown = 0, other = 0;
	FILE *f;

	snprintf(path, sizeof(path), TRACE_DIR "/h264-rotated%d.trace", mode);
	rot_test = mode;
	run_steps(&hpv_variants[0], path, 1);
	rot_test = 0;
	if (!tr)
		return;
	advance(now + 64);
	CHECK_EQ(vd->ioctl(&file, (int)VIDDEC_RLS, (unsigned long)&rls), 0);
	CHECK_EQ(vd->close(&file), 0);
	finish();
	f = fopen(path, "r");
	CHECK(f != NULL);
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		const char *pa = strstr(line, "\"a\": \""), *pv = strstr(line, "\"v\": \"");

		if (!strstr(line, "\"k\": \"W\"") || !pa || !pv ||
		    sscanf(pa + 6, "%15[^\"]", reg) != 1 || sscanf(pv + 6, "%31[^\"]", val) != 1)
			continue;
		if (!strcmp(reg, "0x18802430") && ncopies < 64)
			snprintf(copies[ncopies++], sizeof(copies[0]), "%s", val);
		if (!strcmp(reg, "0x18802400"))
			CHECK_EQ(strtoul(val, NULL, 16), 1280);
		if (!strcmp(reg, "0x18802404")) {
			CHECK_EQ(strtoul(val, NULL, 16), want);
			orient++;
		}
		if (!strcmp(reg, "0x188020c8"))
			starts++;
		if (!strcmp(reg, "0x18808164") && strcmp(val, "0x00000000")) {
			for (j = 0; j < ncopies && strcmp(copies[j], val); j++)
				;
			if (j < ncopies)
				shown++;
			else
				other++;
		}
	}
	fclose(f);
	CHECK(starts > 0);
	if (want) {
		CHECK_EQ(orient, starts);
		CHECK(shown > 0);
		CHECK_EQ(other, 0);
	} else {
		CHECK_EQ(orient, 0);
		CHECK_EQ(ncopies, 0);
		CHECK(other > 0);
	}
}

/* Orientation word per rotation/mirror (playback spec 10.2). Mirror 2
 * takes the spec's "may be fixed" form (word XOR 0x18000000, a real
 * top-to-bottom flip; the original adds nothing); 90/270 are not
 * supported and only their mirror part is kept. */
static void t_orientation(void)
{
	static const uint32_t want[4][3] = {
		{ 0, 0x10000000u, 0x18000000u },
		{ 0, 0x10000000u, 0x18000000u },
		{ 0x08000000u, 0x18000000u, 0x10000000u },
		{ 0, 0x10000000u, 0x18000000u },
	};
	uint32_t r, m;

	for (r = 0; r < 4; r++)
		for (m = 0; m < 3; m++)
			CHECK_EQ(h264_orientation(r, m), want[r][m]);
}

static void t_rotated(void)
{
	t_orientation();
	rotated_run(1, 0x18000000u);	/* rotate_by_cfg: the INIT fields */
	rotated_run(2, 0);		/* INIT alone makes no copy (10.1) */
	rotated_run(3, 0x18000000u);	/* the loader: INIT + every header */
}

void test_vid_playback(void)
{
	for (unsigned int i = 0; i < sizeof(hpv_variants) / sizeof(hpv_variants[0]); i++)
		run_variant(&hpv_variants[i]);
	t_outside_writer();
	t_linux_handoff();
	t_busy_handoff();
	t_rotated();
}
