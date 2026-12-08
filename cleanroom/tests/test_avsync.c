// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libavsync: the test vectors of
 * specs/libavsync.md section 7 (1-11; vector 12 needs the RTOS VFS and is
 * covered by the link test only), against harness/regfile.c with the SND0
 * window placed at its physical address so addresses read as in the spec.
 */
#include <string.h>
#include "harness/test.h"
#include "harness/regfile.h"
#include "avsync_core.h"

TEST_GLOBALS;

#define SND0_PHYS	0x1880a000u
#define R_CTRL		(SND0_PHYS + 0xb0)
#define R_STC0		(SND0_PHYS + 0xb4)
#define R_STC1		(SND0_PHYS + 0xbc)

static void expect(size_t i, int write, unsigned int width, uintptr_t a,
		   uint32_t v)
{
	const struct rf_access *x = rf_log(i);

	CHECK(x != NULL);
	if (!x)
		return;
	CHECK_EQ(x->write, write);
	CHECK_EQ(x->width, width);
	CHECK_EQ(x->addr, a);
	if (write)
		CHECK_EQ(x->val, v);
}

static void fresh(void)
{
	rf_reset();
	cr_avsync_test_base = SND0_PHYS;
}

static void v1_get_tick(void)
{
	fresh();
	rf_poke32(R_STC0, 0x12345678);
	CHECK_EQ(avsync_get_stc_tick(0), 0x12345678);
	CHECK_EQ(rf_log_count(), 1);
	expect(0, 0, 4, R_STC0, 0);
	rf_log_clear();
	CHECK_EQ(avsync_get_stc_tick(2), 0);
	CHECK_EQ(rf_log_count(), 0);
}

static void v2_get_ms(void)
{
	fresh();
	rf_poke32(R_STC1, 4500);
	CHECK_EQ(avsync_get_stc_ms(1), 100);
}

static void v3_tick_to_ms(void)
{
	fresh();
	CHECK_EQ(avsync_stc_tick_to_ms(0, 0xFFFFFFFFu), 0);
	CHECK_EQ(avsync_stc_tick_to_ms(0, 0xFFFFFFFEu), 95443717);
	CHECK_EQ(rf_log_count(), 0);
}

static void v4_set_ms(void)
{
	fresh();
	avsync_set_stc_ms(0, 1000);
	CHECK_EQ(rf_log_count(), 1);
	expect(0, 1, 4, R_STC0, 45000);
}

static void v5_rate(void)
{
	static const float rates[] = { 1.0f, 2.0f, 3.0f, 0.5f, 0.25f };
	static const uint32_t divs[] = { 299, 149, 99, 599, 1199 };
	static const float back[] = { 1.0f, 2.0f, 3.0f, 0.0f, 0.0f };
	float r = -5.0f;
	unsigned int i;

	fresh();
	rf_poke32(R_CTRL, 0x00030000);
	CHECK_EQ(avsync_set_stc_rate(0, 1.5f), 0);
	CHECK_EQ(rf_log_count(), 1);
	expect(0, 1, 2, R_CTRL, 199);
	CHECK_EQ(rf_peek32(R_CTRL), 0x000300c7);	/* pause bits kept */
	rf_log_clear();
	CHECK_EQ(avsync_get_stc_rate(0, &r), 0);
	CHECK_EQ(rf_log_count(), 1);
	expect(0, 0, 2, R_CTRL, 0);
	CHECK(r == 1.0f);

	for (i = 0; i < 5; i++) {
		rf_log_clear();
		CHECK_EQ(avsync_set_stc_rate(0, rates[i]), 0);
		expect(0, 1, 2, R_CTRL, divs[i]);
		CHECK_EQ(avsync_get_stc_rate(0, &r), 0);
		CHECK(r == back[i]);
	}
	rf_log_clear();
	CHECK_EQ(avsync_set_stc_rate(0, 3.0001f), -1);
	CHECK_EQ(avsync_set_stc_rate(0, 0.0f), -1);
	CHECK_EQ(avsync_set_stc_rate(0, -1.0f), -1);
	CHECK_EQ(rf_log_count(), 0);
	CHECK_EQ(avsync_get_stc_rate(0, NULL), 0);
	CHECK_EQ(rf_log_count(), 0);
	/* any non-zero id selects STC1 */
	CHECK_EQ(avsync_set_stc_rate(5, 2.0f), 0);
	expect(0, 1, 2, SND0_PHYS + 0xb8, 149);
}

static void v6_pause(void)
{
	fresh();
	rf_poke32(R_CTRL, 0x0001012b);
	avsync_pause_stc(1, 3);
	CHECK_EQ(rf_log_count(), 2);
	expect(0, 0, 4, R_CTRL, 0);
	expect(1, 1, 4, R_CTRL, 0x0003012b);

	fresh();
	rf_poke32(R_CTRL, 0x0001012b);
	avsync_pause_stc(0, 0);
	expect(1, 1, 4, R_CTRL, 0x0000012b);
}

static void v7_audio_update(void)
{
	fresh();
	rf_poke32(R_STC0, 1000);
	avsync_audio_update_stc(0, 1089);
	CHECK_EQ(rf_log_count(), 1);		/* read only */
	rf_log_clear();
	avsync_audio_update_stc(0, 1090);
	CHECK_EQ(rf_log_count(), 2);
	expect(1, 1, 4, R_STC0, 1090);

	CHECK_EQ(cr_avsync_ioctl(0, 0x20000205u, 10), 0);
	rf_poke32(R_STC0, 0);
	rf_log_clear();
	avsync_audio_update_stc(0, 300);
	CHECK_EQ(rf_log_count(), 1);
	CHECK_EQ(cr_avsync_ioctl(0, 0x20000205u, 0), 0);	/* restore */
}

static void v8_video_update(void)
{
	fresh();
	rf_poke32(R_STC0, 10000);
	avsync_video_update_stc(0, 14499);
	CHECK_EQ(rf_log_count(), 1);
	rf_log_clear();
	avsync_video_update_stc(0, 14500);
	expect(1, 1, 4, R_STC0, 14500);
	rf_poke32(R_STC0, 10000);
	rf_log_clear();
	avsync_video_update_stc(0, 5500);
	expect(1, 1, 4, R_STC0, 5500);
}

static void v9_sync_check(void)
{
	fresh();
	rf_poke32(R_STC0, 1000000);
	CHECK_EQ(avsync_audio_sync_check(0, 1000000), AVSYNC_NORMAL);
	CHECK_EQ(avsync_audio_sync_check(0, 991899), AVSYNC_DROP);
	CHECK_EQ(avsync_audio_sync_check(0, 991900), AVSYNC_NORMAL);
	CHECK_EQ(avsync_audio_sync_check(0, 1008101), AVSYNC_HOLD);
	CHECK_EQ(avsync_audio_sync_check(0, 1008100), AVSYNC_NORMAL);
	CHECK_EQ(avsync_audio_sync_check(0, 7000000), AVSYNC_INVALID);
	rf_log_clear();
	(void)avsync_audio_sync_check(0, 1);
	CHECK_EQ(rf_log_count(), 1);		/* one counter read */
	CHECK_EQ(cr_avsync_ioctl(0, 0x20000209u, 0), 0);
	CHECK_EQ(avsync_audio_sync_check(0, 1008101), AVSYNC_NORMAL);
	CHECK_EQ(cr_avsync_ioctl(0, 0x20000209u, 1), 0);	/* restore */
}

static void v10_get_sync_thresh(void)
{
	uint32_t v = 0;

	fresh();
	CHECK_EQ(cr_avsync_ioctl(0, 0x4004020bu, (unsigned long)&v), 0);
	CHECK_EQ(v, 180);
	CHECK_EQ(cr_avsync_ioctl(1, 0x4004020bu, (unsigned long)&v), 0);
	CHECK_EQ(v, 180);
}

static void v11_unknown_ioctl(void)
{
	uint32_t v = 0;

	fresh();
	CHECK_EQ(cr_avsync_ioctl(0, 0x12345678u, 0), -1);
	CHECK_EQ(rf_log_count(), 0);
	CHECK_EQ(cr_avsync_ioctl(0, 0x4004020bu, (unsigned long)&v), 0);
	CHECK_EQ(v, 180);
}

/* not a spec vector: byte-copy outputs and the video delay pass-through */
static void misc_ioctls(void)
{
	uint8_t buf[8];
	uint32_t v;
	float rate = 2.0f;

	fresh();
	rf_poke32(R_STC1, 0xa1b2c3d4);
	memset(buf, 0, sizeof(buf));
	CHECK_EQ(cr_avsync_ioctl(1, 0x40040200u, (unsigned long)(buf + 1)),
		 0);
	memcpy(&v, buf + 1, 4);
	CHECK_EQ(v, 0xa1b2c3d4);
	CHECK_EQ(cr_avsync_ioctl(1, 0x2000020fu, 300), 0);
	CHECK_EQ(avsync_get_video_delay_ms(1), 300);
	CHECK_EQ(cr_avsync_ioctl(1, 0x40040210u, (unsigned long)(buf + 3)),
		 0);
	memcpy(&v, buf + 3, 4);
	CHECK_EQ(v, 300);
	CHECK_EQ(cr_avsync_ioctl(1, 0x8004020du, 0), -1);
	CHECK_EQ(cr_avsync_ioctl(1, 0x8004020du, (unsigned long)&rate), 0);
	CHECK_EQ(rf_peek32(SND0_PHYS + 0xb8) & 0xffff, 149);
	avsync_set_video_delay_ms(1, 0);
}

int main(void)
{
	RUN(v1_get_tick);
	RUN(v2_get_ms);
	RUN(v3_tick_to_ms);
	RUN(v4_set_ms);
	RUN(v5_rate);
	RUN(v6_pause);
	RUN(v7_audio_update);
	RUN(v8_video_update);
	RUN(v9_sync_check);
	RUN(v10_get_sync_thresh);
	RUN(v11_unknown_ioctl);
	RUN(misc_ioctls);
	TEST_MAIN_END();
}
