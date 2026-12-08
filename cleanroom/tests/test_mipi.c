// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libmipidrv: the test vectors of
 * specs/libmipidrv.md section 9 (pixel clock, clock derivation, lane
 * programming write sequences, packets), plus behaviour tests of the
 * ioctl layer from section 4.5.  The "no DSI node" vector needs the RTOS
 * device tree and is covered by the link test / inspection only.
 */
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "harness/regfile.h"
#include "cr_io.h"
#include "mipi_ioctl.h"

TEST_GLOBALS;

#define HOST	0xb884a000u

static int gpio_ops;
void cr_mipi_gpio_out(uint32_t pin) { (void)pin; gpio_ops++; }
void cr_mipi_gpio_set(uint32_t pin, uint32_t v) { (void)pin; (void)v; gpio_ops++; }
void cr_mipi_sleep_ms(uint32_t ms) { cr_msleep(ms); }
void cr_mipi_note(const char *m) { (void)m; }

static void test_pclk(void)
{
	static const float want[17] = {
		85, 27, 33, 49, 66, 74, 85, 108, 6.6f, 9, 39.6f, 74.25f,
		148.5f, 54, 132, 297, 85,
	};
	unsigned int i;

	rf_reset();
	for (i = 0; i <= 16; i++)
		CHECK(cr_mipi_pclk_mhz(HOST, i) == want[i]);
	CHECK_EQ(rf_log_count(), 0);		/* no register read */
	rf_poke32(0xb8800390u, 0x80630101u);
	CHECK(cr_mipi_pclk_mhz(HOST, 0xFF) == 300.0f);
	rf_poke32(0xb8800390u, 0x00630101u);
	CHECK(cr_mipi_pclk_mhz(HOST, 0xFF) == 85.0f);
	CHECK_EQ(rf_log_count(), 2);
}

static void cfg_for(struct cr_mipi_cfg *c, unsigned int code,
		    unsigned int lanes, unsigned int mode, uint32_t clkf)
{
	memset(c, 0, sizeof(*c));
	c->host = HOST;
	c->sysmux = 0xb8800444u;
	c->rstctl = 0xb8800080u;
	c->t.pclk = (unsigned char)code;
	c->t.lane_num = (unsigned char)lanes;
	c->t.color_mode = (mipi_lcd_color_mode_e)mode;
	c->t.clk_frequency = clkf;
	c->t.packet_cfg = 0x1C;
	c->t.dsi_flags = 0x3FD;
	c->valid = 1;
}

static void check_clocks(unsigned int code, unsigned int lanes,
			 unsigned int mode, uint32_t clkf,
			 const uint32_t w[10])
{
	struct cr_mipi_cfg c;
	struct cr_mipi_hal h;

	cfg_for(&c, code, lanes, mode, clkf);
	cr_mipi_hal_load(&h, &c);
	CHECK_EQ(h.prediv, w[0]);
	CHECK_EQ(h.fbdiv, w[1]);
	CHECK_EQ(h.lane_bps, w[2]);
	CHECK_EQ(h.byte_hz, w[3]);
	CHECK_EQ(h.pclk_hz, w[4]);
	CHECK_EQ(h.esc_hz, w[5]);
	CHECK_EQ(h.ui_ps, w[6]);
	CHECK_EQ(h.byte_ps, w[7]);
	CHECK_EQ(h.pclk_ps, w[8]);
	CHECK_EQ(h.esc_ps, w[9]);
}

static void test_clock_derivation(void)
{
	static const uint32_t v1[10] = { 4, 297, 891000000, 111375000,
		148500000, 11137500, 1122, 8978, 6734, 89786 };
	static const uint32_t v2[10] = { 2, 99, 594000000, 74250000,
		74250000, 10607142, 1683, 13468, 13468, 94276 };
	static const uint32_t v3[10] = { 1, 40, 480000000, 60000000,
		66000000, 9900000, 2083, 16666, 15151, 101010 };

	rf_reset();
	check_clocks(12, 4, MIPI_COLOR_RGB888, 0, v1);
	check_clocks(11, 2, MIPI_COLOR_RGB565_0, 0, v2);
	check_clocks(4, 4, MIPI_COLOR_RGB888, 480000000, v3);
}

struct wv {
	uint32_t off;
	uint32_t val;
};

/* compare the write sequence (relative to HOST) starting at write #skip */
static void check_writes(const struct wv *w, size_t n, size_t skip)
{
	size_t i, k = 0;

	for (i = 0; i < rf_log_count() && k < n + skip; i++) {
		const struct rf_access *a = rf_log(i);

		if (!a->write)
			continue;
		if (k >= skip) {
			CHECK_EQ(a->addr - HOST, w[k - skip].off);
			CHECK_EQ(a->val, w[k - skip].val);
		}
		k++;
	}
	CHECK_EQ(k, n + skip);
}

static void lane_case(unsigned int code, unsigned int lanes,
		      unsigned int mode, uint32_t clkf, unsigned int base,
		      const struct wv *w, size_t n, size_t skip)
{
	struct cr_mipi_cfg c;
	struct cr_mipi_hal h;

	rf_reset();
	cfg_for(&c, code, lanes, mode, clkf);
	cr_mipi_hal_load(&h, &c);
	rf_log_clear();
	cr_mipi_program_lane(&h, base);
	check_writes(w, n, skip);
}

#define N(a) (sizeof(a) / sizeof((a)[0]))

static void test_lane_programming(void)
{
	static const struct wv c891[] = {
		{0x140, 0x0}, {0x144, 0x80000}, {0x144, 0x20080000},
		{0x144, 0x20080000}, {0x148, 0x30}, {0x148, 0xe30},
		{0x150, 0x0}, {0x148, 0xe0e30}, {0x150, 0x0},
		{0x14c, 0x20000}, {0x14c, 0x2ff00}, {0x14c, 0x2ff02},
		{0x144, 0x20080500}, {0x150, 0x8}, {0x150, 0x308},
		{0x150, 0xa0308},
	};
	static const struct wv d891[] = {
		{0x160, 0x0}, {0x164, 0x80000}, {0x164, 0x9080000},
		{0x164, 0x9080000}, {0x168, 0x30}, {0x168, 0xe30},
		{0x170, 0x0}, {0x16c, 0xff00}, {0x16c, 0xff02},
		{0x164, 0x9080500}, {0x170, 0x8}, {0x170, 0x308},
		{0x170, 0xa0308},
	};
	static const struct wv c594[] = {
		{0x140, 0x0}, {0x144, 0x700000}, {0x144, 0x1d700000},
		{0x144, 0x1d700000}, {0x148, 0x10}, {0x148, 0x910},
		{0x150, 0x0}, {0x148, 0xb0910}, {0x150, 0x0},
		{0x14c, 0x20000}, {0x14c, 0x2ff00}, {0x14c, 0x2ff02},
		{0x144, 0x1d700300}, {0x150, 0x8}, {0x150, 0x308},
		{0x150, 0xa0308},
	};
	static const struct wv d594[] = {
		{0x160, 0x0}, {0x164, 0x700000}, {0x164, 0x8700000},
		{0x164, 0x8700000}, {0x168, 0x10}, {0x168, 0x910},
		{0x170, 0x0}, {0x16c, 0xff00}, {0x16c, 0xff02},
		{0x164, 0x8700300}, {0x170, 0x8}, {0x170, 0x308},
		{0x170, 0xa0308},
	};
	static const struct wv c480[] = {	/* from the 2nd write on */
		{0x144, 0x7c0000}, {0x144, 0x1b7c0000}, {0x144, 0x1b7c0000},
		{0x148, 0x8}, {0x148, 0x808}, {0x150, 0x0},
		{0x148, 0xb0808}, {0x150, 0x0}, {0x14c, 0x20000},
		{0x14c, 0x2ff00}, {0x14c, 0x2ff02}, {0x144, 0x1b7c0300},
		{0x150, 0x8}, {0x150, 0x308}, {0x150, 0xa0308},
	};
	static const struct wv d480[] = {
		{0x164, 0x7c0000}, {0x164, 0x77c0000}, {0x164, 0x77c0000},
		{0x168, 0x8}, {0x168, 0x808}, {0x170, 0x0},
		{0x16c, 0xff00}, {0x16c, 0xff02}, {0x164, 0x77c0300},
		{0x170, 0x8}, {0x170, 0x308}, {0x170, 0xa0308},
	};

	lane_case(12, 4, MIPI_COLOR_RGB888, 0, 0x40, c891, N(c891), 0);
	lane_case(12, 4, MIPI_COLOR_RGB888, 0, 0x60, d891, N(d891), 0);
	lane_case(11, 2, MIPI_COLOR_RGB565_0, 0, 0x40, c594, N(c594), 0);
	lane_case(11, 2, MIPI_COLOR_RGB565_0, 0, 0x60, d594, N(d594), 0);
	lane_case(4, 4, MIPI_COLOR_RGB888, 480000000, 0x40, c480, N(c480), 1);
	lane_case(4, 4, MIPI_COLOR_RGB888, 480000000, 0x60, d480, N(d480), 1);
}

static void test_lane_order(void)
{
	struct cr_mipi_cfg c;
	struct cr_mipi_hal h;
	uint32_t first[8];
	size_t i, n = 0;

	rf_reset();
	cfg_for(&c, 12, 4, MIPI_COLOR_RGB888, 0);
	cr_mipi_hal_load(&h, &c);
	rf_log_clear();
	cr_mipi_program_lanes(&h, 4);
	/* the swap-bit write opens each lane: bases C0, A0, 80, 60, 40 */
	for (i = 0; i < rf_log_count() && n < 8; i++) {
		const struct rf_access *a = rf_log(i);
		uint32_t off = (uint32_t)(a->addr - HOST - 0x100);

		if (a->write && (off & 0x1f) == 0 && off >= 0x40 &&
		    off <= 0xc0)
			first[n++] = off;
	}
	CHECK_EQ(n, 5);
	CHECK_EQ(first[0], 0xc0);
	CHECK_EQ(first[1], 0xa0);
	CHECK_EQ(first[2], 0x80);
	CHECK_EQ(first[3], 0x60);
	CHECK_EQ(first[4], 0x40);
	rf_log_clear();
	cr_mipi_program_lanes(&h, 0);
	cr_mipi_program_lanes(&h, 5);
	CHECK_EQ(rf_log_count(), 0);
}

static void packet_case(uint8_t type, uint8_t len, uint8_t delay,
			const uint8_t *pl, const struct wv *w, size_t n,
			uint32_t wait_ms, int r048_reads)
{
	uint32_t t0;
	size_t i;
	int reads = 0;

	rf_reset();
	t0 = cr_now_ms();
	CHECK_EQ(cr_mipi_send_packet(HOST, type, len, delay, pl), 0);
	CHECK_EQ(cr_now_ms() - t0, wait_ms);
	check_writes(w, n, 0);
	for (i = 0; i < rf_log_count(); i++)
		if (!rf_log(i)->write && rf_log(i)->addr == HOST + 0x48)
			reads++;
	CHECK_EQ(reads, r048_reads);
}

static void test_packets(void)
{
	static const uint8_t p1[] = { 0x29 };
	static const uint8_t p2[] = { 0x36, 0x48 };
	static const uint8_t p3[] = { 0x11, 0x22, 0x33, 0x44, 0x55 };
	static const uint8_t p4[] = { 0xb0, 0x04 };
	static const uint8_t p5[] = { 0x01, 0x02, 0x03 };
	static const struct wv w1[] = { {0x034, 0x2905} };
	static const struct wv w2[] = { {0x034, 0x483615} };
	static const struct wv w3[] = { {0x038, 0x44332211}, {0x038, 0x55},
					{0x034, 0x539} };
	static const struct wv w4[] = { {0x034, 0x4b023} };
	static const struct wv w5[] = { {0x038, 0x30201}, {0x034, 0x329} };

	packet_case(0x05, 0, 0, p1, w1, 1, 2, 1);
	packet_case(0x15, 1, 5, p2, w2, 1, 5, 1);
	packet_case(0x39, 5, 0, p3, w3, 3, 2, 1);
	packet_case(0x23, 2, 1, p4, w4, 1, 1, 2);
	packet_case(0x29, 3, 0, p5, w5, 2, 2, 1);

	rf_reset();
	rf_poke32(HOST + 0x48, 0x80);		/* error bit 7 */
	CHECK_EQ(cr_mipi_send_packet(HOST, 0x05, 0, 0, p1), -1);
}

static void test_send_list(void)
{
	/* two records then one whose length overruns the buffer */
	static const uint8_t ok[] = { 0x05, 0, 1, 0x11, 0x15, 3, 2, 0x36, 0 };
	static const uint8_t bad[] = { 0x05, 0, 1, 0x11, 0x39, 0, 9, 1, 2 };

	rf_reset();
	CHECK_EQ(cr_mipi_send_list(HOST, ok, sizeof(ok)), 0);
	CHECK_EQ(rf_peek32(HOST + 0x34), 0x3615);
	CHECK_EQ(cr_mipi_send_list(HOST, ok, 0), 0);
	CHECK_EQ(cr_mipi_send_list(HOST, bad, sizeof(bad)), -1);
}

static void test_dcs_read(void)
{
	uint8_t d[3] = { 0, 0, 0 };

	rf_reset();
	rf_poke32(HOST + 0x38, 0x00c0ffee);
	rf_poke32(HOST + 0x60, 0x10);		/* read data valid */
	CHECK_EQ(cr_mipi_dcs_read(HOST, 0x06, 0x0a, 0, 5, 2, d), 0);
	CHECK_EQ(rf_peek32(HOST + 0x34), 0x0a06);
	CHECK_EQ(d[0], 0xee);
	CHECK_EQ(d[1], 0xff);
	CHECK_EQ(d[2], 0);

	/* busy for the whole timeout, no valid data: recovery, -1 */
	rf_reset();
	rf_poke32(HOST + 0x3c, 0x40);
	CHECK_EQ(cr_mipi_dcs_read(HOST, 0x06, 0x0a, 0, 3, 1, d), -1);
	CHECK_EQ(rf_peek32(HOST + 0x200) & (1u << 12), 0);
	CHECK_EQ(rf_peek32(HOST + 0x160) >> 24, 0);
}

static void test_ioctl_layer(void)
{
	static struct cr_mipi_drv d;
	struct mipi_display_timing t;
	uint8_t cmds[4 + 32];
	uint32_t cnt = 4;

	rf_reset();
	memset(&d, 0, sizeof(d));
	cfg_for(&d.cfg, 12, 4, MIPI_COLOR_RGB888, 0);
	cr_mipi_hal_load(&d.hal, &d.cfg);

	CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_SET_CFG, 0x1234), 0);
	CHECK_EQ(rf_peek32(HOST + 0x18) & 0x7f, 0x34);
	CHECK_EQ(d.cfg.t.packet_cfg, 0x34);

	memset(&t, 0, sizeof(t));
	t.h_total_len = 1234;
	CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_SET_TIMING, (unsigned long)&t),
		 0);
	memset(&t, 0, sizeof(t));
	CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_GET_TIMING, (unsigned long)&t),
		 0);
	CHECK_EQ(t.h_total_len, 1234);
	CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_DCS_WRITE, 0), -1);
	CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_DCS_READ, 0), -1);
	CHECK_EQ(cr_mipi_ioctl(&d, 0x12345678u, 0), 0);

	memcpy(cmds, &cnt, 4);
	cmds[4] = 0x05; cmds[5] = 0; cmds[6] = 1; cmds[7] = 0x29;
	CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_SET_DCS_INIT_SEQUENCE, 0), 0);
	CHECK(d.seq_buf == NULL);
	/* the ioctl copies a whole struct hc_dcs_cmds (4036 bytes) */
	{
		static uint8_t full[4 + MIPI_MAX_PACKET_SIZE];

		memcpy(full, cmds, 8);
		CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_SET_DCS_INIT_SEQUENCE,
				       (unsigned long)full), 0);
		CHECK(d.seq_buf != NULL);
		CHECK_EQ(d.cfg.init_seq_len, 4);
		rf_log_clear();
		CHECK_EQ(cr_mipi_ioctl(&d, CR_MIPI_DSI_SEND_DCS_INIT_SEQUENCE,
				       0), 0);
		CHECK_EQ(rf_peek32(HOST + 0x34), 0x2905);
	}
	free(d.seq_buf);

	/* mode switches with the default flags 0x3FD */
	rf_reset();
	cr_mipi_cmd_mode(&d.hal);
	CHECK_EQ(rf_peek32(HOST + 0x24) & 0xffff, 0x1FFF);
	CHECK_EQ(rf_peek32(HOST + 0x1c), 0x3FC);	/* bit 0 off */
	CHECK_EQ(rf_peek32(HOST + 0x5c) & 1, 1);
	cr_mipi_video_mode(&d.hal);
	CHECK_EQ(rf_peek32(HOST + 0x24) & 0xffff, 0x4000);
	CHECK_EQ(rf_peek32(HOST + 0x1c), 0x3FD);
	/* other flags: written directly with bit 1 cleared */
	d.hal.c.t.dsi_flags = 0x7;
	rf_log_clear();
	cr_mipi_cmd_mode(&d.hal);
	CHECK_EQ(rf_peek32(HOST + 0x1c), 0x5);
}

int main(void)
{
	RUN(test_pclk);
	RUN(test_clock_derivation);
	RUN(test_lane_programming);
	RUN(test_lane_order);
	RUN(test_packets);
	RUN(test_send_list);
	RUN(test_dcs_read);
	RUN(test_ioctl_layer);
	TEST_MAIN_END();
}
