// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libviddrv_h264dec: the bit-reader table,
 * the MMCO overflow case (stopped at 33 entries, as the spec recommends)
 * and queue vectors 1-5 of specs/libviddrv_h264dec.md section 10, the
 * per-picture register words of its 1280x720 example, plus parameter-set
 * storage rules (8.1), scaling-matrix selection, slice headers, POC types
 * 0/1/2 (ITU-T H.264 8.2.1), activation and the "stream changed" test.
 */
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "h264dec.h"

TEST_GLOBALS;

/* ---- device registry stubs for viddec_h264_attach ---- */
static uint8_t devmem[100];
static int n_reg;
void *dev_alloc(const char *name, uint32_t class, uint32_t size)
{
	CHECK(!strcmp(name, "DECV_AVC_0"));
	CHECK_EQ(class, 0x01010000);
	CHECK_EQ(size, 100);
	memset(devmem, 0xaa, sizeof(devmem));
	return devmem;
}

int dev_register(void *dev)
{
	n_reg++;
	return 0;
}

/* ---- bit writer ---- */
struct bw {
	uint8_t b[512];
	unsigned int n;		/* bits */
};

static void put(struct bw *w, uint32_t v, unsigned int bits)
{
	while (bits--) {
		if ((v >> bits) & 1)
			w->b[w->n >> 3] |= (uint8_t)(0x80 >> (w->n & 7));
		w->n++;
	}
}

static void ue(struct bw *w, uint32_t v)
{
	uint64_t x = (uint64_t)v + 1;
	unsigned int len = 0;

	while ((x >> len) > 1)
		len++;
	put(w, 0, len);
	put(w, (uint32_t)x, len + 1);
}

static void se(struct bw *w, int32_t v)
{
	ue(w, v > 0 ? (uint32_t)(2 * v - 1) : (uint32_t)(-2 * v));
}

static void trailing(struct bw *w)
{
	put(w, 1, 1);
	while (w->n & 7)
		put(w, 0, 1);
}

static void bs_of(struct h264_bs *b, const struct bw *w)
{
	h264_bs_init(b, w->b, sizeof(w->b), 0, (w->n + 7) / 8);
}

/* ---- 10: bit reader table ---- */
static void t_bitreader(void)
{
	uint8_t ring[16];
	struct h264_bs b;
	uint32_t v;
	int32_t s;

	memset(ring, 0xff, sizeof(ring));
	memcpy(ring, "\x00\x00\x03\x01\x80\xff", 6);
	h264_bs_init(&b, ring, 16, 0, 16);
	CHECK_EQ(h264_bs_ue(&b, &v), 0);
	CHECK_EQ(v, 12615678);
	CHECK_EQ(b.pos, 55);

	memset(ring, 0, sizeof(ring));
	ring[0] = 0x28;
	h264_bs_init(&b, ring, 16, 0, 16);
	CHECK_EQ(h264_bs_ue(&b, &v), 0);
	CHECK_EQ(v, 4);
	CHECK_EQ(b.pos, 5);

	ring[0] = 0x30;
	h264_bs_init(&b, ring, 16, 0, 16);
	CHECK_EQ(h264_bs_se(&b, &s), 0);
	CHECK_EQ(s, 3);
	CHECK_EQ(b.pos, 5);

	memcpy(ring, "\x00\x00\x03\xab\xcd", 5);
	h264_bs_init(&b, ring, 16, 0, 16);
	b.pos = 16;				/* no zeros read before */
	CHECK_EQ(h264_bs_u(&b, 8, &v), 0);
	CHECK_EQ(v, 3);
	CHECK_EQ(b.pos, 24);

	h264_bs_init(&b, ring, 16, 0, 16);
	CHECK_EQ(h264_bs_u(&b, 16, &v), 0);
	CHECK_EQ(v, 0);
	CHECK_EQ(h264_bs_u(&b, 8, &v), 0);
	CHECK_EQ(v, 0xab);
	CHECK_EQ(b.pos, 32);

	memset(ring, 0xa5, 14);
	ring[14] = 0x5a;
	ring[15] = 0x3c;
	h264_bs_init(&b, ring, 16, 14, 2);
	CHECK_EQ(h264_bs_u(&b, 16, &v), 0);
	CHECK_EQ(v, 0x5a3c);
	CHECK_EQ(b.pos, 16);

	/* wrap: a NAL starting at ring byte 15 continues at byte 0 */
	h264_bs_init(&b, ring, 16, 15, 2);
	CHECK_EQ(h264_bs_u(&b, 16, &v), 0);
	CHECK_EQ(v, 0x3ca5);

	/* past the NAL end: error, position unchanged */
	h264_bs_init(&b, ring, 16, 0, 1);
	CHECK_EQ(h264_bs_u(&b, 8, &v), 0);
	CHECK(h264_bs_u(&b, 1, &v) != 0);
	CHECK_EQ(b.pos, 8);
	CHECK(b.err);
}

/* ---- queue vectors 1-5 ---- */
static uint8_t qbuf[4096];

static void qstr(const struct h264_q *q, char *out, size_t n)
{
	uint32_t i, addr, val;
	size_t k = 0;

	out[0] = 0;
	for (i = 0; i < q->used; i += 8) {
		const uint8_t *r = qbuf + i;

		val = r[0] | r[1] << 8 | r[2] << 16 | (uint32_t)r[3] << 24;
		addr = (r[4] >> 4) | r[5] << 4 | (r[6] & 0xf) << 12;
		CHECK_EQ(r[6] >> 4, 1);			/* op 1 */
		CHECK_EQ(r[4] & 0xf, 0xf);		/* byte enable */
		CHECK_EQ(r[7], 0x5a);			/* untouched */
		k += (size_t)snprintf(out + k, n - k, "%s%04x=%08x",
				      i ? " " : "", (unsigned int)addr,
				      (unsigned int)val);
	}
}

static void qinit(struct h264_q *q)
{
	memset(qbuf, 0x5a, sizeof(qbuf));
	q->buf = qbuf;
	q->size = sizeof(qbuf);
	q->used = 0;
}

static void t_queue_vectors(void)
{
	struct h264_q q = { 0 };
	char s[2048];
	struct h264_slot_info si = { 1, 3, 0x01000000, 0x010e6000, 4, 5, 0 };
	struct h264_refmap_entry re[2] = { { 2, 1, 1, 0 }, { 5, 0, 6, 1 } };
	uint32_t w[7] = { 0x100, 0x101, 0x102, 0x103, 0x104, 0x105, 0x106 };
	uint8_t l4[6][16] = { { 0 } }, l8[2][64] = { { 0 } };
	int i;

	qinit(&q);
	CHECK_EQ(h264_q_slot(&q, &si), 0);
	qstr(&q, s, sizeof(s));
	CHECK(!strcmp(s, "2244=80000303 2248=01000000 2244=80000304 "
		      "2248=010e6000 2244=80000300 2248=00000004 2244=80000301 "
		      "2248=00000005 2244=80000302 2248=00000000"));
	si.in_use = 0;
	qinit(&q);
	CHECK_EQ(h264_q_slot(&q, &si), 0);
	CHECK_EQ(q.used, 0);
	si.in_use = 1;
	si.y = 0x01000100;			/* not 512-aligned */
	CHECK(h264_q_slot(&q, &si) != 0);

	qinit(&q);
	q.refmap_shadow = 0;
	CHECK_EQ(h264_q_refmap(&q, re, 2), 0);
	qstr(&q, s, sizeof(s));
	CHECK(!strcmp(s, "2240=80000205 2240=80010d0a"));

	for (i = 0; i < 16; i++)
		l4[1][i] = (uint8_t)(16 + i);
	qinit(&q);
	CHECK_EQ(h264_q_scaling(&q, l4, l8, 0), 0);
	qstr(&q, s, sizeof(s));
	CHECK(strstr(s, "2218=00111110 2218=00011312 2218=00011514 "
		      "2218=00011716 2218=00011918 2218=00011b1a 2218=00011d1c "
		      "2218=00011f1e") != NULL);
	CHECK_EQ(q.used, 8 * (6 * 8 + 2 * 32));
	qinit(&q);
	CHECK_EQ(h264_q_scaling(&q, l4, l8, 1), 0);
	qstr(&q, s, sizeof(s));
	CHECK(!strcmp(s, "2218=00800000"));

	qinit(&q);
	CHECK_EQ(h264_q_weights(&q, 0x52000000, w, 7, 1), 0);
	qstr(&q, s, sizeof(s));
	CHECK(!strcmp(s, "2210=52000000 2214=00000100 2214=00000103 "
		      "2214=00000106 2214=00000101 2214=00000102 2214=00000104 "
		      "2214=00000105"));
	qinit(&q);
	CHECK_EQ(h264_q_weights(&q, 0x52000000, w, 7, 0), 0);
	qstr(&q, s, sizeof(s));
	CHECK(!strcmp(s, "2210=52000000 2214=00000000"));
	CHECK_EQ(h264_weight_entry(1, 33, -200, 300), 0x80218080u);

	qinit(&q);
	CHECK_EQ(h264_q_bitstream(&q, 0x1532, 0x5c0d, 0x0012a7ff, 0x7012a400),
		 0);
	qstr(&q, s, sizeof(s));
	CHECK(!strcmp(s, "2234=00001532 2238=00005c0d 223c=0012a7ff "
		      "2230=7012a400"));

	/* wait records: op 4 on CTRL_STATE */
	qinit(&q);
	h264_q_wait(&q, 1, 1);
	h264_q_wait(&q, 0x836fff00, 0);
	CHECK_EQ(qbuf[6] >> 4, 4);
	CHECK_EQ(qbuf[4], 0x81);
	CHECK_EQ(qbuf[12], 0x80);
	/* full queue */
	q.size = q.used;
	CHECK(h264_q_write(&q, 0x84, 0xf) != 0);
}

/* ---- 1280x720 Baseline IDR example ---- */
static struct h264_dec dec;

static void mk_sps(struct bw *w, uint32_t profile, uint32_t id, uint32_t wmb1,
		   uint32_t hmu1, uint32_t poc_type, int crop)
{
	memset(w, 0, sizeof(*w));
	put(w, profile, 8);
	put(w, 0, 8);
	put(w, 31, 8);
	ue(w, id);
	if (profile == 100) {
		ue(w, 1);
		ue(w, 0);
		ue(w, 0);
		put(w, 0, 1);
		put(w, 0, 1);
	}
	ue(w, 0);			/* log2_max_frame_num_minus4 */
	ue(w, poc_type);
	if (poc_type == 0)
		ue(w, 2);		/* log2_max_poc_lsb_minus4 -> 64 */
	if (poc_type == 1) {
		put(w, 0, 1);
		se(w, -1);		/* offset_for_non_ref_pic */
		se(w, 1);		/* offset_for_top_to_bottom_field */
		ue(w, 2);
		se(w, 2);
		se(w, 4);
	}
	ue(w, 1);			/* num_ref_frames */
	put(w, 0, 1);
	ue(w, wmb1);
	ue(w, hmu1);
	put(w, 1, 1);			/* frame_mbs_only */
	put(w, 1, 1);			/* direct_8x8 */
	put(w, crop ? 1 : 0, 1);
	if (crop) {
		ue(w, 0);
		ue(w, 4);
		ue(w, 0);
		ue(w, 8);
	}
	put(w, 0, 1);			/* no VUI */
	trailing(w);
}

static void mk_pps(struct bw *w, uint32_t id, int high_tail)
{
	memset(w, 0, sizeof(*w));
	ue(w, id);
	ue(w, 0);
	put(w, 0, 1);			/* CAVLC */
	put(w, 0, 1);
	ue(w, 0);			/* one slice group */
	ue(w, 0);
	ue(w, 0);
	put(w, 0, 1);
	put(w, 0, 2);
	se(w, 0);			/* pic_init_qp_minus26 */
	se(w, 0);
	se(w, -2);			/* chroma_qp_index_offset */
	put(w, 1, 1);			/* deblocking control present */
	put(w, 0, 1);
	put(w, 0, 1);
	if (high_tail) {
		put(w, 1, 1);		/* transform_8x8 */
		put(w, 0, 1);		/* no matrices */
		se(w, 3);
	}
	trailing(w);
}

void test_picture_queue(struct h264_dec *d, struct h264_slice *s);

static void t_example_720p(void)
{
	struct bw w;
	struct h264_bs b;
	struct h264_slice sl;
	int32_t top, bot;
	uint8_t l4[6][16], l8[2][64];

	h264_dec_reset(&dec);
	mk_sps(&w, 66, 0, 79, 44, 2, 0);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_sps(&dec, &b), 0);
	CHECK_EQ(h264_reg_sps(&dec.sps[0]), 0x03ed4f2c);
	mk_pps(&w, 0, 0);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_pps(&dec, &b), 0);
	CHECK_EQ(dec.pps[0].second_chroma_qp_index_offset, -2);
	CHECK_EQ(h264_activate(&dec, 0), 0);
	CHECK_EQ(h264_reg_pps(&dec.pps[0], &dec), 0);

	/* IDR I slice: 26-bit header */
	memset(&w, 0, sizeof(w));
	ue(&w, 0);			/* first_mb */
	ue(&w, 7);			/* I (all slices) */
	ue(&w, 0);			/* pps */
	put(&w, 0, 4);			/* frame_num */
	ue(&w, 0);			/* idr_pic_id */
	put(&w, 0, 1);			/* no_output_of_prior_pics */
	put(&w, 0, 1);			/* long_term_reference */
	se(&w, 4);			/* slice_qp_delta -> QP 30 */
	ue(&w, 0);			/* deblocking on */
	se(&w, 0);
	se(&w, 0);
	put(&w, 0xff, 8);		/* macroblock data */
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_slice(&dec, &b, 3, 5, &sl), 0);
	CHECK_EQ(sl.header_bits, 26);
	CHECK_EQ(sl.slice_type, H264_I);
	CHECK_EQ(h264_reg_shs1(&sl, 80, 1, 0), 0x00001220);
	CHECK_EQ(h264_reg_qp(26 + dec.pps[0].pic_init_qp_minus26 +
			     sl.slice_qp_delta, dec.pps[0].chroma_qp_index_offset,
			     dec.pps[0].second_chroma_qp_index_offset),
		 0x003e3e1e);
	CHECK_EQ(h264_reg_ctrl(1280, 0), 0x00506000);
	CHECK_EQ(h264_select_matrices(&dec.sps[0], &dec.pps[0], l4, l8), 1);
	/* VLD_BIT_OFFSET for the slice start code at byte 671 of a window at 0 */
	CHECK_EQ((671 - 0 + 4) * 8 + sl.header_bits, 0x1532);
	CHECK_EQ(h264_poc(&dec, &sl, &top, &bot), 0);
	CHECK_EQ(top, 0);
	CHECK_EQ(bot, 0);
	test_picture_queue(&dec, &sl);
	/* frame buffers (9) */
	CHECK_EQ(h264_fb_y_size(1280, 720), 0xe6000);
	CHECK_EQ(h264_fb_c_size(1280, 720), 0x78000);
	CHECK_EQ(h264_colocated_size(1280, 720, 1), (3600 + 192) * 64);
	CHECK_EQ(h264_colocated_size(1920, 1088, 1), (8160 + 384) * 32);
	/* the spec's rule; its note that 1904x976 used the first form is
	 * consistent with that stream having direct_8x8_inference 0 (#39) */
	CHECK_EQ(h264_colocated_size(1904, 976, 0), (7259 + 192) * 64);
	CHECK_EQ(h264_colocated_size(1904, 976, 1), (7259 + 384) * 32);
	CHECK_EQ(h264_fb_count(1, 3, 1280, 720), 7);
	CHECK_EQ(h264_fb_count(1, 3, 640, 480), 10);
	CHECK_EQ(h264_fb_count(16, 3, 1920, 1080), 19);
	/* stream changed */
	h264_stream_adopt(&dec, &dec.sps[0]);
	CHECK_EQ(h264_stream_changed(&dec, &dec.sps[0]), 0);
	mk_sps(&w, 66, 1, 119, 67, 2, 0);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_sps(&dec, &b), 0);
	CHECK_EQ(h264_stream_changed(&dec, &dec.sps[1]), 1);
	dec.sps[1] = dec.sps[0];
	dec.sps[1].vui_parameters_present_flag = 1;
	dec.sps[1].vui.aspect_ratio_info_present_flag = 1;
	dec.sps[1].vui.aspect_ratio_idc = 2;	/* 12:11 */
	CHECK_EQ(h264_stream_changed(&dec, &dec.sps[1]), 1);
	dec.sps[1].vui.aspect_ratio_idc = 100;	/* reserved */
	CHECK_EQ(h264_stream_changed(&dec, &dec.sps[1]), 0);
	dec.sps[1].vui.aspect_ratio_idc = 1;
	CHECK_EQ(h264_stream_changed(&dec, &dec.sps[1]), 0);
}

static void t_storage_rules(void)
{
	struct bw w;
	struct h264_bs b;

	h264_dec_reset(&dec);
	/* cropping offsets survive into an SPS without cropping */
	mk_sps(&w, 77, 2, 79, 44, 0, 1);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_sps(&dec, &b), 0);
	CHECK_EQ(dec.sps[2].crop_bottom, 8);
	mk_sps(&w, 77, 3, 79, 44, 0, 0);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_sps(&dec, &b), 0);
	CHECK_EQ(dec.sps[3].frame_cropping_flag, 0);
	CHECK_EQ(dec.sps[3].crop_bottom, 8);	/* stale, as the original */
	/* unsupported profile: dropped */
	mk_sps(&w, 122, 4, 79, 44, 0, 0);
	bs_of(&b, &w);
	CHECK(h264_parse_sps(&dec, &b) != 0);
	CHECK_EQ(dec.sps[4].valid, 0);
	/* id > 31 -> 0 */
	mk_sps(&w, 100, 40, 39, 29, 1, 0);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_sps(&dec, &b), 0);
	CHECK_EQ(dec.sps[0].valid, 1);
	CHECK_EQ(dec.sps[0].pic_width_in_mbs_minus1, 39);
	CHECK_EQ(dec.sps[0].chroma_format_idc, 1);
	/* PPS: High tail detection and FMO rejection */
	mk_pps(&w, 7, 1);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_pps(&dec, &b), 0);
	CHECK_EQ(dec.pps[7].transform_8x8_mode_flag, 1);
	CHECK_EQ(dec.pps[7].second_chroma_qp_index_offset, 3);
	CHECK_EQ(h264_activate(&dec, 7), 0);
	CHECK_EQ(dec.transform_8x8_mode, 1);
	dec.pps[7].transform_8x8_mode_flag = 0;
	CHECK_EQ(h264_activate(&dec, 7), 0);	/* already active: kept */
	CHECK_EQ(dec.transform_8x8_mode, 1);
	memset(&w, 0, sizeof(w));
	ue(&w, 8);
	ue(&w, 0);
	put(&w, 0, 2);
	ue(&w, 1);			/* two slice groups */
	trailing(&w);
	bs_of(&b, &w);
	CHECK(h264_parse_pps(&dec, &b) != 0);
	CHECK_EQ(dec.pps[8].valid, 0);
	/* num_ref_frames_in_pic_order_cnt_cycle > 256: rejected */
	memset(&w, 0, sizeof(w));
	put(&w, 66, 8);
	put(&w, 0, 8);
	put(&w, 30, 8);
	ue(&w, 9);
	ue(&w, 0);
	ue(&w, 1);
	put(&w, 0, 1);
	se(&w, 0);
	se(&w, 0);
	ue(&w, 300);
	trailing(&w);
	bs_of(&b, &w);
	CHECK(h264_parse_sps(&dec, &b) != 0);
	CHECK_EQ(dec.sps[9].valid, 0);
}

static void t_mmco_overflow(void)
{
	struct bw w;
	struct h264_bs b;
	struct h264_slice sl;
	int i, ok = 1;
	int h264_test_drpm(struct h264_bs *bs, struct h264_slice *s);

	memset(&w, 0, sizeof(w));
	put(&w, 0xff, 8);
	put(&w, 1, 1);			/* adaptive */
	for (i = 0; i < 35; i++) {
		ue(&w, 1);
		ue(&w, 7);
	}
	ue(&w, 0);
	bs_of(&b, &w);
	b.pos = 8;
	memset(&sl, 0, sizeof(sl));
	CHECK(h264_test_drpm(&b, &sl) != 0);	/* stopped at 33 */
	CHECK_EQ(sl.n_mmco, 33);
	for (i = 0; i < 33; i++)
		ok &= sl.mmco[i].op == 1 &&
		      sl.mmco[i].difference_of_pic_nums_minus1 == 7;
	CHECK(ok);
	CHECK_EQ(sl.has_mmco5, 0);	/* the field after the table */
}

static void t_matrices(void)
{
	struct h264_sps sps;
	struct h264_pps pps;
	uint8_t l4[6][16], l8[2][64];
	int i;

	memset(&sps, 0, sizeof(sps));
	memset(&pps, 0, sizeof(pps));
	sps.seq_scaling_matrix_present_flag = 1;
	sps.sl.present[1] = 1;
	for (i = 0; i < 16; i++)
		sps.sl.l4[1][i] = (uint8_t)(i + 1);
	CHECK_EQ(h264_select_matrices(&sps, NULL, l4, l8), 0);
	CHECK_EQ(l4[0][0], 6);		/* rule A: intra default */
	CHECK_EQ(l4[0][15], 42);
	CHECK_EQ(l4[0][1], 13);		/* raster order */
	CHECK_EQ(l4[1][5], 6);		/* own list */
	CHECK_EQ(l4[2][5], 6);		/* previous list's choice */
	CHECK_EQ(l4[3][0], 10);		/* inter default */
	CHECK_EQ(l4[4][15], 34);
	CHECK_EQ(l8[0][7], 27);		/* 8x8 intra default, raster */
	CHECK_EQ(l8[1][63], 35);
	/* PPS overrides; absent lists 0/3 and 8x8 keep the SPS choice */
	pps.pic_scaling_matrix_present_flag = 1;
	pps.sl.present[4] = 1;
	pps.sl.use_default[4] = 1;
	sps.sl.present[3] = 1;
	for (i = 0; i < 16; i++)
		sps.sl.l4[3][i] = 99;
	CHECK_EQ(h264_select_matrices(&sps, &pps, l4, l8), 0);
	CHECK_EQ(l4[3][0], 99);		/* SPS kept */
	CHECK_EQ(l4[4][0], 10);		/* PPS: default inter */
	CHECK_EQ(l4[5][0], 10);		/* previous (overridden) choice */
	CHECK_EQ(l4[1][0], 6);		/* absent PPS list 1 -> list 0's */
	/* PPS only: rule A */
	sps.seq_scaling_matrix_present_flag = 0;
	CHECK_EQ(h264_select_matrices(&sps, &pps, l4, l8), 0);
	CHECK_EQ(l4[3][0], 10);
	CHECK_EQ(l4[0][0], 6);
}

static void slice_of(struct h264_slice *s, uint32_t ref, int idr,
		     uint32_t frame_num, uint32_t lsb)
{
	memset(s, 0, sizeof(*s));
	s->nal_ref_idc = ref;
	s->idr = (uint32_t)idr;
	s->frame_num = frame_num;
	s->pic_order_cnt_lsb = lsb;
	s->pps_id = 0;
}

static void t_poc(void)
{
	struct bw w;
	struct h264_bs b;
	struct h264_slice s;
	int32_t t, bt;

	/* type 0, MaxPicOrderCntLsb 64: wrap forward and backward */
	h264_dec_reset(&dec);
	mk_sps(&w, 77, 0, 10, 10, 0, 0);
	bs_of(&b, &w);
	h264_parse_sps(&dec, &b);
	mk_pps(&w, 0, 0);
	bs_of(&b, &w);
	h264_parse_pps(&dec, &b);
	slice_of(&s, 1, 1, 0, 0);
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 0);
	slice_of(&s, 1, 0, 1, 60);		/* 60 - 0 > 32: one step back */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, -4);
	slice_of(&s, 1, 0, 2, 20);		/* from (-64, 60): 20 < 60, 40 >= 32 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 20);
	slice_of(&s, 1, 0, 3, 50);
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 50);
	slice_of(&s, 1, 0, 4, 10);		/* 10 < 50, 40 >= 32: +64 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 74);
	slice_of(&s, 0, 0, 5, 60);		/* non-ref: 60 - 10 > 32: -64 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 60);
	slice_of(&s, 1, 0, 5, 20);		/* previous ref is (64, 10) */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 84);
	CHECK_EQ(bt, 84);

	/* type 2: 2 x (FrameNumOffset + frame_num), non-ref minus 1 */
	h264_dec_reset(&dec);
	mk_sps(&w, 66, 0, 10, 10, 2, 0);
	bs_of(&b, &w);
	h264_parse_sps(&dec, &b);
	mk_pps(&w, 0, 0);
	bs_of(&b, &w);
	h264_parse_pps(&dec, &b);
	slice_of(&s, 1, 1, 0, 0);
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 0);
	slice_of(&s, 1, 0, 15, 0);
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 30);
	slice_of(&s, 0, 0, 0, 0);		/* frame_num wrapped: +16 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 31);

	/* type 1: cycle {2, 4}, non-ref offset -1, top-to-bottom +1 */
	h264_dec_reset(&dec);
	mk_sps(&w, 77, 0, 10, 10, 1, 0);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_sps(&dec, &b), 0);
	mk_pps(&w, 0, 0);
	bs_of(&b, &w);
	h264_parse_pps(&dec, &b);
	slice_of(&s, 1, 1, 0, 0);
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 0);
	CHECK_EQ(bt, 1);
	slice_of(&s, 1, 0, 1, 0);		/* abs 1: offset[0] = 2 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 2);
	slice_of(&s, 1, 0, 2, 0);		/* abs 2: 2 + 4 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 6);
	slice_of(&s, 1, 0, 3, 0);		/* abs 3: cycle 6 + 2 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 8);
	slice_of(&s, 0, 0, 4, 0);		/* non-ref: abs 3, -1 */
	h264_poc(&dec, &s, &t, &bt);
	CHECK_EQ(t, 7);
}

static void t_slice_header_full(void)
{
	struct bw w;
	struct h264_bs b;
	struct h264_slice s;

	h264_dec_reset(&dec);
	mk_sps(&w, 77, 0, 10, 10, 0, 0);
	bs_of(&b, &w);
	h264_parse_sps(&dec, &b);
	/* PPS: CABAC, weighted bipred 1, deblocking control */
	memset(&w, 0, sizeof(w));
	ue(&w, 0);
	ue(&w, 0);
	put(&w, 1, 1);			/* CABAC */
	put(&w, 1, 1);			/* bottom_field_pic_order present */
	ue(&w, 0);
	ue(&w, 1);
	ue(&w, 0);
	put(&w, 0, 1);
	put(&w, 1, 2);			/* weighted_bipred_idc 1 */
	se(&w, 0);
	se(&w, 0);
	se(&w, 0);
	put(&w, 1, 1);
	put(&w, 0, 1);
	put(&w, 0, 1);
	trailing(&w);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_pps(&dec, &b), 0);

	/* B slice, ref, override, modification, weights, MMCO, CABAC */
	memset(&w, 0, sizeof(w));
	ue(&w, 33);			/* first_mb */
	ue(&w, 1);			/* B */
	ue(&w, 0);
	put(&w, 5, 4);			/* frame_num */
	put(&w, 10, 6);			/* poc lsb */
	se(&w, -1);			/* delta bottom */
	put(&w, 1, 1);			/* direct spatial */
	put(&w, 1, 1);			/* override */
	ue(&w, 2);
	ue(&w, 0);
	put(&w, 1, 1);			/* l0 modification */
	ue(&w, 0);
	ue(&w, 3);
	ue(&w, 2);
	ue(&w, 9);
	ue(&w, 3);
	put(&w, 0, 1);			/* l1: none */
	ue(&w, 5);			/* luma denom */
	ue(&w, 4);			/* chroma denom */
	put(&w, 1, 1);			/* l0[0] luma */
	se(&w, 40);
	se(&w, -3);
	put(&w, 0, 1);			/* l0[0] chroma */
	put(&w, 0, 1);
	put(&w, 0, 1);
	put(&w, 0, 1);
	put(&w, 0, 1);
	put(&w, 0, 1);			/* l1[0] luma */
	put(&w, 1, 1);			/* l1[0] chroma */
	se(&w, 7);
	se(&w, 1);
	se(&w, -7);
	se(&w, -1);
	put(&w, 1, 1);			/* adaptive marking */
	ue(&w, 5);
	ue(&w, 0);
	ue(&w, 2);			/* cabac_init_idc */
	se(&w, -3);
	ue(&w, 2);			/* deblocking idc 2 */
	se(&w, 1);
	se(&w, -2);
	trailing(&w);
	bs_of(&b, &w);
	CHECK_EQ(h264_parse_slice(&dec, &b, 2, 1, &s), 0);
	CHECK_EQ(s.first_mb_in_slice, 33);
	CHECK_EQ(s.slice_type, H264_B);
	CHECK_EQ(s.frame_num, 5);
	CHECK_EQ(s.pic_order_cnt_lsb, 10);
	CHECK_EQ(s.delta_pic_order_cnt_bottom, -1);
	CHECK_EQ(s.num_ref_idx_l0_active_minus1, 2);
	CHECK_EQ(s.n_rplm[0], 2);
	CHECK_EQ(s.rplm[0][1].idc, 2);
	CHECK_EQ(s.rplm[0][1].value, 9);
	CHECK_EQ(s.luma_log2_weight_denom, 5);
	CHECK_EQ(s.luma_weight[0][0], 40);
	CHECK_EQ(s.luma_offset[0][0], -3);
	CHECK_EQ(s.luma_weight[0][1], 32);	/* default 1 << denom */
	CHECK_EQ(s.chroma_weight[1][0][1], -7);
	CHECK_EQ(s.chroma_offset[1][0][1], -1);
	CHECK_EQ(s.has_mmco5, 1);
	CHECK_EQ(s.cabac_init_idc, 2);
	CHECK_EQ(s.slice_qp_delta, -3);
	CHECK_EQ(s.disable_deblocking_filter_idc, 2);
	CHECK_EQ(s.slice_alpha_c0_offset_div2, 1);
	CHECK_EQ(s.slice_beta_offset_div2, -2);
	CHECK_EQ(h264_reg_shs1(&s, 11, 0, s.direct_spatial_mv_pred_flag),
		 0x0100 | 0x1000 | 2 | 4 | (33 / 11) << 16 | (33 % 11) << 24);
	/* a slice that references an unknown PPS */
	memset(&w, 0, sizeof(w));
	ue(&w, 0);
	ue(&w, 2);
	ue(&w, 9);
	trailing(&w);
	bs_of(&b, &w);
	CHECK(h264_parse_slice(&dec, &b, 1, 1, &s) != 0);
}

static void t_plugin(void)
{
	viddec_h264_attach();
	CHECK_EQ(n_reg, 1);
	CHECK_EQ(devmem[47], 0xaa);
	CHECK_EQ(devmem[48], 0);
	CHECK_EQ(devmem[95], 0);
	CHECK_EQ(devmem[96], 0xaa);
	CHECK_EQ(h264_decore(NULL, 0, NULL, NULL), -22);
	CHECK_EQ(h264_decore(NULL, 6, NULL, NULL), 0);
	CHECK_EQ(h264_decore(NULL, 3, NULL, NULL), 3);
}

void test_h264_status(void);
void test_h264_play(void);
void test_h264_play_errors(void);
void test_h264_dpb(void);

int main(void)
{
	RUN(t_bitreader);
	RUN(t_queue_vectors);
	RUN(t_example_720p);
	RUN(t_storage_rules);
	RUN(t_mmco_overflow);
	RUN(t_matrices);
	RUN(t_poc);
	RUN(t_slice_header_full);
	RUN(t_plugin);
	RUN(test_h264_status);
	RUN(test_h264_dpb);
	RUN(test_h264_play);
	RUN(test_h264_play_errors);
	TEST_MAIN_END();
}
