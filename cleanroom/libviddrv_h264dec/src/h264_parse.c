// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv_h264dec.md (8) and
 * ITU-T H.264 (syntax 7.3, semantics 7.4, picture order count 8.2.1)
 *
 * Bit reader with the original's emulation-prevention rule, SPS/PPS
 * parsing into persistent scratch records, scaling lists and matrix
 * selection, slice header, dec_ref_pic_marking, POC types 0/1/2, PPS/SPS
 * activation and the "stream changed" test.
 */
#include <stdio.h>
#include <string.h>
#include "h264dec.h"

/* ---------------- bit reader (spec 8.2) ---------------- */

void h264_bs_init(struct h264_bs *b, const uint8_t *ring, uint32_t ring_size,
		  uint32_t nal, uint32_t nal_len)
{
	b->ring = ring;
	b->ring_size = ring_size;
	b->nal = nal;
	b->nal_len = nal_len;
	b->pos = 0;
	b->zeros = 0;
	b->last_zero = -1;
	b->err = 0;
}

/* Exclude leading/trailing Annex B zero bytes from the raw NAL body. */
static uint32_t start_code(const uint8_t *packet, uint32_t size, uint32_t from,
			   uint32_t *prefix)
{
	uint32_t i, zeros = 0;

	for (i = from; i < size; i++) {
		if (packet[i] == 1 && zeros >= 2) {
			*prefix = i - zeros;
			return i + 1;
		}
		zeros = packet[i] == 0 ? zeros + 1 : 0;
	}
	*prefix = size - zeros;
	return UINT32_MAX;
}

int h264_annexb_next(const uint8_t *packet, uint32_t size, uint32_t *cursor,
		     uint8_t *header, struct h264_bs *b)
{
	uint32_t at, end, next;

	if (!packet || !cursor || !header || !b || *cursor > size || size > UINT32_MAX / 8)
		return -1;
	if (*cursor == size)
		return 0;
	at = start_code(packet, size, *cursor, &end);
	if (at >= size || (packet[at] & 0x80) || !(packet[at] & 31))
		return -1;
	next = start_code(packet, size, at + 1, &end);
	/* A final prefix with no header is diagnosed on the next call. */
	*cursor = next == UINT32_MAX ? size : end;
	*header = packet[at];
	h264_bs_init(b, packet, size, at + 1, end - (at + 1));
	return 1;
}

static uint32_t ring_addr(const struct h264_bs *b, uint32_t byte)
{
	uint32_t a = b->nal + byte;

	return a >= b->ring_size ? a - b->ring_size : a;
}

/* n (<= 32) payload bits; emulation-prevention bytes skipped on the fly */
static int getbits(struct h264_bs *b, unsigned int n, uint32_t *v)
{
	uint32_t p = b->pos, val = 0, byte, bit, a, take;
	unsigned int zeros = b->zeros;
	int64_t lastz = b->last_zero;
	uint8_t c;

	while (n) {
		byte = p >> 3;
		bit = p & 7;
		if (byte >= b->nal_len) {
			b->err = 1;
			return -1;	/* position not advanced */
		}
		a = ring_addr(b, byte);
		c = b->ring[a];
		if (bit == 0) {
			if (zeros >= 2 && c == 0x03) {
				zeros = 0;
				p += 8;
				continue;
			}
			if (c == 0) {
				if ((int64_t)a != lastz) {
					zeros++;
					lastz = a;
				}
			} else {
				zeros = 0;
			}
		}
		take = 8 - bit < n ? 8 - bit : n;
		val = (take == 32 ? 0 : val << take) |
		      ((uint32_t)(c >> (8 - bit - take)) & ((1u << take) - 1));
		p += take;
		n -= take;
	}
	b->pos = p;
	b->zeros = zeros;
	b->last_zero = lastz;
	*v = val;
	return 0;
}

int h264_bs_u(struct h264_bs *b, unsigned int n, uint32_t *v)
{
	if (n == 0) {
		*v = 0;
		return 0;
	}
	return getbits(b, n, v);
}

int h264_bs_ue(struct h264_bs *b, uint32_t *v)
{
	struct h264_bs save = *b;
	uint32_t bit = 0, info = 0;
	unsigned int lz = 0;

	for (;;) {
		if (getbits(b, 1, &bit))
			goto fail;
		if (bit)
			break;
		if (++lz > 31)
			goto fail;
	}
	if (lz && getbits(b, lz, &info))
		goto fail;
	/* ue = 2^(len/2) + info - 1, len = 2 lz + 1 code bits (EPBs excluded) */
	*v = (uint32_t)((1ull << lz) + info - 1);
	return 0;
fail:
	save.err = 1;
	*b = save;
	return -1;
}

int h264_bs_se(struct h264_bs *b, int32_t *v)
{
	uint32_t ue;
	uint64_t k;

	if (h264_bs_ue(b, &ue))
		return -1;
	k = (uint64_t)ue + 1;
	*v = (k & 1) ? -(int32_t)(k / 2) : (int32_t)(k / 2);
	return 0;
}

int h264_bs_more_data_pps(const struct h264_bs *b)
{
	uint32_t byte = b->pos >> 3, sh = 7 - (b->pos & 7);
	uint8_t c;

	if (byte >= b->nal_len)
		return -1;
	if (byte != b->nal_len - 1)
		return 1;
	/* the original reads this byte without ring wrap; wrapped here so
	 * that no byte outside the ring is read (STATUS.md) */
	c = b->ring[ring_addr(b, byte)];
	if (!((c >> sh) & 1))
		return 1;
	return (c & ((1u << sh) - 1)) ? 1 : 0;
}

/* ---------------- helpers ---------------- */

#define U(n, dst)  do { uint32_t _v; if (h264_bs_u(b, (n), &_v)) return -1; \
			(dst) = _v; } while (0)
#define UE(dst)    do { uint32_t _v; if (h264_bs_ue(b, &_v)) return -1; \
			(dst) = _v; } while (0)
#define SE(dst)    do { int32_t _v; if (h264_bs_se(b, &_v)) return -1; \
			(dst) = _v; } while (0)

static const uint8_t zz4[16] = { 0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7,
				 11, 14, 15 };
static const uint8_t zz8[64] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18,
	11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
	28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

/* H.264 Table 7-3 / 7-4 defaults, in zig-zag scan order */
static const uint8_t def4_intra_zz[16] = { 6, 13, 13, 20, 20, 20, 28, 28, 28,
	28, 32, 32, 32, 37, 37, 42 };
static const uint8_t def4_inter_zz[16] = { 10, 14, 14, 20, 20, 20, 24, 24, 24,
	24, 27, 27, 27, 30, 30, 34 };
static const uint8_t def8_intra_zz[64] = { 6, 10, 10, 13, 11, 13, 16, 16, 16,
	16, 18, 18, 18, 18, 18, 23, 23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25,
	25, 27, 27, 27, 27, 27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31,
	31, 31, 31, 31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40,
	42 };
static const uint8_t def8_inter_zz[64] = { 9, 13, 13, 15, 13, 15, 17, 17, 17,
	17, 19, 19, 19, 19, 19, 21, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22,
	22, 24, 24, 24, 24, 24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27,
	27, 27, 27, 27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33,
	35 };

static void raster4(uint8_t *dst, const uint8_t *zz_vals)
{
	int j;

	for (j = 0; j < 16; j++)
		dst[zz4[j]] = zz_vals[j];
}

static void raster8(uint8_t *dst, const uint8_t *zz_vals)
{
	int j;

	for (j = 0; j < 64; j++)
		dst[zz8[j]] = zz_vals[j];
}

/* JM scaling_list(): delta via se(v), next = (last + delta + 256) % 256
 * with C's signed remainder, "use default" when the first scanned entry
 * gives next = 0; entries stored de-zigzagged */
static int scaling_list(struct h264_bs *b, uint8_t *list, int size,
			uint8_t *use_default)
{
	const uint8_t *zz = size == 16 ? zz4 : zz8;
	int last = 8, next = 8, j, scanj;
	int32_t delta;

	*use_default = 0;
	for (j = 0; j < size; j++) {
		scanj = zz[j];
		if (next != 0) {
			SE(delta);
			next = (last + (int)delta + 256) % 256;
			*use_default = (scanj == 0 && next == 0);
		}
		list[scanj] = (uint8_t)(next == 0 ? last : next);
		last = list[scanj];
	}
	return 0;
}

static int scaling_lists(struct h264_bs *b, struct h264_scaling *sl, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		U(1, sl->present[i]);
		if (!sl->present[i])
			continue;
		if (i < 6) {
			if (scaling_list(b, sl->l4[i], 16, &sl->use_default[i]))
				return -1;
		} else if (scaling_list(b, sl->l8[i - 6], 64,
					&sl->use_default[i])) {
			return -1;
		}
	}
	return 0;
}

/* ---------------- SPS (spec 8.1, ITU-T 7.3.2.1) ---------------- */

static int hrd(struct h264_bs *b, struct h264_hrd *h)
{
	uint32_t i, x;

	UE(h->cpb_cnt_minus1);
	U(4, h->bit_rate_scale);
	U(4, h->cpb_size_scale);
	if (h->cpb_cnt_minus1 >= 32)
		return -2;			/* rejected */
	for (i = 0; i <= h->cpb_cnt_minus1; i++) {
		UE(x);
		UE(x);
		U(1, x);
		(void)x;	/* per-CPB values are not used by the decoder */
	}
	U(5, h->initial_cpb_removal_delay_length_minus1);
	U(5, h->cpb_removal_delay_length_minus1);
	U(5, h->dpb_output_delay_length_minus1);
	U(5, h->time_offset_length);
	return 0;
}

static int vui(struct h264_bs *b, struct h264_vui *v)
{
	int r;

	v->matrix_coefficients = 0;
	v->video_full_range_flag = 0;
	U(1, v->aspect_ratio_info_present_flag);
	if (v->aspect_ratio_info_present_flag) {
		U(8, v->aspect_ratio_idc);
		if (v->aspect_ratio_idc == 255) {
			U(16, v->sar_width);
			U(16, v->sar_height);
		}
	}
	U(1, v->overscan_info_present_flag);
	if (v->overscan_info_present_flag)
		U(1, v->overscan_appropriate_flag);
	U(1, v->video_signal_type_present_flag);
	if (v->video_signal_type_present_flag) {
		U(3, v->video_format);
		U(1, v->video_full_range_flag);
		U(1, v->colour_description_present_flag);
		if (v->colour_description_present_flag) {
			U(8, v->colour_primaries);
			U(8, v->transfer_characteristics);
			U(8, v->matrix_coefficients);
		}
	}
	U(1, v->chroma_loc_info_present_flag);
	if (v->chroma_loc_info_present_flag) {
		UE(v->chroma_sample_loc_type_top);
		UE(v->chroma_sample_loc_type_bottom);
	}
	U(1, v->timing_info_present_flag);
	if (v->timing_info_present_flag) {
		U(32, v->num_units_in_tick);
		U(32, v->time_scale);
		U(1, v->fixed_frame_rate_flag);
	}
	U(1, v->nal_hrd_present);
	if (v->nal_hrd_present && (r = hrd(b, &v->nal_hrd)))
		return r;
	U(1, v->vcl_hrd_present);
	if (v->vcl_hrd_present && (r = hrd(b, &v->vcl_hrd)))
		return r;
	if (v->nal_hrd_present || v->vcl_hrd_present)
		U(1, v->low_delay_hrd_flag);
	U(1, v->pic_struct_present_flag);
	U(1, v->bitstream_restriction_flag);
	if (v->bitstream_restriction_flag) {
		U(1, v->motion_vectors_over_pic_boundaries_flag);
		UE(v->max_bytes_per_pic_denom);
		UE(v->max_bits_per_mb_denom);
		UE(v->log2_max_mv_length_horizontal);
		UE(v->log2_max_mv_length_vertical);
		UE(v->max_num_reorder_frames);
		UE(v->max_dec_frame_buffering);
	}
	return 0;
}

static int sps_body(struct h264_dec *d, struct h264_bs *b, struct h264_sps *s)
{
	uint32_t i;
	int r;

	U(8, s->profile_idc);
	U(8, s->constraint_flags);
	U(8, s->level_idc);
	UE(s->id);
	if (s->profile_idc != 66 && s->profile_idc != 77 &&
	    s->profile_idc != 88 && s->profile_idc != 100 &&
	    s->profile_idc != 110) {
		printf("hw not support %d\n", (int)s->profile_idc);
		return -2;
	}
	if (s->id > 31)
		s->id = 0;
	s->chroma_format_idc = 1;
	s->bit_depth_luma_minus8 = 0;
	s->bit_depth_chroma_minus8 = 0;
	d->lossless_qpprime = 0;
	d->residue_transform = 0;
	if (s->profile_idc == 100 || s->profile_idc == 110) {
		UE(s->chroma_format_idc);
		if (s->chroma_format_idc == 3) {
			U(1, s->separate_colour_plane_flag);
			d->residue_transform = s->separate_colour_plane_flag;
		}
		UE(s->bit_depth_luma_minus8);
		UE(s->bit_depth_chroma_minus8);
		U(1, s->qpprime_y_zero_transform_bypass_flag);
		d->lossless_qpprime = s->qpprime_y_zero_transform_bypass_flag;
		U(1, s->seq_scaling_matrix_present_flag);
		if (s->seq_scaling_matrix_present_flag &&
		    scaling_lists(b, &s->sl, 8))
			return -1;
	} else {
		s->seq_scaling_matrix_present_flag = 0;
	}
	UE(s->log2_max_frame_num_minus4);
	UE(s->pic_order_cnt_type);
	if (s->pic_order_cnt_type == 0) {
		UE(s->log2_max_pic_order_cnt_lsb_minus4);
	} else if (s->pic_order_cnt_type == 1) {
		U(1, s->delta_pic_order_always_zero_flag);
		SE(s->offset_for_non_ref_pic);
		SE(s->offset_for_top_to_bottom_field);
		UE(s->num_ref_frames_in_pic_order_cnt_cycle);
		if (s->num_ref_frames_in_pic_order_cnt_cycle > 256)
			return -2;
		for (i = 0; i < s->num_ref_frames_in_pic_order_cnt_cycle; i++)
			SE(s->offset_for_ref_frame[i]);
	}
	UE(s->max_num_ref_frames);
	U(1, s->gaps_in_frame_num_value_allowed_flag);
	UE(s->pic_width_in_mbs_minus1);
	UE(s->pic_height_in_map_units_minus1);
	U(1, s->frame_mbs_only_flag);
	if (!s->frame_mbs_only_flag)
		U(1, s->mb_adaptive_frame_field_flag);
	else
		s->mb_adaptive_frame_field_flag = 0;
	U(1, s->direct_8x8_inference_flag);
	U(1, s->frame_cropping_flag);
	if (s->frame_cropping_flag) {	/* else: previous offsets kept */
		UE(s->crop_left);
		UE(s->crop_right);
		UE(s->crop_top);
		UE(s->crop_bottom);
	}
	U(1, s->vui_parameters_present_flag);
	if (s->vui_parameters_present_flag && (r = vui(b, &s->vui)))
		return r;
	return 0;
}

int h264_parse_sps(struct h264_dec *d, struct h264_bs *b)
{
	struct h264_sps *s = &d->sps_scratch;	/* never cleared */
	int r = sps_body(d, b, s);

	if (r)
		return r;
	s->valid = 1;
	d->sps[s->id] = *s;
	return 0;
}

/* ---------------- PPS (spec 8.1, ITU-T 7.3.2.2) ---------------- */

int h264_parse_pps(struct h264_dec *d, struct h264_bs *b)
{
	struct h264_pps *p = &d->pps_scratch;	/* never cleared */
	int more;

	UE(p->id);
	if (p->id > 255)
		p->id = 0;
	UE(p->sps_id);
	if (p->sps_id > 31)
		p->sps_id = 0;
	U(1, p->entropy_coding_mode_flag);
	U(1, p->bottom_field_pic_order_in_frame_present_flag);
	UE(p->num_slice_groups_minus1);
	if (p->num_slice_groups_minus1 != 0)
		return -2;			/* FMO not supported */
	UE(p->num_ref_idx_l0_default_active_minus1);
	UE(p->num_ref_idx_l1_default_active_minus1);
	U(1, p->weighted_pred_flag);
	U(2, p->weighted_bipred_idc);
	SE(p->pic_init_qp_minus26);
	SE(p->pic_init_qs_minus26);
	SE(p->chroma_qp_index_offset);
	U(1, p->deblocking_filter_control_present_flag);
	U(1, p->constrained_intra_pred_flag);
	U(1, p->redundant_pic_cnt_present_flag);
	more = h264_bs_more_data_pps(b);
	if (more < 0)
		return -2;
	if (more) {
		U(1, p->transform_8x8_mode_flag);
		U(1, p->pic_scaling_matrix_present_flag);
		if (p->pic_scaling_matrix_present_flag &&
		    scaling_lists(b, &p->sl, 6 + 2 * (int)p->transform_8x8_mode_flag))
			return -1;
		SE(p->second_chroma_qp_index_offset);
	} else {
		p->transform_8x8_mode_flag = 0;
		p->pic_scaling_matrix_present_flag = 0;
		p->second_chroma_qp_index_offset = p->chroma_qp_index_offset;
	}
	p->valid = 1;
	d->pps[p->id] = *p;
	return 0;
}

/* ---------------- matrices (spec 8.1) ---------------- */

static void pick(int list, const struct h264_scaling *sl, uint8_t *out)
{
	int is8 = list >= 6;

	if (!sl->use_default[list]) {
		memcpy(out, is8 ? sl->l8[list - 6] : sl->l4[list], is8 ? 64 : 16);
		return;
	}
	if (is8)
		raster8(out, list == 6 ? def8_intra_zz : def8_inter_zz);
	else
		raster4(out, list < 3 ? def4_intra_zz : def4_inter_zz);
}

static void rule_a(int list, uint8_t l4[6][16], uint8_t l8[2][64])
{
	if (list == 0)
		raster4(l4[0], def4_intra_zz);
	else if (list == 3)
		raster4(l4[3], def4_inter_zz);
	else if (list < 6)
		memcpy(l4[list], l4[list - 1], 16);
	else
		raster8(l8[list - 6], list == 6 ? def8_intra_zz : def8_inter_zz);
}

int h264_select_matrices(const struct h264_sps *sps, const struct h264_pps *pps,
			 uint8_t l4[6][16], uint8_t l8[2][64])
{
	int s_has = sps && sps->seq_scaling_matrix_present_flag;
	int p_has = pps && pps->pic_scaling_matrix_present_flag;
	int i;

	if (!s_has && !p_has) {
		memset(l4, 16, 6 * 16);
		memset(l8, 16, 2 * 64);
		return 1;			/* flat */
	}
	if (s_has)
		for (i = 0; i < 8; i++) {
			if (sps->sl.present[i])
				pick(i, &sps->sl, i < 6 ? l4[i] : l8[i - 6]);
			else
				rule_a(i, l4, l8);
		}
	if (p_has)
		for (i = 0; i < 8; i++) {
			if (i < 6 + 2 * (int)pps->transform_8x8_mode_flag &&
			    pps->sl.present[i])
				pick(i, &pps->sl, i < 6 ? l4[i] : l8[i - 6]);
			else if (!s_has)
				rule_a(i, l4, l8);
			else if (i != 0 && i != 3 && i < 6)
				memcpy(l4[i], l4[i - 1], 16);
			/* else: lists 0, 3 and 8x8 keep the SPS choice */
		}
	return 0;
}

/* ---------------- slice header (spec 8.1, ITU-T 7.3.3) ---------------- */

static int pred_weight_table(struct h264_bs *b, const struct h264_sps *sps,
			     struct h264_slice *s)
{
	uint32_t l, i, n, f;
	int c;

	UE(s->luma_log2_weight_denom);
	if (sps->chroma_format_idc != 0)
		UE(s->chroma_log2_weight_denom);
	for (l = 0; l < (s->slice_type == H264_B ? 2u : 1u); l++) {
		n = (l ? s->num_ref_idx_l1_active_minus1 :
			 s->num_ref_idx_l0_active_minus1) + 1;
		for (i = 0; i < n && i < 32; i++) {
			s->luma_weight[l][i] = 1 << s->luma_log2_weight_denom;
			s->luma_offset[l][i] = 0;
			U(1, f);
			s->luma_weight_flag[l][i] = (uint8_t)f;
			if (f) {
				SE(s->luma_weight[l][i]);
				SE(s->luma_offset[l][i]);
			}
			if (sps->chroma_format_idc == 0)
				continue;
			U(1, f);
			s->chroma_weight_flag[l][i] = (uint8_t)f;
			for (c = 0; c < 2; c++) {
				s->chroma_weight[l][i][c] =
					1 << s->chroma_log2_weight_denom;
				s->chroma_offset[l][i][c] = 0;
				if (f) {
					SE(s->chroma_weight[l][i][c]);
					SE(s->chroma_offset[l][i][c]);
				}
			}
		}
		if (n > 32)
			return -1;
	}
	return 0;
}

static int dec_ref_pic_marking(struct h264_bs *b, struct h264_slice *s)
{
	struct h264_mmco *m;
	uint32_t op;

	s->n_mmco = 0;
	s->has_mmco5 = 0;
	if (s->idr) {
		U(1, s->no_output_of_prior_pics_flag);
		U(1, s->long_term_reference_flag);
		return 0;
	}
	U(1, s->adaptive_ref_pic_marking_mode_flag);
	if (!s->adaptive_ref_pic_marking_mode_flag)
		return 0;
	for (;;) {
		UE(op);
		if (op == 0)
			return 0;
		if (s->n_mmco >= H264_MMCO_MAX)
			return -3;	/* the original's 34th entry overflows
					 * its table (spec 10.7): stop at 33 */
		m = &s->mmco[s->n_mmco++];
		memset(m, 0, sizeof(*m));
		m->op = op;
		if (op == 1 || op == 3)
			UE(m->difference_of_pic_nums_minus1);
		if (op == 2)
			UE(m->long_term_pic_num);
		if (op == 3 || op == 6)
			UE(m->long_term_frame_idx);
		if (op == 4)
			UE(m->max_long_term_frame_idx_plus1);
		if (op == 5)
			s->has_mmco5 = 1;
		if (op > 6)
			return -1;
	}
}

int h264_parse_slice(struct h264_dec *d, struct h264_bs *b, uint32_t nal_ref_idc,
		     uint32_t nal_unit_type, struct h264_slice *s)
{
	const struct h264_pps *pps;
	const struct h264_sps *sps;
	uint32_t l, n;
	int r;

	memset(s, 0, sizeof(*s));
	s->nal_ref_idc = nal_ref_idc;
	s->nal_unit_type = nal_unit_type;
	s->idr = nal_unit_type == 5;
	UE(s->first_mb_in_slice);
	UE(s->slice_type);
	if (s->slice_type >= 5)
		s->slice_type -= 5;
	if (s->slice_type > 4)
		return -1;
	UE(s->pps_id);
	if (s->pps_id >= 256)
		s->pps_id = 0;
	pps = &d->pps[s->pps_id];
	if (!pps->valid || !d->sps[pps->sps_id].valid)
		return -1;
	sps = &d->sps[pps->sps_id];
	if (sps->separate_colour_plane_flag && sps->chroma_format_idc == 3)
		U(2, s->colour_plane_id);
	U(sps->log2_max_frame_num_minus4 + 4, s->frame_num);
	if (!sps->frame_mbs_only_flag) {
		U(1, s->field_pic_flag);
		if (s->field_pic_flag)
			U(1, s->bottom_field_flag);
	}
	if (s->idr)
		UE(s->idr_pic_id);
	if (sps->pic_order_cnt_type == 0) {
		U(sps->log2_max_pic_order_cnt_lsb_minus4 + 4,
		  s->pic_order_cnt_lsb);
		if (pps->bottom_field_pic_order_in_frame_present_flag &&
		    !s->field_pic_flag)
			SE(s->delta_pic_order_cnt_bottom);
	}
	if (sps->pic_order_cnt_type == 1 &&
	    !sps->delta_pic_order_always_zero_flag) {
		SE(s->delta_pic_order_cnt[0]);
		if (pps->bottom_field_pic_order_in_frame_present_flag &&
		    !s->field_pic_flag)
			SE(s->delta_pic_order_cnt[1]);
	}
	if (pps->redundant_pic_cnt_present_flag)
		UE(s->redundant_pic_cnt);
	if (s->slice_type == H264_B)
		U(1, s->direct_spatial_mv_pred_flag);
	s->num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;
	s->num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;
	if (s->slice_type == H264_P || s->slice_type == H264_SP ||
	    s->slice_type == H264_B) {
		U(1, s->num_ref_idx_active_override_flag);
		if (s->num_ref_idx_active_override_flag) {
			UE(s->num_ref_idx_l0_active_minus1);
			if (s->slice_type == H264_B)
				UE(s->num_ref_idx_l1_active_minus1);
		}
	}
	if (s->num_ref_idx_l0_active_minus1 > 31 ||
	    s->num_ref_idx_l1_active_minus1 > 31)
		return -1;
	/* ref_pic_list_modification (7.3.3.1) */
	for (l = 0; l < 2; l++) {
		if (s->slice_type == H264_I || s->slice_type == H264_SI ||
		    (l == 1 && s->slice_type != H264_B))
			break;
		U(1, s->rplm_flag[l]);
		if (!s->rplm_flag[l])
			continue;
		for (n = 0;; n++) {
			uint32_t idc;

			UE(idc);
			if (idc == 3)
				break;
			if (idc > 5 || n >= 33)
				return -1;
			s->rplm[l][n].idc = idc;
			UE(s->rplm[l][n].value);
			s->n_rplm[l] = n + 1;
		}
	}
	if ((pps->weighted_pred_flag &&
	     (s->slice_type == H264_P || s->slice_type == H264_SP)) ||
	    (pps->weighted_bipred_idc == 1 && s->slice_type == H264_B)) {
		if ((r = pred_weight_table(b, sps, s)))
			return r;
	}
	if (nal_ref_idc && (r = dec_ref_pic_marking(b, s)))
		return r;
	if (pps->entropy_coding_mode_flag && s->slice_type != H264_I &&
	    s->slice_type != H264_SI)
		UE(s->cabac_init_idc);
	SE(s->slice_qp_delta);
	if (s->slice_type == H264_SP || s->slice_type == H264_SI) {
		if (s->slice_type == H264_SP)
			U(1, s->sp_for_switch_flag);
		SE(s->slice_qs_delta);
	}
	if (pps->deblocking_filter_control_present_flag) {
		UE(s->disable_deblocking_filter_idc);
		if (s->disable_deblocking_filter_idc != 1) {
			SE(s->slice_alpha_c0_offset_div2);
			SE(s->slice_beta_offset_div2);
		}
	}
	s->header_bits = b->pos;
	return 0;
}

/* ---------------- activation and "stream changed" (spec 8.1) ---------- */

void h264_dec_reset(struct h264_dec *d)
{
	memset(d, 0, sizeof(*d));
	d->active_sps = -1;
	d->active_pps = -1;
}

int h264_activate(struct h264_dec *d, uint32_t pps_id)
{
	const struct h264_pps *p;

	if (pps_id >= H264_MAX_PPS || !d->pps[pps_id].valid)
		return -1;
	p = &d->pps[pps_id];
	if (!d->sps[p->sps_id].valid)
		return -1;
	if (d->active_pps != (int)pps_id)
		d->transform_8x8_mode = p->transform_8x8_mode_flag;
	d->active_pps = (int)pps_id;
	d->active_sps = (int)p->sps_id;
	return 0;
}

static const uint16_t sar_tab[17][2] = { { 0, 1 }, { 1, 1 }, { 12, 11 },
	{ 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 }, { 20, 11 }, { 32, 11 },
	{ 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 }, { 4, 3 },
	{ 3, 2 }, { 2, 1 } };

int h264_sar(const struct h264_sps *s, uint32_t *w, uint32_t *h)
{
	uint32_t idc;

	if (!s->vui_parameters_present_flag ||
	    !s->vui.aspect_ratio_info_present_flag) {
		*w = *h = 1;
		return 0;
	}
	idc = s->vui.aspect_ratio_idc;
	if (idc == 255) {
		*w = s->vui.sar_width;
		*h = s->vui.sar_height;
		return 0;
	}
	if (idc <= 16) {
		*w = sar_tab[idc][0];
		*h = sar_tab[idc][1];
		return 0;
	}
	return -1;				/* reserved 17..254 */
}

static void stream_params(const struct h264_sps *s, uint32_t p[8])
{
	p[0] = s->profile_idc;
	p[1] = s->level_idc;
	p[2] = 16 * (s->pic_width_in_mbs_minus1 + 1);
	p[3] = 16 * (s->pic_height_in_map_units_minus1 + 1) *
	       (2 - s->frame_mbs_only_flag);
	p[4] = s->max_num_ref_frames;
	p[5] = 1u << (s->log2_max_frame_num_minus4 + 4);
}

int h264_stream_changed(const struct h264_dec *d, const struct h264_sps *s)
{
	uint32_t p[8], w, h;

	if (h264_sar(s, &w, &h))
		return 0;			/* reserved idc: "unchanged" */
	stream_params(s, p);
	return p[0] != d->cur_profile || p[1] != d->cur_level ||
	       p[2] != d->cur_width || p[3] != d->cur_height ||
	       p[4] != d->cur_dpb_frames || p[5] != d->cur_max_frame_num ||
	       w != d->cur_sar_w || h != d->cur_sar_h;
}

void h264_stream_adopt(struct h264_dec *d, const struct h264_sps *s)
{
	uint32_t p[8];

	stream_params(s, p);
	d->cur_profile = p[0];
	d->cur_level = p[1];
	d->cur_width = p[2];
	d->cur_height = p[3];
	d->cur_dpb_frames = p[4];
	d->cur_max_frame_num = p[5];
	if (h264_sar(s, &d->cur_sar_w, &d->cur_sar_h))
		d->cur_sar_w = d->cur_sar_h = 0;
}

/* ---------------- picture order count (ITU-T H.264 8.2.1) ---------------- */

int h264_poc(struct h264_dec *d, const struct h264_slice *s, int32_t *top,
	     int32_t *bottom)
{
	const struct h264_pps *pps = &d->pps[s->pps_id];
	const struct h264_sps *sps = &d->sps[pps->sps_id];
	int32_t max_frame_num = 1 << (sps->log2_max_frame_num_minus4 + 4);
	int32_t fno = 0, t = 0, btm = 0, temp;
	int32_t prev_fno;
	uint32_t i;

	if (!pps->valid || !sps->valid)
		return -1;
	prev_fno = d->prev_frame_num_offset;	/* 0 after MMCO 5 */
	if (sps->pic_order_cnt_type != 0) {
		if (s->idr)
			fno = 0;
		else if (d->prev_frame_num > (int32_t)s->frame_num)
			fno = prev_fno + max_frame_num;
		else
			fno = prev_fno;
	}
	switch (sps->pic_order_cnt_type) {
	case 0: {
		int32_t max_lsb = 1 << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4);
		int32_t lsb = (int32_t)s->pic_order_cnt_lsb, pmsb, plsb, msb;

		if (s->idr) {
			pmsb = plsb = 0;
		} else if (d->prev_ref_has_mmco5) {
			pmsb = 0;
			plsb = d->prev_ref_bottom_field ? 0 : d->prev_ref_top_poc;
		} else {
			pmsb = d->prev_poc_msb;
			plsb = d->prev_poc_lsb;
		}
		if (lsb < plsb && plsb - lsb >= max_lsb / 2)
			msb = pmsb + max_lsb;
		else if (lsb > plsb && lsb - plsb > max_lsb / 2)
			msb = pmsb - max_lsb;
		else
			msb = pmsb;
		t = msb + lsb;
		btm = s->field_pic_flag ? msb + lsb :
					  t + s->delta_pic_order_cnt_bottom;
		if (s->nal_ref_idc) {
			d->prev_poc_msb = msb;
			d->prev_poc_lsb = lsb;
		}
		break;
	}
	case 1: {
		int32_t abs_fn, expected = 0, cycle = 0;
		uint32_t n = sps->num_ref_frames_in_pic_order_cnt_cycle;

		abs_fn = n ? fno + (int32_t)s->frame_num : 0;
		if (!s->nal_ref_idc && abs_fn > 0)
			abs_fn--;
		for (i = 0; i < n; i++)
			cycle += sps->offset_for_ref_frame[i];
		if (abs_fn > 0) {
			int32_t cnt = (abs_fn - 1) / (int32_t)n;
			int32_t in = (abs_fn - 1) % (int32_t)n;

			expected = cnt * cycle;
			for (i = 0; i <= (uint32_t)in; i++)
				expected += sps->offset_for_ref_frame[i];
		}
		if (!s->nal_ref_idc)
			expected += sps->offset_for_non_ref_pic;
		if (!s->field_pic_flag) {
			t = expected + s->delta_pic_order_cnt[0];
			btm = t + sps->offset_for_top_to_bottom_field +
			      s->delta_pic_order_cnt[1];
		} else if (!s->bottom_field_flag) {
			t = btm = expected + s->delta_pic_order_cnt[0];
		} else {
			t = btm = expected + sps->offset_for_top_to_bottom_field +
				  s->delta_pic_order_cnt[0];
		}
		break;
	}
	case 2:
		if (s->idr)
			temp = 0;
		else if (!s->nal_ref_idc)
			temp = 2 * (fno + (int32_t)s->frame_num) - 1;
		else
			temp = 2 * (fno + (int32_t)s->frame_num);
		t = btm = temp;
		break;
	default:
		return -1;
	}
	/* state for the next picture */
	d->prev_frame_num = (int32_t)s->frame_num;
	d->prev_frame_num_offset = fno;
	if (s->nal_ref_idc) {
		d->prev_ref_has_mmco5 = (int32_t)s->has_mmco5;
		d->prev_ref_bottom_field = (int32_t)(s->field_pic_flag &&
						     s->bottom_field_flag);
		if (s->has_mmco5) {
			/* 8.2.1: after MMCO 5 the picture's POCs are relative */
			temp = s->field_pic_flag ? (s->bottom_field_flag ? btm : t) :
				(t < btm ? t : btm);
			d->prev_ref_top_poc = t - temp;
			d->prev_frame_num = 0;
			d->prev_frame_num_offset = 0;
		}
	}
	*top = t;
	*bottom = btm;
	return 0;
}

#ifdef CR_HOST_TEST
int h264_test_drpm(struct h264_bs *b, struct h264_slice *s)
{
	return dec_ref_pic_marking(b, s);
}
#endif
