// SPDX-License-Identifier: GPL-2.0-only
/* Section 10 picture example, with modeled frame and VBV addresses. */
#include <string.h>
#include "h264dec.h"
#include "harness/test.h"
#include "harness/regfile.h"

struct record {
	uint8_t off;
	uint32_t value;
};

static void check_record(const uint8_t *r, uint8_t off, uint32_t word,
			 unsigned int op, unsigned int be)
{
	uint32_t got = r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 |
		       (uint32_t)r[3] << 24;
	CHECK_EQ(got, word);
	CHECK_EQ(r[4], ((off & 15) << 4) | be);
	CHECK_EQ(r[5], (0x2200 + off) >> 4 & 0xff);
	CHECK_EQ(r[6], (op << 4) | 2);
	CHECK_EQ(r[7], 0x5a);
}

static void t_annexb(void)
{
	const uint8_t packet[] = {
		0, 0, 0, 0, 1, 6, 0, 0, 3, 1, 0x80, 0, 0, 1, 9, 0, 0,
	};
	const uint8_t dangling[] = {0, 0, 1, 9, 0, 0, 1};
	const uint8_t bad[] = {0, 0, 1, 0xe5};
	struct h264_bs b;
	uint8_t header;
	uint32_t cursor = 0;
	CHECK_EQ(h264_annexb_next(packet, sizeof(packet), &cursor, &header, &b), 1);
	CHECK_EQ(header, 6);
	CHECK_EQ(b.nal, 6);
	CHECK_EQ(b.nal_len, 5);
	CHECK_EQ(h264_annexb_next(packet, sizeof(packet), &cursor, &header, &b), 1);
	CHECK_EQ(header, 9);
	CHECK_EQ(b.nal_len, 0);
	CHECK_EQ(h264_annexb_next(packet, sizeof(packet), &cursor, &header, &b), 0);
	cursor = 0;
	CHECK_EQ(h264_annexb_next(dangling, sizeof(dangling), &cursor, &header, &b), 1);
	CHECK(h264_annexb_next(dangling, sizeof(dangling), &cursor, &header, &b) < 0);
	cursor = 0;
	CHECK(h264_annexb_next(bad, sizeof(bad), &cursor, &header, &b) < 0);
	CHECK(h264_annexb_next(bad, 2, &cursor, &header, &b) < 0);
}

static void t_window(void)
{
	uint8_t packet[256] = {0};
	struct h264_slice_window w;
	struct h264_bs b;

	/* The stop bit in 0x28 follows four data bits. The 03 in the header
	 * was counted by the parser; trailing Annex B zeros add no data. */
	memcpy(packet + 7, "\0\0\3\1\x28", 5);
	h264_bs_init(&b, packet, sizeof(packet), 7, 7);
	uint32_t value;
	CHECK_EQ(h264_bs_u(&b, 24, &value), 0);
	CHECK_EQ(value, 1);
	CHECK_EQ(b.pos, 32);
	CHECK_EQ(h264_cavlc_window(&b, 0x10345600, &w), 0);
	CHECK_EQ(w.offset, 7 * 8 + 32);
	CHECK_EQ(w.length, 4);
	CHECK_EQ(w.base, 0x70345600);
	CHECK_EQ(w.end, 0x10345700);	/* bits 27:8 of the last byte, bit 28 */
	CHECK_EQ(h264_cavlc_window(&b, 0x10345611, &w), 0);
	CHECK_EQ(w.offset, (17 + 7) * 8 + 32);
	CHECK_EQ(w.end, 0x10345700);	/* bits 27:8 of the last byte, bit 28 */
	b.pos = 36;
	CHECK(h264_cavlc_window(&b, 0, &w) < 0);
	b.pos = 0;
	CHECK(h264_cavlc_window(&b, 0x0fffff00, &w) < 0);
	b.nal = 252;
	CHECK(h264_cavlc_window(&b, 0, &w) < 0);
}

void test_picture_queue(struct h264_dec *d, struct h264_slice *s)
{
	static const struct record idr[] = {
		{0, 0x03ed4f2c}, {4, 0}, {8, 0x1220}, {12, 0}, {0x10, 0},
		{0x14, 0}, {0x18, 0x00800000}, {0x1c, 0x003e3e1e},
		{0xe8, 0xa594}, {0x80, 0x00506000}, {0x8c, 0x98760000},
		{0x50, 0x02200000}, {0x54, 0x02300000},
		{0x44, 0x80000003}, {0x48, 0x01000000},
		{0x44, 0x80000004}, {0x48, 0x010e6000},
		{0x44, 0x80000000}, {0x48, 0}, {0x44, 0x80000001}, {0x48, 0},
		{0x44, 0x80000002}, {0x48, 0}, {0x4c, 0},
		{0x34, 0x1532}, {0x38, 0x5c0d}, {0x3c, 0x0012a7ff}, {0x30, 0x7012a400},
		{0x84, 15}, {0x88, 1}, {0x88, 0x836fff00}, {0x88, 5},
	};
	struct h264_slot_info slots[19] = {
		{1, 0, 0x01000000, 0x010e6000, 0, 0, 0},
		{1, 3, 0x01200000, 0x012e6000, 2, 2, 0},
		{1, 1, 0x01400000, 0x014e6000, 4, 4, 0},
	};
	struct h264_picture_buffers fb = {slots, 3, 0, 0x02200000, 0x02300000, 0};
	struct h264_slice_window w = {0x1532, 0x5c0d, 0x0012a7ff, 0x7012a400};
	uint8_t buf[2048], list[] = {2, 0, 2};
	struct h264_q q = {.buf = buf, .size = sizeof(buf)};
	struct h264_slice p = *s;
	unsigned int i, start;

	t_annexb();
	t_window();
	memset(buf, 0x5a, sizeof(buf));
	rf_reset();
	rf_poke32(0xb88022e8u, 0xa5bf);
	rf_poke32(0xb880228cu, 0x98760123);
	slots[2].c++;
	CHECK(h264_q_seed_slots(&q, slots, 3) < 0);
	CHECK_EQ(q.used, 0);
	CHECK_EQ(buf[0], 0x5a);
	slots[2].c--;
	CHECK_EQ(h264_q_seed_slots(&q, slots, 3), 0);
	CHECK_EQ(q.used, 12 * 8);
	for (i = 0; i < 3; i++) {
		check_record(buf + 32*i, 0x44, 0x80000003 | i << 8, 1, 15);
		check_record(buf + 32*i + 8, 0x48, slots[i].y, 1, 15);
		check_record(buf + 32*i + 16, 0x44, 0x80000004 | i << 8, 1, 15);
		check_record(buf + 32*i + 24, 0x48, slots[i].c, 1, 15);
	}
	start = q.used;
	q.size = start + 32 * 8 - 1;
	CHECK(h264_q_slice(&q, d, s, &fb, NULL, 0, &w, 1) < 0);
	CHECK_EQ(q.used, start);
	CHECK_EQ(buf[start], 0x5a);
	CHECK_EQ(rf_log_count(), 0);
	q.size++;
	CHECK_EQ(h264_q_slice(&q, d, s, &fb, NULL, 0, &w, 1), 0);
	CHECK_EQ(q.used, q.size);
	for (i = 0; i < sizeof(idr)/sizeof(idr[0]); i++) {
		int wait = i == 29 || i == 30;
		check_record(buf + start + i*8, idr[i].off, idr[i].value,
			     wait ? 4 : 1, wait ? i == 29 : 15);
	}
	CHECK_EQ(rf_log_count(), 3);
	CHECK(!rf_log(0)->write && rf_log(0)->addr == 0xb88022e8u);
	CHECK(rf_log(1)->write && rf_log(1)->addr == 0xb8802004u && rf_log(1)->val == 0);
	CHECK(!rf_log(2)->write && rf_log(2)->addr == 0xb880228cu);

	/* P picture, including a second slice. Resolved list0 order differs
	 * from storage order. Two entries refer to the same surface. */
	p.slice_type = H264_P;
	p.idr = 0;
	p.nal_unit_type = 1;
	p.num_ref_idx_active_override_flag = 1;
	p.num_ref_idx_l0_active_minus1 = 2;
	p.disable_deblocking_filter_idc = 2;
	p.slice_alpha_c0_offset_div2 = 1;
	p.slice_beta_offset_div2 = -2;
	fb.current = 1;
	q.used = 0;
	q.size = sizeof(buf);
	q.refmap_shadow = 0x40;
	for (i = 0; i < 2; i++) {
		int first = i == 0;
		unsigned int map_at = 12 + first;
		start = q.used;
		p.first_mb_in_slice = first ? 0 : 81;
		rf_log_clear();
		CHECK_EQ(h264_q_slice(&q, d, &p, &fb, list, 3, &w, first), 0);
		CHECK_EQ(q.used - start, (54u + first) * 8);
		CHECK_EQ(rf_log_count(), first ? 3 : 2);
		uint8_t *r = buf + start;
		check_record(r + 2*8, 8, first ? 0x1020 : 0x01011000, 1, 15);
		check_record(r + 3*8, 12, 0x0200121e, 1, 15);
		check_record(r + map_at*8, 0x40, 0x80000042, 1, 15);
		check_record(r + (map_at+1)*8, 0x40, 0x80010040, 1, 15);
		check_record(r + (map_at+2)*8, 0x40, 0x80020042, 1, 15);
		check_record(r + (map_at+3)*8, 0x44, 0x80000303, 1, 15);
		check_record(r + (map_at+13)*8, 0x44, 0x80000003, 1, 15);
		check_record(r + (map_at+23)*8, 0x44, 0x80000103, 1, 15);
		check_record(r + (map_at+33)*8, 0x4c, 3, 1, 15);
	}
	/* An I slice carries the previous P slice's override bit. With 19
	 * buffers all resident references get storage entries. */
	q.used = 0;
	fb.count = 19;
	d->sps[0].seq_scaling_matrix_present_flag = 1;
	q.size = (32 + 111 + 20) * 8;
	CHECK_EQ(h264_q_slice(&q, d, s, &fb, NULL, 0, &w, 1), 0);
	CHECK_EQ(q.used, q.size);
	check_record(buf + 3*8, 12, 0x1000, 1, 15);
	d->sps[0].seq_scaling_matrix_present_flag = 0;

	q.used = 0;
	p.slice_type = H264_B;
	rf_log_clear();
	CHECK(h264_q_slice(&q, d, &p, &fb, list, 3, &w, 1) < 0);
	p.slice_type = H264_P;
	d->pps[0].weighted_pred_flag = 1;
	CHECK(h264_q_slice(&q, d, &p, &fb, list, 3, &w, 1) < 0);
	d->pps[0].weighted_pred_flag = 0;
	list[0] = 19;
	CHECK(h264_q_slice(&q, d, &p, &fb, list, 3, &w, 1) < 0);
	CHECK_EQ(q.used, 0);
	CHECK_EQ(rf_log_count(), 0);
}
