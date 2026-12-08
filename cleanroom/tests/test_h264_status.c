// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include "h264dec.h"
#include <hcuapi/avsync.h>
#include <hcuapi/vidmp.h>
#include "harness/test.h"

void cr_h264_test_player(const struct h264_player_state *player);
static int conversions;
uint32_t status_tick = 0xfedcba98;
uint32_t avsync_stc_tick_to_ms(enum AVSYNC_STCID clock, uint32_t tick)
{
	CHECK_EQ(clock, 0);
	if (status_tick != UINT32_MAX)	/* UINT32_MAX: the playback tests */
		CHECK_EQ(tick, status_tick);
	if (tick != 0xfedcba98)
		return tick / 45;
	conversions++;
	return 0xf1234567;
}

static void le32(uint8_t *p, uint32_t word)
{
	for (unsigned int i = 0; i < 4; i++)
		p[i] = word >> (8*i);
}

void test_h264_status(void)
{
	struct {
		uint8_t before[8];
		struct vdec_decore_status out;
		uint8_t after[8];
	} caller;
	uint8_t expected[sizeof(caller)];
	struct h264_player_state p = {
		.decode_status = 0x1234, .width = 1280, .height = 720, .sar_width = 4,
		.sar_height = 3, .frame_rate = 25000, .decoded = 47, .displayed = 33,
		.decode_error = 0xa55a, .last_pts_ticks = UINT64_C(0x76543210fedcba98),
	};
	uint8_t *record = expected + offsetof(typeof(caller), out);
	memset(&caller, 0x5a, sizeof(caller));
	memcpy(expected, &caller, sizeof(caller));
	CHECK_EQ(h264_decore(&p, 7, &caller.out, NULL), 3);
	CHECK(!memcmp(&caller, expected, sizeof(caller)));
	cr_h264_test_player(&p);
	for (unsigned int i = 0; i < 12; i++) {
		memset(&caller, 0xa0 + i, sizeof(caller));
		memcpy(expected, &caller, sizeof(caller));
		p.interlaced = i % 3 != 0;
		p.bottom_field_first = i % 3 == 2;
		p.flags = (i & 1 ? 0x100 : 0) | (i & 2 ? 8 : 0);
		p.output_mode = i % 3;
		p.dual_output = (i / 3) & 1;
		p.pending_main = i % 3 == 0 ? 2 : 0;
		p.packet_eos = i / 6;
		const uint32_t words[] = {0x1234, 1280, 720, 4, 3, 25000, i % 3 != 0,
			i % 3 != 2, i & 1, (i >> 1) & 1, 47, 33, 0xf1234567, 0};
		for (unsigned int j = 0; j < sizeof(words)/sizeof(words[0]); j++)
			le32(record + 4*j, words[j]);
		le32(record + 0x40, 0xa55a);
		if (i % 3 == 0)
			le32(record + 0x4c, p.dual_output ? 6 : 0);
		if (i % 3 == 2)
			le32(record + 0x4c, p.dual_output ? 7 : 2);
		record[0x61] = (i >= 6 && i % 3 != 0);
		struct h264_player_state saved;
		memcpy(&saved, &p, sizeof(p));
		CHECK_EQ(h264_decore(NULL, 7, &caller.out, &saved), 0);
		CHECK(!memcmp(&caller, expected, sizeof(caller)));
		CHECK(!memcmp(&p, &saved, sizeof(p)));
	}
	p.packet_eos = 1;
	for (int pending = 2; pending >= 0; pending--) {
		p.pending_main = pending;
		CHECK_EQ(h264_decore(NULL, 7, &caller.out, NULL), 0);
		CHECK_EQ(caller.out.get_pkt_eos, pending == 0);
		CHECK_EQ(p.packet_eos, 1);
	}
	cr_h264_test_player(NULL);
	CHECK_EQ(h264_decore(NULL, 7, &caller.out, NULL), 3);
	CHECK_EQ(conversions, 15);
}
