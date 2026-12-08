// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libviddrv chip/clock decoding: the four
 * vector rows of specs/libviddrv/chip.md section 4, plus the read-count
 * rules of section 2.
 */
#include "harness/test.h"
#include "harness/regfile.h"
#include "vid_chip.h"

TEST_GLOBALS;

static uint32_t dt_mhz;
uint32_t cr_vid_dt_cpu_pll_mhz(void) { return dt_mhz; }

struct row {
	uint32_t chip, clk, ddr, ovr, pll;
	uint32_t id, pkg, mb, type, mhz, cpu, us, dt;
};

static void run(const struct row *r)
{
	uint32_t mb = 0, type = 0, mhz = 0;

	rf_reset();
	rf_poke32(0xb8800000u, r->chip);
	rf_poke32(0xb8800070u, r->clk);
	rf_poke32(0xb8801000u, r->ddr);
	rf_poke32(0xb8800488u, r->ovr << 16);
	rf_poke32(0xb8800380u, r->pll);
	dt_mhz = r->dt;
	CHECK_EQ(hc_sys_get_chip_id(), r->id);
	CHECK_EQ(cr_vid_package(), r->pkg);
	CHECK_EQ(hc_sys_ic_get_ddr_info(&mb, &type, &mhz), 0);
	CHECK_EQ(mb, r->mb);
	CHECK_EQ(type, r->type);
	CHECK_EQ(mhz, r->mhz);
	CHECK_EQ(hc_sys_get_cpu_clock(), r->cpu);
	CHECK_EQ(get_us_diff(1000, 505000), r->us);
}

static void vectors(void)
{
	static const struct row rows[] = {
		{ 0x16000000, 0x510, 0x800002, 0x0000, 0, 0x10001, 0, 64, 3,
		  1066, 1188, 848, 0 },
		{ 0x16000000, 0x700, 0x800003, 0x802c, 0, 0x10001, 0, 128, 3,
		  1056, 1008, 1000, 1008 },
		{ 0x15120100, 0x720, 0x000001, 0x8058, 0x812b0900, 0x10000, 1,
		  32, 2, 1056, 810, 1244, 0 },
		{ 0x15120000, 0x060, 0x000000, 0x0000, 0, 0x10000, 0, 16, 2,
		  6, 594, 1696, 0 },
	};
	unsigned int i;

	for (i = 0; i < 4; i++)
		run(&rows[i]);
}

static void read_counts(void)
{
	uint32_t a, b, c;
	size_t i, n48a = 0, n1000 = 0, n380 = 0;

	rf_reset();
	rf_poke32(0xb8800000u, 0x15120000);
	rf_poke32(0xb8800070u, 0x700);		/* 1512, select 7 */
	rf_poke32(0xb8800488u, 0x80010000u);
	rf_poke32(0xb8800380u, 0x81530900);	/* last candidate */
	rf_log_clear();
	hc_sys_ic_get_ddr_info(&a, &b, &c);
	CHECK_EQ(hc_sys_get_cpu_clock(), 918);
	for (i = 0; i < rf_log_count(); i++) {
		n48a += rf_log(i)->addr == 0xb880048au;
		n1000 += rf_log(i)->addr == 0xb8801000u;
		n380 += rf_log(i)->addr == 0xb8800380u;
	}
	CHECK_EQ(n48a, 2);
	CHECK_EQ(n1000, 2);
	CHECK_EQ(n380, 6);
	CHECK(!cr_vid_adac_enabled());		/* package 0 */
	rf_poke32(0xb8800000u, 0x15120400);	/* package 4 */
	CHECK(cr_vid_adac_enabled());
}

int main(void)
{
	RUN(vectors);
	RUN(read_counts);
	TEST_MAIN_END();
}
