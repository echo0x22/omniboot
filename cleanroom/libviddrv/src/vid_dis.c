// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/boot-path.md (sections
 * 1-3, 7, 9) and devices.md
 *
 * Display bring-up for the VF320 configuration only (tvtype 15,
 * 1280x720 progressive, dual output, no 4K DE, no CVBS/VGA): the register
 * sequences are the spec's normative vectors (replayed from generated
 * tables); /dev/dis implements the loader's DIS ioctls; the DE interrupt
 * applies window / zoom state and drives the VC write-back exactly as the
 * interrupt vectors show.  Any other configuration fails loudly: the
 * general display engine is not specified.
 */
#include "vid_sdk.h"
#include "vid_seq.h"
#include "vid_dev.h"
#include "cr_vdec.h"

#define DE_EN_VBLANK		(1u << 2)
#define DE_PEND_VBLANK		(1u << 10)	/* pending bit of enable 2 */
#define DE_PEND_LINEMEET	(1u << 12)	/* pending bit of enable 4 */
#define DE_FRAME_PARITY		(1u << 19)
#define MP_HOLD			(1u << 0)	/* HD+0x190 */
#define MP_ENABLE		(1u << 21)	/* HD+0x190 */
#define MP_TILE_SHIFT		1		/* HD+0x190 bits 3:1 */
#define MP_FETCH_FRAME		(1u << 17)	/* HD+0x190 bits 18:17 = 1 */
#define MP_LIMITED_RANGE	(1u << 14)
#define MP_TABLE_CSC		(1u << 29)
#define MP_REPEAT		(1u << 0)	/* HD+0x194 */
#define VC_HOLD			(1u << 30)	/* VC+0x000 */
#define SD_HOLD			(1u << 30)	/* SD+0x000 */
#define SD_ST_LINEMEET		(1u << 0)	/* SD+0x008 */
#define SD_ST_VBLANK		(1u << 1)
#define SD_LM_SHIFT		16		/* SD+0x00c bits 25:16 */
#define SD_LM_MASK		(0x3ffu << SD_LM_SHIFT)
#define SD_LM_TOP		28		/* top field start 23 + 5 (2.1) */
#define SD_LM_BOTTOM		291		/* bottom field start 286 + 5 */
#define VC_RUN			(1u << 0)	/* VC+0x004 */

#define VF320_TVTYPE		15
#define VF320_VC_FB_SIZE	1695744u
#define VF320_W			1280
#define VF320_H			720
#define VF320_HZ		60		/* tvtype 15 nominal rate */
#define VC_COEF_SLOT		2		/* second 1536-byte buffer */
#define COEF_SLOT		4		/* first 1792-byte table */
#define COEF_SLOT2		5
#define VC_HALF			0xcf000u	/* two capture halves */
#define VC_START_COUNT		5

/* the main-layer video source (specs/libviddrv_h264dec_playback.md 4) */
struct vid_mp {
	struct cr_dis_source src;
	volatile int on;		/* src valid */
	int refresh;			/* a source was (un)registered */
	int picture;			/* a frame was handed over since init */
	int src_shown;			/* ... by the registered source */
	int layer_on;			/* bit 21 as this driver last set it */
	int configured;			/* geometry programmed for w x h */
	int last_empty;			/* the last due fetch gave no frame */
	int had_src;			/* a source was registered since init */
	int backup;			/* DIS_BACKUP_MP taken, not yet freed */
	int init_left;			/* cadence (re)initialisations pending */
	uint32_t fetches, step, index, rate;
	uint16_t w, h;
};

struct vid_dis {
	struct dis_device *hd, *sd;
	struct tve_device *tve_hd, *tve_sd;
	struct vid_seq_ctx seq;
	uint32_t tvtype, progressive;
	int ready;
	int win_on, pending_win, pending_zoom, tvsys_changed, vc_running;
	int vc_count;			/* parity frames before VC service */
	unsigned int sd_lm;		/* SD line meet now programmed */
	uint8_t vc_busy[2];		/* capture halves handed to the SD side */
	struct dis_zoom zoom;
	struct vid_vblank_cb vblank;
	struct vid_mp mp;
};

static struct vid_dis vd;

/* ---- register helpers: the original reads the chip id twice after most
 * DE/VC accesses (its register accessors check the chip); reproduced so
 * that the access sequence equals the spec's vectors ---- */

static void chip2(void)
{
	(void)cr_rd32(VID_SYS);
	(void)cr_rd32(VID_SYS);
}

static uint32_t rd0(uintptr_t a)
{
	return cr_rd32(a);
}

static uint32_t rd2(uintptr_t a)
{
	uint32_t v = cr_rd32(a);

	chip2();
	return v;
}

static void wr2(uintptr_t a, uint32_t v)
{
	cr_wr32(a, v);
	chip2();
}

#define HD(o)	(VID_HD + (o))
#define SD(o)	(VID_SD + (o))
#define VC(o)	(VID_VC + (o))

/* ---- sequence services ---- */

/* the format strings are the spec's data (vid_seq_str) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-security"
static int seq_printf(const char *fmt)
{
	const char *p = strstr(fmt, "0xB88");

	if (!strchr(fmt, '%'))
		printf(fmt);
	else if (p)	/* "... 0xB8800448:0x%lx": the value read before */
		printf(fmt, (unsigned long)vid_seq_last_read(&vd.seq,
			(uint32_t)strtoul(p, NULL, 16) & 0x1fffffffu));
	else if (strstr(fmt, "%s %d"))
		printf(fmt, "llav_dis_init", (int)vd.tvtype);
	else if (strstr(fmt, "<%s>"))
		printf(fmt, "llav_dis_init");
	else if (strstr(fmt, "%s g_b_pq_start"))
		printf(fmt, "pq_vblank", 1);
	else
		printf(fmt, (int)(strstr(fmt, "tvtype") ? vd.tvtype : 0));
	return 0;
}
#pragma GCC diagnostic pop

static void de_isr(cr_irqarg_t arg);
static void dma_isr(cr_irqarg_t arg);
static const struct file_operations dis_fops;

static int seq_call(struct vid_seq_ctx *c, const struct vid_op *o)
{
	uint32_t size = o->val & 0xffffffu, align = 1u << (o->val >> 24);

	switch (o->aux) {
	case VC_PRINTF:
		return seq_printf(vid_seq_str[o->addr]);
	case VC_HC_CLK_ENABLE:
		hc_clk_enable((int)o->addr);
		return 0;
	case VC_USLEEP:
		usleep(o->addr);
		return 0;
	case VC_MSLEEP:
		msleep(o->addr);
		return 0;
	case VC_UDELAY:
		udelay(o->addr);
		return 0;
	case VC_MEMALIGN:
	case VC_MMZ:
		if (o->addr >= VID_SEQ_SLOTS)
			return -1;
		if (!c->slot[o->addr]) {
			c->slot[o->addr] = o->aux == VC_MMZ ?
				mmz_memalign(0, align, size) :
				memalign(align, size);
			if (!c->slot[o->addr]) {
				printf("dis: no memory for %u bytes\n",
				       (unsigned int)size);
				return -12;
			}
			c->slot_size[o->addr] = size;
		}
		/* contents not specified (QUESTIONS #36): zero */
		memset(c->slot[o->addr], 0, size);
		return 0;
	case VC_FLUSH:
		if (o->addr >= VID_SEQ_SLOTS || !c->slot[o->addr])
			return -1;
		vPortCacheFlush(c->slot[o->addr], o->val);
		return 0;
	case VC_ISR:
		if (o->addr == 10)
			return xPortInterruptInstallISR(10, de_isr,
						(cr_irqarg_t)(uintptr_t)&vd) ? -1 : 0;
		if (o->addr == 20)
			return xPortInterruptInstallISR(20, dma_isr, 0) ? -1 : 0;
		return -1;
	case VC_REGISTER:
		return register_driver(vid_seq_str[o->addr], &dis_fops, 0666,
				       &vd);
	default:
		return -1;
	}
}

static int seq_run(const struct vid_op *ops, unsigned int n)
{
	return vid_seq_run(&vd.seq, ops, n);
}

/* ---- VC write-back (dual output) ---- */

static void vc_program(int start)
{
	uint32_t fb = (uint32_t)(uintptr_t)vd.seq.slot[0] & 0x1fffffffu;
	uint32_t r;

	r = rd2(VC(0x000));
	wr2(VC(0x000), r | VC_HOLD);
	wr2(VC(0x020), fb);
	wr2(VC(0x024), fb);
	if (start) {
		r = rd2(VC(0x004));
		wr2(VC(0x004), r | VC_RUN);
		vd.vc_running = 1;
	}
	r = rd2(VC(0x000));
	wr2(VC(0x000), r & ~VC_HOLD);
}

/* ---- main layer: video frames (playback.md 4.2, 4.3) ---- */

static void rmw190(uint32_t clear, uint32_t set)
{
	uint32_t r = rd2(HD(0x190));

	wr2(HD(0x190), (r & ~clear) | set);
}

/* Uncached CPU view of a display-init buffer. */
static void *seq_uncached(int k)
{
#ifdef CR_HOST_TEST
	return vd.seq.slot[k];
#else
	return (void *)vid_kseg1((uint32_t)(uintptr_t)vd.seq.slot[k] & 0x1fffffffu);
#endif
}

/* Fetch cadence (playback 4.4 A): (re)initialised with the source's rate
 * at the two line-meets after registration, at the one after the release
 * and after a frame reports a new rate; then fetch n is due on step
 * n * output rate / source rate. It keeps running after the release: a due
 * fetch without a source is an empty one. */
enum { MP_STEP_INIT, MP_STEP_NOT_DUE, MP_STEP_DUE };

static int mp_cadence(struct vid_mp *m)
{
	if (m->init_left) {
		m->init_left--;
		m->step = 0;
		m->fetches = 0;
		return MP_STEP_INIT;
	}
	m->step++;
	if (m->step < (uint64_t)(m->fetches + 1) * VF320_HZ * 1000u / m->rate)
		return MP_STEP_NOT_DUE;
	m->fetches++;
	return MP_STEP_DUE;
}

static void mp_present(struct vid_dis *v, const struct cr_dis_frame *f)
{
	struct vid_mp *m = &v->mp;
	int full = !m->configured || f->width != m->w || f->height != m->h;
	uint32_t r, r190;
	unsigned int k;

	if (full) {
		(void)rd2(HD(0x1ec));
		(void)rd2(HD(0x1ec));
	}
	if (!m->layer_on) {
		rmw190(0, MP_ENABLE);
		m->layer_on = 1;
	}
	(void)rd2(HD(0x1ec));
	wr2(HD(0x160), 0);			/* no deinterlacer flags */
	wr2(HD(0x164), f->y);			/* top / bottom Y */
	wr2(HD(0x168), f->y);
	wr2(HD(0x16c), f->c);			/* top / bottom C */
	wr2(HD(0x170), f->c);
	r190 = rd2(HD(0x190));
	r = rd2(HD(0x178));
	wr2(HD(0x178), (r & ~(0x1ffu << 16)) | (uint32_t)f->stride << 16);
	wr2(HD(0x190), r190);
	rmw190(7u << MP_TILE_SHIFT, (uint32_t)f->tile_mode << MP_TILE_SHIFT);
	wr2(HD(0x1e0), 0);
	rmw190(3u << 17, MP_FETCH_FRAME);
	r = rd2(HD(0x194));
	wr2(HD(0x194), r & ~MP_REPEAT);
	if (full) {
		for (k = 0; k < 3; k++)
			rmw190(0, 0);
		rmw190(0, MP_LIMITED_RANGE);
		rmw190(0, MP_TABLE_CSC);
		for (k = 0; k < 3; k++)
			rmw190(0, 0);
		/* scaler 1:1, initial phases, source and destination window */
		wr2(HD(0x110), 1);
		wr2(HD(0x114), 1);
		wr2(HD(0x118), 0x10000000u);
		wr2(HD(0x11c), 0x10000000u);
		wr2(HD(0x100), 0);
		wr2(HD(0x108), 0);
		wr2(HD(0x104), 0);
		wr2(HD(0x1c8), 0);
		wr2(HD(0x10c), 0x1800003fu);
		wr2(HD(0x1cc), 0);
		wr2(HD(0x134), (uint32_t)(f->width - 1) << 16);
		wr2(HD(0x138), (uint32_t)(f->width - 1) << 16);
		wr2(HD(0x13c), 0);
		wr2(HD(0x140), 0);
		wr2(HD(0x144), 1);
		wr2(HD(0x148), 1);
		wr2(HD(0x174), 0);		/* crop origin */
		wr2(HD(0x17c), (uint32_t)f->height << 16 | f->width);
		r = rd2(HD(0x178));
		wr2(HD(0x178), (r & ~0x1ffu) | (uint32_t)(f->width + 15) / 16);
		wr2(HD(0x180), VF320_W - 1);
		wr2(HD(0x184), VF320_H - 1);
	} else {
		rmw190(0, 0);
	}
	(void)rd2(HD(0x1bc));
	wr2(HD(0x1bc), 0);
	if (full) {
		/* 1:1 filters and identity output matrix (4.4 E) */
		memcpy(seq_uncached(COEF_SLOT), vid_tab_mp_1to1, VID_TAB_MP_BYTES);
		wr2(HD(0x1e4), (uint32_t)(uintptr_t)v->seq.slot[COEF_SLOT] &
			       0x1fffffffu);
	}
	m->picture = 1;
	m->configured = 1;
	m->w = f->width;
	m->h = f->height;
	m->index = f->index;
}

/* Inside the hold window of line-meet 0 (4.2, 4.4 A and B). */
static void mp_line_meet(struct vid_dis *v)
{
	struct vid_mp *m = &v->mp;
	struct cr_dis_frame f;
	int step = MP_STEP_NOT_DUE, got = 0;
	uint32_t r;

	if (m->had_src)
		step = mp_cadence(m);
	if (step == MP_STEP_DUE) {
		if (m->on && m->src.request) {
			if (m->src_shown && m->src.release)
				(void)m->src.release(m->src.handle, m->index);
			memset(&f, 0, sizeof(f));
			if (m->src.request(m->src.handle, &f) == 0) {
				if (f.width != VF320_W || f.height != VF320_H ||
				    f.tile_mode != 1 || (f.y | f.c) & 511)
					printf("dis: %ux%u video frame not shown "
					       "(only 1280x720 tile mode 1 at "
					       "1:1)\n", (unsigned int)f.width,
					       (unsigned int)f.height);
				else
					got = 1;
			}
		}
		m->last_empty = !got;
	}
	if (got) {
		mp_present(v, &f);
		m->src_shown = 1;
		if (f.frame_rate && f.frame_rate != m->rate) {
			m->rate = f.frame_rate;
			m->init_left = 0;
			m->step = 0;
			m->fetches = 0;
		}
		v->tvsys_changed = 0;
		return;
	}
	/* No new frame. The read-only +0x194 access marks "the last due fetch
	 * was empty" once a source was registered (before that: every
	 * interrupt but the one after DIS_SET_TVSYS). The RMW sets bit 0 only
	 * on a not-due step after a fetch that gave a frame and otherwise
	 * writes back what it read, so an outside writer that cleared it (the
	 * loader's Linux hand-off plane) keeps it cleared, unless the release
	 * came right after a frame. Black-box runs of the original with the
	 * bit cleared by hand, idle and busy releases, 28 Nov 2026 (STATUS.md
	 * 7, "28 November"). */
	if (m->had_src ? m->last_empty : !v->tvsys_changed)
		(void)rd2(HD(0x194));
	v->tvsys_changed = 0;
	if (m->picture) {
		rmw190(0, 0);
		r = rd2(HD(0x194));
		wr2(HD(0x194), step == MP_STEP_NOT_DUE && !m->last_empty ?
			       r | MP_REPEAT : r);
		rmw190(0, 0);
	}
}

/* dis_device win_mode (devices.md 2): mode 1 = main picture; an all-zero
 * source record unregisters. Called in task context. */
static int mp_attach(const struct cr_dis_source *src)
{
	struct vid_mp *m = &vd.mp;

	m->on = 0;
	__sync_synchronize();
	if (src && src->request) {
		m->src = *src;
		m->configured = 0;
		m->src_shown = 0;
		m->last_empty = 0;
		m->rate = 30000;	/* until a frame reports its rate */
		m->init_left = 2;
		m->had_src = 1;
		__sync_synchronize();
		m->on = 1;
	} else {
		memset(&m->src, 0, sizeof(m->src));
		if (m->had_src)
			m->init_left = 1;	/* re-initialised by the release */
	}
	m->refresh = 1;
	return 0;
}

/* VC write-back service on parity line-meets (playback 4.4 D): capture
 * into the higher free half that the SD display does not show. A half
 * stays busy until the SD side takes it; nothing here does. */
static void vc_service(struct vid_dis *v)
{
	uint32_t fb = (uint32_t)(uintptr_t)v->seq.slot[0] & 0x1fffffffu;
	uint32_t sd_y, sd_y_active, r, half = 0;
	int h;

	sd_y = rd2(SD(0x010));			/* SD shadow and active Y/C */
	(void)rd2(SD(0x014));
	sd_y_active = rd2(SD(0x410));
	(void)rd2(SD(0x414));
	for (h = 1; h >= 0; h--) {
		half = fb + (uint32_t)h * VC_HALF;
		if (!v->vc_busy[h] && half != sd_y && half != sd_y_active)
			break;
	}
	if (h < 0)
		return;
	r = rd2(VC(0x000));
	wr2(VC(0x000), r | VC_HOLD);
	wr2(VC(0x020), half);
	wr2(VC(0x024), half);
	if (!v->vc_running) {
		r = rd2(VC(0x004));
		wr2(VC(0x004), r | VC_RUN);
		v->vc_running = 1;
	}
	r = rd2(VC(0x000));
	wr2(VC(0x000), r & ~VC_HOLD);
	v->vc_busy[h] = 1;
}

/* ---- interrupts ---- */

/* DE-SD shares DE_INTR and has no interrupt enable: its status must be
 * cleared or the line stays asserted (boot-path.md 2.1, access table steps
 * 1-6). Returns 1 when it served an SD event; the caller returns (step 7). */
static int sd_isr(struct vid_dis *v)
{
	uint32_t s, r;

	s = rd2(SD(0x008)) & (SD_ST_LINEMEET | SD_ST_VBLANK);
	if (!s)
		return 0;
	r = rd2(SD(0x008));
	wr2(SD(0x008), (r & ~0xfu) | s);
	if (s & SD_ST_LINEMEET) {
		r = rd2(SD(0x000));
		wr2(SD(0x000), r | SD_HOLD);
		r = rd2(SD(0x000));
		wr2(SD(0x000), r & ~SD_HOLD);
		v->sd_lm = v->sd_lm < 100 ? SD_LM_BOTTOM : SD_LM_TOP;
		r = rd2(SD(0x00c));
		wr2(SD(0x00c), (r & ~SD_LM_MASK) | (v->sd_lm << SD_LM_SHIFT));
	}
	return 1;
}

static void de_isr(cr_irqarg_t arg)
{
	struct vid_dis *v = (struct vid_dis *)(uintptr_t)arg;
	struct vid_vblank_cb cb;
	uint32_t s, st, r;

	if (rd2(SD(0x008)) & (SD_ST_LINEMEET | SD_ST_VBLANK)) {
		(void)sd_isr(v);
		return;
	}
	s = rd0(HD(0x004));
	(void)rd0(HD(0x004));
	(void)rd0(HD(0x004));
	cr_wr32(HD(0x004), s);			/* acknowledge */
	if ((s & DE_PEND_VBLANK) && v->vblank.fn) {
		cb = v->vblank;
		v->vblank.fn = NULL;		/* one-shot */
		cb.fn(cb.arg);
	}
	if (!(s & DE_PEND_LINEMEET))
		return;			/* frame work happens at line-meet 0 */
	(void)rd0(HD(0x004));
	(void)rd0(HD(0x004));
	(void)rd2(HD(0x190));
	st = rd0(HD(0x004));
	if ((st & DE_FRAME_PARITY) && v->win_on && g_sysdts.de.dual_output) {
		(void)rd2(SD(0x010));
		(void)rd2(SD(0x014));
		(void)rd2(SD(0x410));
		(void)rd2(SD(0x414));
		if (!v->vc_running || (s & DE_PEND_VBLANK))
			vc_program(!v->vc_running);
	} else if ((st & DE_FRAME_PARITY) && (s & DE_PEND_LINEMEET) &&
		   g_sysdts.de.dual_output) {
		if (v->vc_count)
			v->vc_count--;
		else
			vc_service(v);
	}
	(void)rd0(HD(0x004));
	(void)rd0(HD(0x004));
	r = rd2(HD(0x190));
	wr2(HD(0x190), r | MP_HOLD);
	if (v->mp.refresh) {
		(void)rd2(HD(0x1ec));
		v->mp.refresh = 0;
	}
	if (v->pending_win) {
		r = rd2(HD(0x190));
		wr2(HD(0x190), v->win_on ? r | MP_ENABLE : r & ~MP_ENABLE);
		v->mp.layer_on = v->win_on;
		v->pending_win = 0;
	}
	if (v->pending_zoom) {
		/* the zoom rectangle is not applied to video (1:1 only) */
		(void)rd2(HD(0x1ec));
		(void)rd2(HD(0x1ec));
		v->pending_zoom = 0;
	}
	mp_line_meet(v);
	r = rd2(HD(0x190));
	wr2(HD(0x190), r & ~MP_HOLD);
}

#define DMA(o)		(0xb880f000u + (o))

static void dma_isr(cr_irqarg_t arg)
{
	/* Nothing in the clean-room loader starts a DMA transfer and the init
	 * sequence leaves every DMA interrupt enable at 0, so this is not
	 * expected (boot-path.md 2.2). If it comes anyway, switch the enables
	 * off and write the done status back (write 1 to clear; 2.2, "Required
	 * of an implementation"): the line must not stay asserted. */
	static int once;
	uint8_t done;

	(void)arg;
	cr_wr8(DMA(0x41), 0);
	cr_wr8(DMA(0x42), 0);
	cr_wr8(DMA(0x43), 0);
	done = cr_rd8(DMA(0x47));
	if (done)
		cr_wr8(DMA(0x47), done);
	if (!once++)
		printf("dis: unexpected DMA interrupt, DMA interrupts "
		       "disabled\n");
}

/* ---- operations shared by /dev/dis and the device object ---- */

static int vf320_only(const char *what)
{
	printf("dis: %s: only the VF320 configuration (HD main layer, "
	       "tvtype %d progressive) is implemented\n", what, VF320_TVTYPE);
	return -1;
}

static int dis_set_tvsys(uint32_t tvtype, uint32_t progressive)
{
	int r;

	if (tvtype != VF320_TVTYPE || !progressive)
		return vf320_only("DIS_SET_TVSYS");
	r = seq_run(vid_seq_tvsys_15p, vid_seq_tvsys_15p_len);
	vd.tvtype = tvtype;
	vd.progressive = 1;
	vd.vc_running = 0;		/* the sequence stops the write-back */
	vd.vc_count = VC_START_COUNT;
	vd.vc_busy[0] = vd.vc_busy[1] = 0;
	vd.tvsys_changed = 1;
	return r;
}

static int dis_win(uint32_t on)
{
	vd.win_on = on ? 1 : 0;
	vd.pending_win = 1;
	return 0;
}

static void dis_status_reads(void)
{
	(void)rd2(HD(0x190));
	(void)rd2(HD(0x300));
}

static int dis_ioctl(struct file *filep, int cmd, unsigned long arg)
{
	if (!vd.ready)
		return -1;
	switch ((uint32_t)cmd) {
	case DIS_GET_TVSYS: {
		struct dis_tvsys *t = (struct dis_tvsys *)arg;

		if (t->distype != DIS_TYPE_HD || t->layer != DIS_LAYER_MAIN)
			return vf320_only("DIS_GET_TVSYS");
		dis_status_reads();
		t->tvtype = (enum TVTYPE)vd.tvtype;
		t->progressive = vd.progressive != 0;
		return 0;
	}
	case DIS_GET_SCREEN_INFO: {
		struct dis_screen_info *si = (struct dis_screen_info *)arg;

		if (si->distype != DIS_TYPE_HD)
			return vf320_only("DIS_GET_SCREEN_INFO");
		dis_status_reads();
		si->area.x = 0;
		si->area.y = 0;
		si->area.w = VF320_W;
		si->area.h = VF320_H;
		return 0;
	}
	case DIS_SET_TVSYS: {
		struct dis_tvsys *t = (struct dis_tvsys *)arg;

		if (t->distype != DIS_TYPE_HD)
			return vf320_only("DIS_SET_TVSYS");
		return dis_set_tvsys(t->tvtype, t->progressive);
	}
	case DIS_SET_ZOOM: {
		struct dis_zoom *z = (struct dis_zoom *)arg;

		if (z->distype != DIS_TYPE_HD || z->layer != DIS_LAYER_MAIN)
			return vf320_only("DIS_SET_ZOOM");
		vd.zoom = *z;
		vd.pending_zoom = 1;
		return 0;
	}
	case DIS_SET_WIN_ONOFF: {
		struct dis_win_onoff *w = (struct dis_win_onoff *)arg;

		if (w->distype != DIS_TYPE_HD || w->layer != DIS_LAYER_MAIN)
			return vf320_only("DIS_SET_WIN_ONOFF");
		return dis_win(w->on);
	}
	case DIS_BACKUP_MP:
		/* -14 with no picture; with one, the original's copy is never
		 * put on screen, so the layer keeps scanning the frame */
		if (!vd.mp.picture)
			return -14;
		vd.mp.backup = 1;
		return 0;
	case DIS_FREE_BACKUP_MP:
		/* only a backup taken by DIS_BACKUP_MP is freed, once; without
		 * one the original touches nothing (black-box run, 28 Nov:
		 * after a release too). The loader never takes a backup. */
		if (vd.mp.backup) {
			vd.mp.backup = 0;
			(void)rd2(HD(0x190));
			(void)rd2(HD(0x160));
			(void)rd2(HD(0x164));
			(void)rd2(HD(0x168));
			(void)rd2(HD(0x16c));
			(void)rd2(HD(0x170));
			(void)rd2(HD(0x190));
		}
		return 0;
	default:
		printf("dis: ioctl 0x%08x not implemented (clean-room "
		       "libviddrv, VF320 boot path only)\n", (unsigned int)cmd);
		return -1;
	}
}

static int dis_open(struct file *filep)
{
	return vd.ready ? 0 : -1;
}

static int dis_close(struct file *filep)
{
	return 0;
}

/* read and write move no data. They exist because the SDK's open() refuses
 * O_RDONLY on a driver without .read and every write mode without .write
 * (NuttX inode_checkflags), and the loader opens /dev/dis O_WRONLY and
 * O_RDWR. The original registers both; they return 0. */
static ssize_t dis_read(struct file *filep, char *buf, size_t n)
{
	return 0;
}

static ssize_t dis_write(struct file *filep, const char *buf, size_t n)
{
	return 0;
}

static const struct file_operations dis_fops = {
	.open = dis_open,
	.close = dis_close,
	.read = dis_read,
	.write = dis_write,
	.ioctl = dis_ioctl,
};

/* ---- device objects (devices.md) ---- */

static int dev_open(struct dis_device *dev, void *info)
{
	return 0;
}

static int dev_close(struct dis_device *dev)
{
	return 0;
}

static int dev_ioctl(struct dis_device *dev, uint32_t cmd, uintptr_t param)
{
	struct vid_vblank_cb *cb = (struct vid_vblank_cb *)param;

	if (dev != vd.hd)
		return vf320_only("SD display ioctl");
	if (cmd == VID_DIS_IOCTL_VBLANK_CB) {
		if (!cb)
			return -1;
		vd.vblank = *cb;
		return 0;
	}
	printf("dis: device ioctl 0x%x not implemented\n", (unsigned int)cmd);
	return -1;
}

static int dev_tvsys(struct dis_device *dev, uint32_t tvtype, uint32_t p)
{
	return dev == vd.hd ? dis_set_tvsys(tvtype, p) : vf320_only("tvsys");
}

static int dev_win_onoff(struct dis_device *dev, uint32_t on)
{
	return dev == vd.hd ? dis_win(on) : vf320_only("win_onoff");
}

static int dev_win_mode(struct dis_device *dev, uint8_t mode, void *mp_cb,
			void *pip_cb)
{
	if (dev != vd.hd || mode != 1)
		return vf320_only("win_mode");
	return mp_attach(mp_cb);
}

static int dev_zoom(struct dis_device *dev, void *src, void *dst, uint32_t m)
{
	if (dev != vd.hd)
		return vf320_only("zoom");
	vd.zoom.distype = DIS_TYPE_HD;
	vd.zoom.layer = DIS_LAYER_MAIN;
	memcpy(&vd.zoom.src_area, src, sizeof(struct dis_area));
	memcpy(&vd.zoom.dst_area, dst, sizeof(struct dis_area));
	vd.pending_zoom = 1;
	return 0;
}

static int tve_open(struct tve_device *dev)
{
	return 0;
}

static int tve_close(struct tve_device *dev)
{
	return 0;
}

static void *alloc_reg(const char *name, uint32_t class, uint32_t size)
{
	void *d = dev_alloc(name, class, size);	/* instance = listed count */

	if (d && dev_register(d)) {
		dev_free(d);
		d = NULL;
	}
	return d;
}

static int make_devices(void)
{
	vd.hd = alloc_reg("dis_hd", VID_CLASS_DIS, sizeof(struct dis_device));
	vd.sd = alloc_reg("dis_sd", VID_CLASS_DIS, sizeof(struct dis_device));
	if (!vd.hd || !vd.sd)
		return -1;
	vd.hd->priv = &vd;
	vd.sd->priv = &vd;
	vd.hd->open = vd.sd->open = dev_open;
	vd.hd->close = vd.sd->close = dev_close;
	vd.hd->ioctl = vd.sd->ioctl = dev_ioctl;
	vd.hd->tvsys = vd.sd->tvsys = dev_tvsys;
	vd.hd->win_onoff = vd.sd->win_onoff = dev_win_onoff;
	vd.hd->zoom = vd.sd->zoom = dev_zoom;
	vd.hd->win_mode = vd.sd->win_mode = dev_win_mode;
	vd.tve_hd = alloc_reg("tve_hd", VID_CLASS_TVE, sizeof(struct tve_device));
	vd.tve_sd = alloc_reg("tve_sd", VID_CLASS_TVE, sizeof(struct tve_device));
	if (!vd.tve_hd || !vd.tve_sd)
		return -1;
	vd.tve_hd->open = vd.tve_sd->open = tve_open;
	vd.tve_hd->close = vd.tve_sd->close = tve_close;
	return 0;
}

/* ---- init entry ---- */

static uint32_t dt_u32(int np, const char *name, uint32_t def)
{
	u32 v;

	return fdt_get_property_u_32_index(np, name, 0, &v) ? def : v;
}

int llav_dis_init(void)
{
	int np = fdt_node_probe_by_path("/hcrtos/de-engine");
	tvtype_e t;
	struct sysdts_de *de = &g_sysdts.de;
	unsigned int first = 0;
	int r;

	if (np < 0)
		return vf320_only("no /hcrtos/de-engine node");
	de->de4k_clock = dt_u32(np, "de4k-clock", 0);
	de->de_dig_pll_clk = dt_u32(np, "de-dig-pll-clk", 0);
	de->dual_output = dt_u32(np, "dual-output", 0);
	de->mm_vc_fb_size = dt_u32(np, "mm-vc-fb-size", 0);
	de->de4k_output = dt_u32(np, "de4k-output", 0);
	de->tvtype = dt_u32(np, "tvtype", 0);
	de->cvbs_output = dt_u32(np, "cvbs-output", 0);
	de->vga_output = dt_u32(np, "vga-output", 0);
	if (sys_get_sysdata_tvtype(&t) == 0) {
		de->tvtype = (uint32_t)t;
		first = 1;	/* the sequence starts with the "fail" message */
		/* the original's line in this case (VF320 UART logs) */
		printf("from sysdata:tvtype is %d\n", (int)t);
	}
	vd.tvtype = de->tvtype;
	if (de->tvtype != VF320_TVTYPE || de->dual_output != 1 ||
	    de->de4k_output || de->cvbs_output || de->vga_output ||
	    dt_u32(np, "sde-en", 0) || de->mm_vc_fb_size != VF320_VC_FB_SIZE)
		return vf320_only("llav_dis_init");

	if (make_devices())
		return -12;
	vd.seq.call = seq_call;
	vd.seq.priv = &vd;
	vd.progressive = 1;
	r = seq_run(vid_seq_dis_init + first, vid_seq_dis_init_len - first);
	if (r == -2) {
		/* the sequences are the original's HC16xx (chip word 0x1600xxxx)
		 * ones: its clock and output-interface writes differ per chip
		 * (boot-path.md 3); stopped before the first register write */
		printf("dis: chip word %#lx is not an HC16xx: display not "
		       "initialised\n", (unsigned long)vd.seq.chip);
		return -1;
	}
	if (r) {
		printf("dis: bring-up failed (%d)\n", r);
		return r;
	}
	/* buffer contents after the init flushes (playback 4.4 E) */
	memcpy(seq_uncached(VC_COEF_SLOT), vid_tab_vc_coef, sizeof(vid_tab_vc_coef));
	memcpy(seq_uncached(COEF_SLOT), vid_tab_mp_init, VID_TAB_MP_BYTES);
	memcpy(seq_uncached(COEF_SLOT2), vid_tab_mp_init, VID_TAB_MP_BYTES);
	vd.vc_count = VC_START_COUNT;
	vd.sd_lm = SD_LM_TOP;		/* the init sequence's SD line meet */
	vd.ready = 1;
	return 0;
}

/* PQ (vid_pq.c) runs its vblank sequence through the same services */
int cr_vid_run_pq_vblank(void)
{
	return seq_run(vid_seq_pq_vblank, vid_seq_pq_vblank_len);
}

#ifdef CR_HOST_TEST
void cr_vid_de_isr(void)
{
	de_isr((cr_irqarg_t)(uintptr_t)&vd);
}

void cr_vid_dma_isr(void)
{
	dma_isr(0);
}

void *cr_vid_vc_fb(void)
{
	return vd.seq.slot[0];
}

void *cr_vid_slot(int k)
{
	return vd.seq.slot[k];
}

void cr_vid_reset_state(void)
{
	vd.win_on = vd.pending_win = vd.pending_zoom = 0;
	vd.tvsys_changed = vd.vc_running = 0;
	vd.vblank.fn = NULL;
	memset(&vd.mp, 0, sizeof(vd.mp));
	vd.vc_count = VC_START_COUNT;
	vd.vc_busy[0] = vd.vc_busy[1] = 0;
}

/* tests boot the library several times in one process */
void cr_vid_reset_all(void)
{
	int k;

	dev_free(vd.hd);
	dev_free(vd.sd);
	dev_free(vd.tve_hd);
	dev_free(vd.tve_sd);
	for (k = 0; k < VID_SEQ_SLOTS; k++)
		free(vd.seq.slot[k]);
	memset(&vd, 0, sizeof(vd));
}
#endif
