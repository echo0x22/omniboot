// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv_h264dec.md (sections 4,
 * 6, 7 and 9)
 *
 * Register words of the H.264 core, command-queue records and their
 * encodings (storage slot, reference list map, weight table, scaling
 * lists, bitstream registers), frame-buffer geometry.
 */
#include "h264dec.h"

#define REG(off)	(0x2200u + (off))

/* one 8-byte record; byte 7 is left as it was */
static int q_rec(struct h264_q *q, uint32_t addr, uint32_t value, uint32_t op,
		 uint32_t be)
{
	uint8_t *r;

	if (q->used + 8 > q->size)
		return -1;		/* the original asserts */
	r = q->buf + q->used;
	r[0] = (uint8_t)value;
	r[1] = (uint8_t)(value >> 8);
	r[2] = (uint8_t)(value >> 16);
	r[3] = (uint8_t)(value >> 24);
	r[4] = (uint8_t)((addr & 0xf) << 4 | (be & 0xf));
	r[5] = (uint8_t)(addr >> 4);
	r[6] = (uint8_t)(op << 4 | ((addr >> 12) & 0xf));
	q->used += 8;
	return 0;
}

int h264_q_write(struct h264_q *q, uint32_t off, uint32_t value)
{
	return q_rec(q, REG(off), value, 1, 0xf);
}

int h264_q_wait(struct h264_q *q, uint32_t value, uint32_t be)
{
	return q_rec(q, REG(0x88), value, 4, be);	/* wait on CTRL_STATE */
}

/* 6.1 */
int h264_q_slot(struct h264_q *q, const struct h264_slot_info *si)
{
	uint32_t s = (si->slot & 31) << 8;

	if (!si->in_use)
		return 0;
	if ((si->y | si->c) & 511)
		return -1;		/* fatal assertion in the original */
	return h264_q_write(q, 0x44, 0x80000003u | s) ||
	       h264_q_write(q, 0x48, si->y) ||
	       h264_q_write(q, 0x44, 0x80000004u | s) ||
	       h264_q_write(q, 0x48, si->c) ||
	       h264_q_write(q, 0x44, 0x80000000u | s) ||
	       h264_q_write(q, 0x48, (uint32_t)si->top_poc) ||
	       h264_q_write(q, 0x44, 0x80000001u | s) ||
	       h264_q_write(q, 0x48, (uint32_t)si->bottom_poc) ||
	       h264_q_write(q, 0x44, 0x80000002u | s) ||
	       h264_q_write(q, 0x48, si->ref_info) ? -1 : 0;
}

/* 6.2: bits 30:21, 15:14 and 7:6 carried over from the previous word */
int h264_q_refmap(struct h264_q *q, const struct h264_refmap_entry *e,
		  unsigned int n)
{
	const uint32_t carry = 0x7fe0c0c0u;
	unsigned int i;
	uint32_t w;

	for (i = 0; i < n; i++) {
		w = (q->refmap_shadow & carry) | 0x80000000u |
		    (i & 31) << 16 | (e[i].l1_slot & 31) << 9 |
		    (e[i].l1_field & 1) << 8 | (e[i].l0_slot & 31) << 1 |
		    (e[i].l0_field & 1);
		if (h264_q_write(q, 0x40, w))
			return -1;
		q->refmap_shadow = w;
	}
	return 0;
}

static int32_t clamp128(int32_t v)
{
	return v < -128 ? -128 : v > 128 ? 128 : v;
}

uint32_t h264_weight_entry(int exist, uint32_t waddr, int32_t weight,
			   int32_t offset)
{
	return (uint32_t)(exist ? 1u : 0u) << 31 | (waddr & 0xff) << 16 |
	       ((uint32_t)clamp128(offset) & 0xff) << 8 |
	       ((uint32_t)clamp128(weight) & 0xff);
}

/* 6.3: PWT1, then entries 0, 3, 6, ... then the others ascending */
int h264_q_weights(struct h264_q *q, uint32_t pwt1, const uint32_t *entries,
		   unsigned int n, int apply)
{
	unsigned int i;

	if (h264_q_write(q, 0x10, pwt1))
		return -1;
	if (!apply || !n)
		return h264_q_write(q, 0x14, 0);
	for (i = 0; i < n; i += 3)
		if (h264_q_write(q, 0x14, entries[i]))
			return -1;
	for (i = 0; i < n; i++)
		if (i % 3 && h264_q_write(q, 0x14, entries[i]))
			return -1;
	return 0;
}

/* 6.4 */
int h264_q_scaling(struct h264_q *q, const uint8_t l4[6][16],
		   const uint8_t l8[2][64], int flat)
{
	unsigned int L, k, n;
	const uint8_t *e;

	if (flat)
		return h264_q_write(q, 0x18, 0x00800000u);
	for (L = 0; L < 8; L++) {
		e = L < 6 ? l4[L] : l8[L - 6];
		n = L < 6 ? 8 : 32;
		for (k = 0; k < n; k++)
			if (h264_q_write(q, 0x18, (L & 7) << 16 |
					 (k == 0 ? 1u : 0u) << 20 |
					 (uint32_t)e[2 * k + 1] << 8 | e[2 * k]))
				return -1;
	}
	return 0;
}

/* section 5 step 14 / section 7 */
int h264_q_bitstream(struct h264_q *q, uint32_t offset, uint32_t length,
		     uint32_t end, uint32_t base)
{
	return h264_q_write(q, 0x34, offset) || h264_q_write(q, 0x38, length) ||
	       h264_q_write(q, 0x3c, end) || h264_q_write(q, 0x30, base) ? -1 : 0;
}

/* ---- register words (4.2) ---- */

uint32_t h264_reg_sps(const struct h264_sps *s)
{
	return (s->pic_height_in_map_units_minus1 & 0xff) |
	       (s->pic_width_in_mbs_minus1 & 0xff) << 8 |
	       (s->direct_8x8_inference_flag & 1) << 16 |
	       (s->mb_adaptive_frame_field_flag & 1) << 17 |
	       (s->frame_mbs_only_flag & 1) << 18 |
	       (s->chroma_format_idc & 3) << 19 |
	       (s->level_idc & 0xff) << 21;
}

uint32_t h264_reg_pps(const struct h264_pps *p, const struct h264_dec *d)
{
	return (d->transform_8x8_mode & 1) |
	       (p->constrained_intra_pred_flag & 1) << 1 |
	       (p->weighted_bipred_idc & 3) << 2 |
	       (p->weighted_pred_flag & 1) << 4 |
	       (p->num_ref_idx_l1_default_active_minus1 & 31) << 5 |
	       (p->num_ref_idx_l0_default_active_minus1 & 31) << 10 |
	       (p->entropy_coding_mode_flag & 1) << 15 |
	       (p->redundant_pic_cnt_present_flag & 1) << 31;
}

uint32_t h264_reg_shs1(const struct h264_slice *s, uint32_t width_mbs,
		       int first_slice, uint32_t stale_direct)
{
	uint32_t type = s->slice_type == H264_B ? 1 :
			s->slice_type == H264_I || s->slice_type == H264_SI ? 2 : 0;
	uint32_t y = width_mbs ? s->first_mb_in_slice / width_mbs : 0;
	uint32_t x = width_mbs ? s->first_mb_in_slice % width_mbs : 0;

	return (s->cabac_init_idc & 3) | (stale_direct & 1) << 2 |
	       (s->bottom_field_flag & 1) << 3 | (s->field_pic_flag & 1) << 4 |
	       (first_slice ? 1u : 0u) << 5 | type << 8 |
	       (s->nal_ref_idc ? 1u : 0u) << 12 | (y & 0xff) << 16 |
	       (x & 0xff) << 24;
}

uint32_t h264_reg_qp(int32_t qp, int32_t cqp, int32_t cqp2)
{
	return ((uint32_t)qp & 0x3f) | ((uint32_t)cqp & 0x3f) << 8 |
	       ((uint32_t)cqp2 & 0x3f) << 16;
}

uint32_t h264_reg_ctrl(uint32_t width, int scaled_copy)
{
	return ((width + 15) >> 4) << 16 | 0x6000u | (scaled_copy ? 0x100u : 0);
}

/* ---- frame buffers (9) ---- */

uint32_t h264_fb_y_size(uint32_t w, uint32_t h)
{
	uint32_t wmb = (w + 15) >> 4, hmb = (h + 15) >> 4;

	return wmb * 512 * ((hmb + 1) / 2);
}

uint32_t h264_fb_c_size(uint32_t w, uint32_t h)
{
	uint32_t wmb = (w + 15) >> 4, hmb = (h + 15) >> 4;

	return wmb * 512 * ((((hmb + 1) / 2) + 1) / 2);
}

uint32_t h264_colocated_size(uint32_t w, uint32_t h, int direct_8x8)
{
	uint32_t mbs = ((w + 15) >> 4) * ((h + 15) >> 4);

	if (direct_8x8 && w * h > 921600)
		return (mbs + 384) * 32;
	return (mbs + 192) * 64;
}

uint32_t h264_fb_count(uint32_t dpb, uint32_t extra, uint32_t w, uint32_t h)
{
	uint32_t n = dpb + extra + (w * h <= 414720 ? 6 : w * h <= 921600 ? 3 : 0);

	return n > 19 ? 19 : n;
}
