// SPDX-License-Identifier: GPL-2.0-only
/* VF320 progressive boot pictures, from specs/libviddrv_h264dec.md §§4–6, 9. */
#include "h264dec.h"
#include "cr_io.h"

#define VE_TOP  0xb8802000u
#define VE_CORE 0xb8802200u

/* Section 7, contiguous Annex B input. Strip rbsp_trailing_bits from the
 * end; the hardware consumes the intervening slice data in its raw form. */
int h264_cavlc_window(const struct h264_bs *b, uint32_t packet_phys,
		      struct h264_slice_window *window)
{
	uint32_t start = packet_phys & ~255u;
	uint32_t end, bytes, stop_bit;
	uint8_t last;

	if (!b || !window || !b->ring || b->err || b->nal >= b->ring_size ||
	    b->nal_len > b->ring_size - b->nal || packet_phys >= 0x20000000u ||
	    b->ring_size > 0x20000000u - packet_phys)
		return -1;
	end = (packet_phys + b->ring_size + 255) & ~255u;
	if (end - start < b->ring_size + 8)
		end += 256;
	if ((end - 1) >> 28 != start >> 28)
		return -1;

	bytes = b->nal_len;
	while (bytes && !b->ring[b->nal + bytes - 1])
		bytes--;
	if (!bytes)
		return -1;
	last = b->ring[b->nal + bytes - 1];
	stop_bit = bytes * 8 - 1;
	while (!(last & 1)) {
		stop_bit--;
		last >>= 1;
	}
	if (b->pos >= stop_bit)
		return -1;
	window->offset = (packet_phys - start + b->nal) * 8 + b->pos;
	window->length = stop_bit - b->pos;
	/* bits 27:8 of the last byte, bit 28 of the start (spec 7) */
	window->end = ((end - 1) & 0x0fffff00u) | (start & 0x10000000u);
	window->base = (start & 0x0fffff00u) | 0x70000000u;
	return 0;
}

static int fits(const struct h264_q *q, unsigned int records)
{
	return q && q->buf && !(q->used & 7) && q->used <= q->size &&
	       records <= (q->size - q->used) / 8;
}

int h264_q_seed_slots(struct h264_q *q, const struct h264_slot_info *slots,
		      unsigned int count)
{
	unsigned int i;

	if (!slots || !count || count > 19 || !fits(q, 4 * count) || q->used)
		return -1;
	for (i = 0; i < count; i++)
		if ((slots[i].y | slots[i].c) & 511)
			return -1;
	for (i = 0; i < count; i++) {
		uint32_t cfg = 0x80000000u | i << 8;

		h264_q_write(q, 0x44, cfg | 3);
		h264_q_write(q, 0x48, slots[i].y);
		h264_q_write(q, 0x44, cfg | 4);
		h264_q_write(q, 0x48, slots[i].c);
	}
	return 0;
}

static uint32_t reg_shs2(const struct h264_slice *s, uint32_t override)
{
	return ((uint32_t)s->slice_beta_offset_div2 & 15) |
	       ((uint32_t)s->slice_alpha_c0_offset_div2 & 15) << 4 |
	       (s->disable_deblocking_filter_idc & 3) << 8 |
	       (override & 1) << 12 | (s->num_ref_idx_l1_active_minus1 & 31) << 16 |
	       (s->num_ref_idx_l0_active_minus1 & 31) << 24;
}

/* Produce the hardware list in prediction order and the storage mask in
 * buffer-index order. Repeated predictors need only one storage record set. */
static int resolve_storage(const struct h264_picture_buffers *fb, const uint8_t *list0,
			   unsigned int refs, struct h264_refmap_entry *map,
			   uint32_t *mask)
{
	uint32_t stores = 1u << fb->current, hw_slots = 0;
	unsigned int i, count = 0;

	for (i = 0; i < refs; i++) {
		unsigned int idx = list0[i];
		if (idx >= fb->count || idx == fb->current ||
		    (fb->slots[idx].ref_info & 3) >= 2 ||
		    ((fb->slots[idx].ref_info >> 4) & 3) >= 2)
			return -1;
		stores |= 1u << idx;
		map[i].l0_slot = fb->slots[idx].slot;
	}
	for (i = 0; i < fb->count; i++) {
		const struct h264_slot_info *slot = &fb->slots[i];

		/* With the 19-buffer layout, program all resident references. */
		if (fb->count == 19 && slot->in_use &&
		    ((slot->ref_info & 3) < 2 || ((slot->ref_info >> 4) & 3) < 2))
			stores |= 1u << i;
		if (!(stores & (1u << i)))
			continue;
		if (!slot->in_use || slot->slot >= (fb->count == 19 ? 18u : 32u) ||
		    ((slot->y | slot->c) & 511) || (hw_slots & (1u << slot->slot)))
			return -1;
		hw_slots |= 1u << slot->slot;
		count++;
	}
	*mask = stores;
	return (int)count;
}

int h264_q_slice(struct h264_q *q, const struct h264_dec *d,
		 const struct h264_slice *s, const struct h264_picture_buffers *fb,
		 const uint8_t *list0, unsigned int refs,
		 const struct h264_slice_window *window, int first)
{
	const struct h264_sps *sps;
	const struct h264_pps *pps;
	struct h264_refmap_entry map[32] = { { 0 } };
	uint8_t l4[6][16], l8[2][64];
	uint32_t stores, width_mbs, override;
	unsigned int i, records;
	int64_t qp;
	int flat, nstores;

	if (!q || !d || !s || !fb || !fb->slots || !window || !window->length ||
	    fb->current >= fb->count || fb->count > 19 || refs > 32 ||
	    (refs && !list0) || s->pps_id >= H264_MAX_PPS ||
	    d->active_pps != (int)s->pps_id)
		return -1;
	pps = &d->pps[s->pps_id];
	if (!pps->valid || pps->sps_id >= H264_MAX_SPS || d->active_sps != (int)pps->sps_id)
		return -1;
	sps = &d->sps[pps->sps_id];
	if (!sps->valid || !sps->frame_mbs_only_flag || s->field_pic_flag ||
	    sps->chroma_format_idc != 1 || sps->bit_depth_luma_minus8 ||
	    sps->bit_depth_chroma_minus8 || sps->pic_width_in_mbs_minus1 >= 255 ||
	    sps->pic_height_in_map_units_minus1 > 255)
		return -1;
	width_mbs = sps->pic_width_in_mbs_minus1 + 1;
	if (s->first_mb_in_slice >= width_mbs * (sps->pic_height_in_map_units_minus1 + 1))
		return -1;
	if (s->slice_type == H264_P) {
		if (!refs || refs - 1 != s->num_ref_idx_l0_active_minus1 ||
		    pps->weighted_pred_flag)
			return -1;
	} else if (s->slice_type != H264_I || refs) {
		return -1;
	}
	qp = 26LL + pps->pic_init_qp_minus26 + s->slice_qp_delta;
	if (qp < 0 || qp > 51)
		return -1;

	nstores = resolve_storage(fb, list0, refs, map, &stores);
	if (nstores < 0)
		return -1;

	flat = h264_select_matrices(sps, pps, l4, l8);
	/* 20 fixed writes/waits, optional MB_COUNT, scaling data, list0
	 * entries and ten records per programmed storage slot. Reserve them
	 * before changing any shadow, queue byte or direct VE register. */
	records = 20 + !!first + (flat ? 1 : 112) + refs + 10 * nstores;
	if (!fits(q, records))
		return -1;
	override = s->slice_type == H264_P ? s->num_ref_idx_active_override_flag :
					     q->override_shadow;
	h264_q_write(q, 0x00, h264_reg_sps(sps));
	h264_q_write(q, 0x04, h264_reg_pps(pps, d));
	h264_q_write(q, 0x08, h264_reg_shs1(s, width_mbs, first, 0));
	h264_q_write(q, 0x0c, reg_shs2(s, override));
	h264_q_weights(q, 0, NULL, 0, 0);
	h264_q_scaling(q, l4, l8, flat);
	h264_q_write(q, 0x1c, h264_reg_qp((int32_t)qp, pps->chroma_qp_index_offset,
					  pps->second_chroma_qp_index_offset));
	h264_q_write(q, 0xe8, (cr_rd32(VE_CORE + 0xe8) & ~0x7fu) | 20);
	cr_wr32(VE_TOP + 4, 0);
	h264_q_write(q, 0x80, h264_reg_ctrl(width_mbs * 16, fb->scaled));
	if (first)
		h264_q_write(q, 0x8c, cr_rd32(VE_CORE + 0x8c) & 0xffff0000u);
	h264_q_write(q, 0x50, fb->colocated);
	h264_q_write(q, 0x54, fb->neighbour);
	h264_q_refmap(q, map, refs);
	h264_q_slot(q, &fb->slots[fb->current]);
	for (i = 0; i < fb->count; i++)
		if (i != fb->current && (stores & (1u << i)))
			h264_q_slot(q, &fb->slots[i]);
	h264_q_write(q, 0x4c, fb->slots[fb->current].slot);
	h264_q_bitstream(q, window->offset, window->length, window->end, window->base);
	h264_q_write(q, 0x84, 15);
	h264_q_wait(q, 1, 1);
	h264_q_wait(q, 0x836fff00u, 0);
	h264_q_write(q, 0x88, 5);
	q->override_shadow = override;
	return 0;
}
