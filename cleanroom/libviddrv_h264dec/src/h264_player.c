// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv_h264dec.md (2, 4, 5, 7,
 * 9), specs/libviddrv_h264dec_status.md and
 * specs/libviddrv_h264dec_playback.md (1-6)
 *
 * The decoder instance: a worker takes packet records from the framework,
 * stages each body in the VBV part of the decoder pool, builds one command
 * queue per picture, runs it on the VE, files the result in the frame
 * stores and queues output frames for the main layer. The display pulls
 * them from its line-meet-0 interrupt; a frame stays allocated to the
 * display until a newer one replaces it.
 *
 * The worker is a step function. On the target a task runs it and sleeps
 * where it reports a wait; the host tests call it directly.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "h264dec.h"
#include "h264_os.h"
#include "cr_vdec.h"
#include "cr_io.h"
#include <hcuapi/avsync.h>

#define PKT_EOS		2u
#define PKT_HDR_SIZE	16u
#define VBV_ALIGN	256u
#define VBV_PAD		(256u + 8u)	/* window end rounding (spec 7) */
#define POLL_MS		1u		/* the worker's tick (playback 2.1) */
#define VE_TIMEOUT_MS	1000u
#define NO_PTS		0xffffffffu

/* ITU-T H.264 Table A-1: MaxDpbMbs per level_idc */
static uint32_t max_dpb_mbs(uint32_t level, uint32_t constraint_flags)
{
	switch (level) {
	case 9: return 396;
	case 10: return 396;
	case 11: return (constraint_flags & 0x10) ? 396 : 900; /* 1b */
	case 12: case 13: case 20: return 2376;
	case 21: return 4752;
	case 22: case 30: return 8100;
	case 31: return 18000;
	case 32: return 20480;
	case 40: case 41: return 32768;
	case 42: return 34816;
	case 50: return 110400;
	default: return 184320;
	}
}

static void pkt_header(const uint8_t *h, struct h264_pkt *p)
{
	uint32_t w = h[8] | (uint32_t)h[9] << 8 | (uint32_t)h[10] << 16 |
		     (uint32_t)h[11] << 24;

	p->pts = (int32_t)(h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 |
			   (uint32_t)h[3] << 24);
	p->size = w & 0x3fffffffu;
	p->type = w >> 30;
	p->rotate = (uint16_t)(h[12] | h[13] << 8);
	p->mirror = (uint16_t)(h[14] | h[15] << 8);
}

/* ---- main display queue and the display source ---- */

static void on_output(void *arg, unsigned int idx)
{
	struct h264_player *pl = arg;

	h264_os_irq_disable();
	pl->dq[(pl->dq_head + pl->dq_len) % H264_MAX_FB] = (uint8_t)idx;
	pl->dq_len++;
	h264_os_irq_enable();
}

/* DE interrupt: hand over the next decoded frame (0) or none (1). The
 * frame it replaces is given back to the frame stores (playback 4.3). */
int h264_player_request(void *handle, struct cr_dis_frame *f)
{
	struct h264_player *pl = handle;
	const struct h264_frame *fr;
	int idx;

	if (!pl || !f || !pl->dq_len || pl->display_paused)
		return 1;
	idx = pl->dq[pl->dq_head];
	pl->dq_head = (pl->dq_head + 1) % H264_MAX_FB;
	pl->dq_len--;
	if (pl->showing >= 0)
		pl->retired |= 1u << pl->showing;
	pl->showing = idx;
	fr = &pl->dpb.f[idx];
	f->index = (uint32_t)idx;
	f->y = pl->copied[idx] ? pl->copy_y[idx] : fr->y;
	f->c = pl->copied[idx] ? pl->copy_c[idx] : fr->c;
	f->width = (uint16_t)pl->width;
	f->height = (uint16_t)pl->height;
	f->stride = (uint16_t)((pl->width + 15) >> 4);
	f->tile_mode = 1;
	f->frame_rate = pl->frame_rate;
	pl->last_pts = (uint32_t)fr->pts;
	pl->displayed++;
	pl->flags |= H264_FLAG_FIRST_SHOWN;
	return 0;
}

/* The original ignores this call too: retirement happens in request. */
int h264_player_frame_release(void *handle, uint32_t index)
{
	return 0;
}

static void apply_retired(struct h264_player *pl)
{
	uint32_t r;
	unsigned int i;

	h264_os_irq_disable();
	r = pl->retired;
	pl->retired = 0;
	h264_os_irq_enable();
	for (i = 0; r; i++, r >>= 1)
		if (r & 1)
			(void)h264_dpb_retire(&pl->dpb, i);
}

/* ---- frame stores ---- */

/* Lay out the frame stores for the activated SPS in the pool (spec 9,
 * playback 1.2): the buffers end at the pool end, the co-located area
 * starts H264_COLOC_BELOW_FB below the first one. */
static int setup_frames(struct h264_player *pl, const struct h264_sps *sps)
{
	struct h264_frame_mem mem[H264_MAX_FB];
	uint32_t w = (sps->pic_width_in_mbs_minus1 + 1) * 16;
	uint32_t h = (sps->pic_height_in_map_units_minus1 + 1) * 16 *
		     (2 - sps->frame_mbs_only_flag);
	uint32_t mbs = (w / 16) * (h / 16), ysz, csz, fsz, dpb, refs, count, i;
	uint32_t fb_off, col_need;

	for (i = 0; pl->fb_ready && i < pl->dpb.count; i++)
		if (pl->dpb.f[i].display || (int)i == pl->showing) {
			printf("viddec_h264: new stream geometry while a frame "
			       "is on screen: not supported\n");
			return -1;
		}
	refs = sps->max_num_ref_frames;
	if (sps->vui_parameters_present_flag && sps->vui.bitstream_restriction_flag)
		refs = sps->vui.max_dec_frame_buffering;
	dpb = max_dpb_mbs(sps->level_idc, sps->constraint_flags) / mbs;
	if (dpb > refs)
		dpb = refs;
	if (dpb > 16)
		dpb = 16;
	if (!dpb)
		dpb = 1;
	count = h264_fb_count(dpb, pl->extra_fb, w, h);
	ysz = h264_fb_y_size(w, h);
	csz = h264_fb_c_size(w, h);
	fsz = ysz + csz;
	col_need = 32 * h264_colocated_size(w, h, (int)sps->direct_8x8_inference_flag);
	if ((uint64_t)fsz * count + H264_COLOC_BELOW_FB > pl->pool_size - pl->mem_off ||
	    col_need > H264_COLOC_BELOW_FB) {
		printf("viddec_h264: %ux%u needs more than avc-mem-size\n",
		       (unsigned int)w, (unsigned int)h);
		return -1;
	}
	fb_off = pl->pool_size - fsz * count;
	for (i = 0; i < count; i++) {
		mem[i].y = pl->pool_phys + fb_off + i * fsz;
		mem[i].c = mem[i].y + ysz;
	}
	if (h264_dpb_setup(&pl->dpb, mem, count, dpb, sps->max_num_ref_frames,
			   1u << (sps->log2_max_frame_num_minus4 + 4)))
		return -1;
	pl->col_phys = pl->pool_phys + fb_off - H264_COLOC_BELOW_FB;
	/* copies for the orientation, between the fixed buffers and the
	 * co-located area */
	pl->copies = 0;
	memset(pl->copied, 0, sizeof(pl->copied));
	if (pl->rotate_enable) {
		uint32_t at = (pl->mem_off + 0xfffu) & ~0xfffu;

		if ((uint64_t)at + (uint64_t)fsz * count <= fb_off - H264_COLOC_BELOW_FB) {
			for (i = 0; i < count; i++) {
				pl->copy_y[i] = pl->pool_phys + at + i * fsz;
				pl->copy_c[i] = pl->copy_y[i] + ysz;
			}
			pl->copies = count;
		} else {
			printf("viddec_h264: no room for the rotated copies: "
			       "picture not rotated\n");
		}
	}
	pl->width = w;
	pl->height = h;
	pl->mbs = mbs;
	pl->fb_ready = 1;
	pl->seed = 1;
	pl->showing = -1;
	pl->dq_len = 0;
	return 0;
}

/* VBV staging: packets in arrival order, each 256-byte aligned with the
 * window padding; the oldest one still read by a queued picture is kept. */
static int vbv_place(struct h264_player *pl, uint32_t size, uint32_t *off)
{
	uint32_t need = (size + VBV_PAD + VBV_ALIGN - 1) & ~(VBV_ALIGN - 1);
	uint32_t head = pl->vbv_head, keep = pl->vbv_keep;

	if (need > pl->vbv_size)
		return -1;
	if (!pl->vbv_live) {
		*off = 0;
		return 0;
	}
	if (head >= keep) {
		if (pl->vbv_size - head >= need) {
			*off = head;
			return 0;
		}
		if (keep >= need) {
			*off = 0;
			return 0;
		}
		return -1;
	}
	if (keep - head >= need) {
		*off = head;
		return 0;
	}
	return -1;
}

/* ---- pictures ---- */

/* ITU-T H.264 7.4.1.2.4: first VCL NAL unit of a new primary picture */
static int new_picture(const struct h264_slice *a, const struct h264_slice *b,
		       const struct h264_dec *d)
{
	const struct h264_sps *sps = &d->sps[d->pps[b->pps_id].sps_id];

	if (b->first_mb_in_slice == 0)
		return 1;
	return a->frame_num != b->frame_num || a->pps_id != b->pps_id ||
	       a->field_pic_flag != b->field_pic_flag ||
	       a->bottom_field_flag != b->bottom_field_flag ||
	       (!a->nal_ref_idc != !b->nal_ref_idc) || a->idr != b->idr ||
	       (a->idr && a->idr_pic_id != b->idr_pic_id) ||
	       (sps->pic_order_cnt_type == 0 &&
		(a->pic_order_cnt_lsb != b->pic_order_cnt_lsb ||
		 a->delta_pic_order_cnt_bottom != b->delta_pic_order_cnt_bottom)) ||
	       (sps->pic_order_cnt_type == 1 &&
		(a->delta_pic_order_cnt[0] != b->delta_pic_order_cnt[0] ||
		 a->delta_pic_order_cnt[1] != b->delta_pic_order_cnt[1]));
}

/* End the open picture: start its queue (playback 2.3). */
static int kick(struct h264_player *pl)
{
	int cur = pl->dpb.cur;
	int scaled = pl->pic_orient && pl->copies && cur >= 0 &&
		     (unsigned int)cur < pl->copies;

	if (scaled)
		h264_ve_scaler(pl->copy_y[cur], pl->copy_c[cur], pl->width,
			       pl->pic_orient);
	if (cur >= 0 && cur < H264_MAX_FB)
		pl->copied[cur] = (uint8_t)scaled;
	if (h264_ve_kick(&pl->ve, &pl->q, pl->mbs, pl->height / 16)) {
		printf("viddec_h264: queue start refused\n");
		return H264_STEP_ERROR;
	}
	pl->pic_open = 0;
	pl->pic_running = 1;
	return H264_STEP_VE;
}

static void picture_done(struct h264_player *pl, int failed)
{
	if (failed)
		pl->decode_error++;
	pl->pic_running = 0;
	pl->decoded++;
	pl->dpb.f[pl->dpb.cur].pts = pl->pic_pts;
	(void)h264_dpb_finish(&pl->dpb, &pl->pic_first, failed, on_output, pl);
	/* Packets before the current one are no longer read by the VE. */
	pl->vbv_keep = pl->pkt_open ? pl->pkt_off : pl->vbv_head;
	pl->vbv_live = pl->pkt_open;
}

/* Append one slice; open the picture on its first slice. */
static int add_slice(struct h264_player *pl, struct h264_bs *b, struct h264_slice *s)
{
	struct h264_slot_info slots[H264_MAX_FB];
	struct h264_picture_buffers fb;
	struct h264_slice_window w;
	const struct h264_sps *sps;
	uint8_t list0[33];
	unsigned int refs = 0;
	int first = !pl->pic_open;

	if (first) {
		int32_t top, bottom;

		if (h264_activate(&pl->dec, s->pps_id))
			return -1;
		sps = &pl->dec.sps[pl->dec.active_sps];
		if (!pl->fb_ready || h264_stream_changed(&pl->dec, sps)) {
			if (setup_frames(pl, sps))
				return -1;
			h264_stream_adopt(&pl->dec, sps);
			pl->flags |= H264_FLAG_FIRST_HEADER;
		}
		apply_retired(pl);
		if (h264_dpb_free_buffer(&pl->dpb) < 0)
			return -2;	/* retried after the display gives one back */
		if (h264_poc(&pl->dec, s, &top, &bottom))
			return -1;
		if (h264_dpb_begin(&pl->dpb, s, top, bottom) < 0)
			return -1;
		pl->q.used = 0;
		if (pl->seed) {
			h264_dpb_slots(&pl->dpb, slots);
			if (h264_q_seed_slots(&pl->q, slots, pl->dpb.count)) {
				(void)h264_dpb_abort(&pl->dpb);
				return -1;
			}
			pl->seed = 0;
		}
		pl->pic_first = *s;
		pl->pic_open = 1;
		pl->pic_orient = !pl->rotate_enable ? 0 : pl->rotate_by_cfg ?
			h264_orientation(pl->rotate_type, pl->mirror_type) :
			h264_orientation(pl->pkt.rotate, pl->pkt.mirror);
		pl->pic_slices = 0;
		pl->pics_counted++;
		pl->pic_pts = pl->pkt.pts == -1 ? NO_PTS :
			avsync_ms_to_stc_tick(AVSYNC_STCID_0, (uint32_t)pl->pkt.pts);
	}
	if (h264_dpb_list0(&pl->dpb, s, list0, &refs))
		return -1;
	h264_dpb_slots(&pl->dpb, slots);
	fb.slots = slots;
	fb.count = pl->dpb.count;
	fb.current = (unsigned int)pl->dpb.cur;
	fb.colocated = pl->col_phys;
	fb.neighbour = pl->nei_phys;
	fb.scaled = pl->pic_orient && pl->copies;
	if (h264_cavlc_window(b, pl->vbv_phys + pl->pkt_off, &w) ||
	    h264_q_slice(&pl->q, &pl->dec, s, &fb, list0, refs, &w, first))
		return -1;
	pl->pic_slices++;
	return 0;
}

static void drop_picture(struct h264_player *pl)
{
	if (pl->pic_open)
		(void)h264_dpb_abort(&pl->dpb);
	pl->pic_open = 0;
	pl->q.used = 0;
	pl->decode_error++;
}

/* Quick mode (playback 2.3): a picture also ends with its packet once two
 * pictures were counted and it has one slice, or after an AUD. */
static int end_of_packet(struct h264_player *pl)
{
	pl->pkt_open = 0;
	if (pl->pic_open && pl->quick_mode &&
	    ((pl->pics_counted >= 2 && pl->pic_slices == 1) || pl->last_aud))
		return kick(pl);
	return H264_STEP_PROGRESS;
}

/* One NAL unit of the open packet. Returns a step code. */
static int nal_step(struct h264_player *pl)
{
	const uint8_t *pkt = pl->vbv + pl->pkt_off;
	uint32_t cursor = pl->cursor;
	struct h264_slice s;
	struct h264_bs b;
	uint8_t header, type;
	int r = h264_annexb_next(pkt, pl->pkt.size, &cursor, &header, &b);

	if (r <= 0) {
		if (r < 0)
			printf("viddec_h264: malformed Annex B packet\n");
		return end_of_packet(pl);
	}
	type = header & 31;
	switch (type) {
	case 1:
	case 5:
		if (h264_parse_slice(&pl->dec, &b, header >> 5, type, &s)) {
			pl->decode_error++;
			break;			/* undecodable slice: skip it */
		}
		if (pl->pic_open && new_picture(&pl->pic_first, &s, &pl->dec))
			return kick(pl);	/* this slice again afterwards */
		r = add_slice(pl, &b, &s);
		if (r == -2)
			return H264_STEP_WAIT_DISPLAY;
		if (r)
			drop_picture(pl);
		break;
	case 6: case 7: case 8: case 9: case 10: case 11:
	case 14: case 15: case 16: case 17: case 18:
		/* 7.4.1.2.3: these begin the next access unit */
		if (pl->pic_open)
			return kick(pl);
		if (type == 7)
			(void)h264_parse_sps(&pl->dec, &b);
		else if (type == 8)
			(void)h264_parse_pps(&pl->dec, &b);
		break;
	default:
		break;
	}
	pl->last_aud = type == 9;
	pl->cursor = cursor;
	return H264_STEP_PROGRESS;
}

static int read_packet(struct h264_player *pl)
{
	uint8_t h[PKT_HDR_SIZE];
	uint32_t off;
	int r;

	if (!pl->hdr_ok) {
		r = pl->ops.read(pl->ops.input, h, sizeof(h));
		if (r != (int)sizeof(h))
			return H264_STEP_IDLE;
		pkt_header(h, &pl->pkt);
		if (pl->pkt.type == PKT_EOS) {
			pl->eos_pending = 1;
			return H264_STEP_PROGRESS;
		}
		if (!pl->pkt.size)
			return H264_STEP_PROGRESS;
		pl->hdr_ok = 1;
	}
	if (!pl->pic_open)
		pl->vbv_live = 0;	/* no queued picture reads the VBV */
	if (vbv_place(pl, pl->pkt.size, &off)) {
		void *drop;

		if (pl->pic_open)	/* nothing else can free space */
			return kick(pl);
		/* Larger than the VBV: consume the body to stay in sync. */
		drop = malloc(pl->pkt.size);
		if (!drop)
			return H264_STEP_IDLE;
		r = pl->ops.read(pl->ops.input, drop, pl->pkt.size);
		free(drop);
		if (r != (int)pl->pkt.size)
			return H264_STEP_IDLE;
		printf("viddec_h264: packet of %u bytes exceeds the VBV\n",
		       (unsigned int)pl->pkt.size);
		pl->hdr_ok = 0;
		pl->decode_error++;
		return H264_STEP_PROGRESS;
	}
	r = pl->ops.read(pl->ops.input, pl->vbv + off, pl->pkt.size);
	if (r != (int)pl->pkt.size)
		return H264_STEP_IDLE;
	/* Zero the window padding the VE may fetch past the packet end. */
	memset(pl->vbv + off + pl->pkt.size, 0, VBV_PAD);
	h264_os_flush(pl->vbv + off, pl->pkt.size + VBV_PAD);
	pl->hdr_ok = 0;
	pl->pkt_off = off;
	pl->vbv_head = off + ((pl->pkt.size + VBV_PAD + VBV_ALIGN - 1) &
			      ~(VBV_ALIGN - 1));
	if (!pl->vbv_live) {
		pl->vbv_keep = off;
		pl->vbv_live = 1;
	}
	pl->pkt_open = 1;
	pl->cursor = 0;
	pl->last_aud = 0;
	return H264_STEP_PROGRESS;
}

/* Container extradata: Annex B parameter sets, or an avcC record. */
static void param_set(struct h264_player *pl, const uint8_t *nal, uint32_t len)
{
	struct h264_bs b;

	if (!len || (nal[0] & 0x80))
		return;
	h264_bs_init(&b, nal, len, 1, len - 1);
	if ((nal[0] & 31) == 7)
		(void)h264_parse_sps(&pl->dec, &b);
	else if ((nal[0] & 31) == 8)
		(void)h264_parse_pps(&pl->dec, &b);
}

int h264_player_extradata(struct h264_player *pl, const void *data, uint32_t size)
{
	const uint8_t *p = data;
	uint32_t at, n, k, len;
	struct h264_bs b;
	uint8_t header;

	if (!pl || !size)
		return 0;
	if (!p)
		return -22;
	if (p[0] == 1) {		/* avcC (ISO/IEC 14496-15 5.2.4.1) */
		if (size < 7)
			return -22;
		at = 5;
		for (k = 0; k < 2; k++) {
			if (at >= size)
				return -22;
			n = k ? p[at++] : p[at++] & 31;
			while (n--) {
				if (at + 2 > size)
					return -22;
				len = (uint32_t)p[at] << 8 | p[at + 1];
				at += 2;
				if (len > size - at)
					return -22;
				param_set(pl, p + at, len);
				at += len;
			}
		}
		return 0;
	}
	at = 0;
	while (h264_annexb_next(p, size, &at, &header, &b) == 1) {
		if ((header & 31) == 7)
			(void)h264_parse_sps(&pl->dec, &b);
		else if ((header & 31) == 8)
			(void)h264_parse_pps(&pl->dec, &b);
	}
	return 0;
}

int h264_player_step(struct h264_player *pl)
{
	if (!pl)
		return H264_STEP_ERROR;
	if (pl->pic_running) {
		if (!pl->ve.done)
			return H264_STEP_VE;
		picture_done(pl, h264_ve_complete(&pl->ve) != 0);
		return H264_STEP_PROGRESS;
	}
	if (pl->paused)
		return H264_STEP_PAUSED;
	if (pl->pkt_open)
		return nal_step(pl);
	if (pl->eos_pending) {
		if (pl->pic_open)
			return kick(pl);
		apply_retired(pl);
		if (pl->fb_ready)
			(void)h264_dpb_flush(&pl->dpb, on_output, pl);
		pl->eos_pending = 0;
		pl->packet_eos = 1;
		return H264_STEP_PROGRESS;
	}
	return read_packet(pl);
}

/* The VE did not finish within the worker's limit. */
void h264_player_ve_timeout(struct h264_player *pl)
{
	if (!pl->pic_running || pl->ve.done)
		return;
	printf("viddec_h264: decode timeout\n");
	h264_ve_timeout(&pl->ve);
	picture_done(pl, 1);
}

static void ve_isr(h264_irqarg_t arg)
{
	struct h264_player *pl = (struct h264_player *)(uintptr_t)arg;

	if (h264_ve_isr(&pl->ve) && pl->ve_sem)
		h264_os_sem_give(pl->ve_sem);
}

#ifdef CR_HOST_TEST
void h264_player_irq(struct h264_player *pl)
{
	ve_isr((h264_irqarg_t)(uintptr_t)pl);
}
#endif

/* ---- task ---- */

static void worker(void *arg)
{
	struct h264_player *pl = arg;

	while (!pl->exit) {
		switch (h264_player_step(pl)) {
		case H264_STEP_VE:
			if (h264_os_sem_take(pl->ve_sem, VE_TIMEOUT_MS))
				h264_player_ve_timeout(pl);
			break;
		case H264_STEP_PAUSED:
			if (!pl->pause_acked) {
				pl->pause_acked = 1;
				h264_os_sem_give(pl->ack_sem);
			}
			(void)h264_os_sem_take(pl->wake_sem, H264_OS_FOREVER);
			break;
		case H264_STEP_IDLE:
		case H264_STEP_WAIT_DISPLAY:
		case H264_STEP_ERROR:
			(void)h264_os_sem_take(pl->wake_sem, POLL_MS);
			break;
		default:
			break;
		}
	}
	h264_os_sem_give(pl->done_sem);
#ifndef CR_HOST_TEST
	vTaskDelete(NULL);
#endif
}

/* ---- lifetime ---- */

static void destroy(struct h264_player *pl)
{
	if (pl->pool) {
		h264_os_invalidate(pl->pool, pl->pool_size);
		h264_os_free(pl->pool);
	}
	if (pl->irq)
		h264_os_irq_remove(H264_OS_IRQ_VE, ve_isr);
	if (pl->ops.detach)
		pl->ops.detach(pl->ops.ctx);
	h264_os_sem_delete(pl->ve_sem);
	h264_os_sem_delete(pl->wake_sem);
	h264_os_sem_delete(pl->ack_sem);
	h264_os_sem_delete(pl->done_sem);
	free(pl);
}

/* Playback 1.1: unmask and install the VE interrupt, take one pool for
 * everything the hardware touches, enable the VE, start the worker. The
 * instance starts paused. */
struct h264_player *h264_player_create(const struct h264_create *c)
{
	struct h264_player *pl;

	if (!c || !c->ops.read || !c->queue_size || !c->vbv_size || !c->nei_size)
		return NULL;
	pl = calloc(1, sizeof(*pl));
	if (!pl)
		return NULL;
	h264_dec_reset(&pl->dec);
	pl->ops = c->ops;
	pl->extra_fb = c->extra_fb;
	pl->frame_rate = c->frame_rate;
	pl->quick_mode = c->quick_mode;
	pl->rotate_enable = c->rotate_enable;
	pl->rotate_by_cfg = c->rotate_by_cfg;
	pl->rotate_type = c->rotate_type;
	pl->mirror_type = c->mirror_type;
	pl->showing = -1;
	pl->paused = 1;
	pl->ve_sem = h264_os_sem_create();
	pl->wake_sem = h264_os_sem_create();
	pl->ack_sem = h264_os_sem_create();
	pl->done_sem = h264_os_sem_create();
	if (!pl->ve_sem || !pl->wake_sem || !pl->ack_sem || !pl->done_sem)
		goto fail;
	h264_ve_unmask();
	if (h264_os_irq_install(H264_OS_IRQ_VE, ve_isr, (h264_irqarg_t)(uintptr_t)pl))
		goto fail;
	pl->irq = 1;
	pl->vbv_size = c->vbv_size;
	pl->mem_off = c->vbv_size + c->queue_size + c->nei_size;
	pl->pool_size = pl->mem_off + c->mem_size;
	pl->pool = h264_os_alloc(pl->pool_size, 256);
	if (!pl->pool) {
		printf("viddec_h264: no memory for the 0x%x-byte decoder pool\n",
		       (unsigned int)pl->pool_size);
		goto fail;
	}
	pl->pool_phys = h264_os_phys(pl->pool);
	pl->vbv = pl->pool;
	pl->vbv_phys = pl->pool_phys;
	pl->q.buf = (uint8_t *)h264_os_uncached(pl->pool) + c->vbv_size;
	pl->q.size = c->queue_size;
	pl->ve.queue_phys = pl->pool_phys + c->vbv_size;
	pl->nei_phys = pl->pool_phys + c->vbv_size + c->queue_size;
	h264_ve_enable();
	if (!c->no_task &&
	    h264_os_task_create(worker, pl, "AVC", c->task_prio, c->task_stack,
				&pl->task))
		goto fail;
	return pl;
fail:
	pl->ops.detach = NULL;		/* never attached */
	destroy(pl);
	return NULL;
}

int h264_player_pause(struct h264_player *pl, int pause, int display_pause)
{
	if (!pl)
		return 3;
	if (display_pause >= 0)
		pl->display_paused = display_pause != 0;
	if (pause >= 0) {
		int was = pl->paused;

		pl->paused = pause != 0;
		if (pl->paused && !was)
			pl->pause_acked = 0;
	}
	h264_os_sem_give(pl->wake_sem);
	if (pl->paused && pl->task && !pl->pause_acked &&
	    h264_os_sem_take(pl->ack_sem, 1000))
		printf("pause task wait timeout\n");
	return 0;
}

/* Playback 5: stop the worker, wait for the VE and reset it, free the
 * pool, remove the interrupt, detach from the display. A frame on screen
 * stays there (in freed memory) unless the caller turned the window off. */
int h264_player_release(struct h264_player *pl)
{
	if (!pl)
		return 3;
	/* The original sleeps 5 ticks before its stop sequence (playback 5,
	 * after closing its start-code DMA channel), so its display release
	 * comes 5 ms after the pause and the optional window off. Kept: the
	 * loader's Linux hand-off reprograms the main layer right after
	 * VIDDEC_RLS, and which line-meet applies the window off depends on
	 * this delay (black-box run of the original, 28 Nov 2026). */
	h264_os_sleep(5);
	if (pl->task) {
		pl->exit = 1;
		h264_os_sem_give(pl->wake_sem);
		(void)h264_os_sem_take(pl->done_sem, H264_OS_FOREVER);
	}
	(void)h264_ve_stop();
	destroy(pl);
	return 0;
}

void h264_player_snapshot(struct h264_player *pl, struct h264_player_state *st)
{
	memset(st, 0, sizeof(*st));
	h264_os_irq_disable();
	st->pending_main = pl->dq_len;
	st->displayed = pl->displayed;
	st->flags = pl->flags;
	st->last_pts_ticks = pl->last_pts;
	h264_os_irq_enable();
	st->decode_status = 1;
	st->width = pl->width;
	st->height = pl->height;
	st->sar_width = pl->dec.cur_sar_w ? pl->dec.cur_sar_w : 1;
	st->sar_height = pl->dec.cur_sar_h ? pl->dec.cur_sar_h : 1;
	st->frame_rate = pl->frame_rate;
	st->bottom_field_first = 1;	/* reported as top-field-first 0 */
	st->decoded = pl->decoded;
	st->decode_error = pl->decode_error;
	st->packet_eos = pl->packet_eos;
}
