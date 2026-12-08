// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libmipidrv.md
 *
 * MIPI-DSI host and 4-lane D-PHY: register field model (spec 3), clock
 * derivation (4.3), bring-up (4.4), mode switches (4.6), packet send and
 * read (4.7, 4.8).  Register Rnnn is at host + 0xnnn for all three blocks
 * (PHY = host + 0x100, aux = host + 0x200).
 */
#include <string.h>
#include "cr_io.h"
#include "mipi_core.h"

#define PLL_STATUS_REG		0xB8800390u
#define REF_HZ			12000000u
#define PS_PER_S		1000000000000ull

#define R(h, n)			((h) + (n))

void cr_mipi_fld(uintptr_t addr, unsigned int hi, unsigned int lo,
		 uint32_t val)
{
	unsigned int width = hi - lo + 1;
	uint32_t mask, v;

	if (width >= 32) {
		cr_wr32(addr, val);
		return;
	}
	mask = ((1u << width) - 1u) << lo;
	v = cr_rd32(addr);
	cr_wr32(addr, (v & ~mask) | ((val << lo) & mask));
}

static uint32_t fld_get(uintptr_t addr, unsigned int hi, unsigned int lo)
{
	unsigned int width = hi - lo + 1;
	uint32_t v = cr_rd32(addr) >> lo;

	return width >= 32 ? v : v & ((1u << width) - 1u);
}

/* ---- 4.2 pixel clock --------------------------------------------- */

float cr_mipi_pclk_mhz(uintptr_t host, unsigned int code)
{
	static const float mhz[16] = {
		85.0f, 27.0f, 33.0f, 49.0f, 66.0f, 74.0f, 85.0f, 108.0f,
		6.6f, 9.0f, 39.6f, 74.25f, 148.5f, 54.0f, 132.0f, 297.0f,
	};
	uint32_t v;
	float num, den;

	(void)host;
	if (code == 0xFF) {
		v = cr_rd32(PLL_STATUS_REG);
		if (!(v & 0x80000000u))
			return 85.0f;
		num = (float)((((v >> 16) & 0x3FF) + 1) * 12);
		den = (float)(((v >> 8) & 0x3F) + 1) *
		      (float)((v & 0x3F) + 1);
		return num / den;
	}
	return code < 16 ? mhz[code] : 85.0f;
}

/* ---- 4.3 clock derivation ------------------------------------------ */

static uint32_t ps_of(uint32_t hz)
{
	return hz ? (uint32_t)(PS_PER_S / hz) : 0;
}

void cr_mipi_hal_load(struct cr_mipi_hal *h, const struct cr_mipi_cfg *c)
{
	const struct mipi_display_timing *t;
	uint32_t lanes, p, base, fb, rem, best = REF_HZ, byte3;
	float bytes_f;

	memset(h, 0, sizeof(*h));
	h->c = *c;
	t = &h->c.t;
	lanes = t->lane_num;

	h->pclk_mhz = cr_mipi_pclk_mhz(c->host, t->pclk);
	h->bytes_per_pixel = t->color_mode > 2 ? 3 : 2;
	h->pclk_hz = (uint32_t)(h->pclk_mhz * 1e6f);
	if (lanes) {
		bytes_f = (float)h->bytes_per_pixel * (h->pclk_mhz * 1e6f) /
			  (float)lanes;
		h->byte_hz = (uint32_t)bytes_f;
	} else {
		h->byte_hz = 0xFFFFFFFFu;	/* +inf saturates */
	}
	h->lane_bps = h->byte_hz * 8;
	h->byte_ps = ps_of(h->byte_hz);
	h->pclk_ps = ps_of(h->pclk_hz);
	if (t->clk_frequency >= 80000001u && t->clk_frequency <= 1000000000u)
		h->lane_bps = t->clk_frequency;

	for (p = 1; p <= 31; p++) {
		base = REF_HZ / p;
		fb = h->lane_bps / base;
		rem = h->lane_bps % base;
		if (rem < best && fb < 512) {
			best = rem;
			h->prediv = p;
			h->fbdiv = fb;
			if (!rem)
				break;
		}
	}

	byte3 = h->byte_hz;
	h->esc_hz = byte3 / (byte3 / REF_HZ + 1);
	h->lane_bps = h->prediv ? (REF_HZ / h->prediv) * h->fbdiv : 0;
	h->byte_hz = h->lane_bps / 8;
	h->byte_ps = ps_of(h->byte_hz);
	h->ui_ps = ps_of(h->lane_bps);
	h->ref_ps = 83333;
	h->esc_ps = ps_of(h->esc_hz);
	h->pkt_cfg = t->packet_cfg;
}

/* ---- 3.3 per-lane tables --------------------------------------------- */

#define M(x) ((x) * 1000000u)

static uint32_t tab_a(uint32_t r)
{
	if (r < M(300)) return 0x7F;
	if (r < M(400)) return 0x7E;
	if (r < M(500)) return 0x7C;
	if (r < M(600)) return 0x70;
	if (r < M(700)) return 0x40;
	if (r < M(800)) return 0x02;
	if (r <= M(1000)) return 0x08;
	if (r <= M(1400)) return 0x03;
	if (r <= M(1600)) return 0x42;
	if (r <= M(1800)) return 0x47;
	if (r <= M(2200)) return 0x64;
	if (r <= M(2400)) return 0x33;
	if (r <= M(2500)) return 0x54;
	return 0x00;
}

static uint32_t tab_b_data(uint32_t r)
{
	if (r < M(110)) return 2;
	if (r < M(150)) return 3;
	if (r < M(200)) return 4;
	if (r < M(250)) return 5;
	if (r < M(300)) return 6;
	if (r < M(500)) return 7;
	if (r < M(700)) return 8;
	if (r <= M(1000)) return 9;
	if (r <= M(1400)) return 0x14;
	if (r <= M(2000)) return 0x0E;
	if (r <= M(2500)) return 0x15;
	return tab_a(r);
}

static uint32_t tab_b_clk(uint32_t r)
{
	if (r < M(150)) return 0x16;
	if (r < M(250)) return 0x17;
	if (r < M(300)) return 0x18;
	if (r < M(400)) return 0x19;
	if (r < M(500)) return 0x1B;
	if (r < M(600)) return 0x1D;
	if (r < M(700)) return 0x1E;
	if (r < M(800)) return 0x1F;
	if (r < M(1000)) return 0x20;
	if (r < M(1400)) return 0x32;
	if (r < M(1600)) return 0x36;
	if (r < M(2000)) return 0x7A;
	if (r < M(2200)) return 0x7E;
	if (r < M(2500)) return 0x7F;
	return tab_a(r);
}

static uint32_t tab_c(uint32_t r, uint32_t b)
{
	if (r < M(200)) return 2;
	if (r < M(400)) return 4;
	if (r < M(500)) return 8;
	if (r < M(600)) return 0x10;
	if (r < M(1000)) return 0x30;
	if (r < M(1800)) return 0x0F;
	if (r < M(2200)) return 0x0B;
	if (r < M(2500)) return 0x6A;
	return b;
}

static uint32_t tab_d(uint32_t r)
{
	if (r < M(300)) return 2;
	if (r < M(600)) return 3;
	if (r <= M(1000)) return 5;
	if (r <= M(1200)) return 6;
	if (r <= M(1400)) return 9;
	if (r <= M(1600)) return 0x0D;
	if (r <= M(1800)) return 0x0E;
	if (r <= M(2000)) return 0x11;
	if (r <= M(2400)) return 0x13;
	if (r <= M(2500)) return 0x15;
	return 0x3F;
}

#define LANE_CLK	0x40

/* lane base L (0x40 clock, 0x60..0xC0 data 0..3), registers R100+L+x */
void cr_mipi_program_lane(const struct cr_mipi_hal *h, unsigned int base)
{
	uintptr_t host = h->c.host;
	uintptr_t l = host + 0x100 + base;
	uint32_t r = h->lane_bps;
	uint32_t a = tab_a(r);
	uint32_t b = base == LANE_CLK ? tab_b_clk(r) : tab_b_data(r);
	uint32_t c = tab_c(r, b);
	uint32_t d = tab_d(r);
	uint32_t t = h->byte_ps ? 120000u / h->byte_ps + 1 : 1;
	uint32_t ref = h->ref_ps ? 1010000000u / h->ref_ps + 1 : 0x400;
	int idx = -1;

	if (base >= 0x40 && base <= 0xC0 && !(base & 0x1F))
		idx = (int)((base - 0x40) >> 5);
	if (idx >= 0)
		cr_mipi_fld(l + 0x00, 4, 4, h->c.t.swap_flags >> idx);
	cr_mipi_fld(l + 0x04, 22, 16, a);
	cr_mipi_fld(l + 0x04, 29, 24, b);
	cr_mipi_fld(l + 0x04, 23, 23, b > 0x6F);
	cr_mipi_fld(l + 0x08, 6, 0, c);
	cr_mipi_fld(l + 0x08, 12, 8, t);
	cr_mipi_fld(l + 0x10, 14, 14, (t >> 5) & 1);
	if (base == LANE_CLK) {
		uint32_t ui = h->ui_ps, bp = h->byte_ps ? h->byte_ps : 1;

		cr_mipi_fld(host + 0x148, 19, 16, (52 * ui + 60000) / bp + 1);
		cr_mipi_fld(host + 0x150, 7, 6, (t >> 5) & 1);
		cr_mipi_fld(host + 0x14C, 19, 16, 10 * ui / bp + 1);
	}
	if (ref > 0x3FF)
		ref = 0x2FF;
	cr_mipi_fld(l + 0x0C, 15, 8, ref & 0xFF);
	cr_mipi_fld(l + 0x0C, 1, 0, ref >> 8);
	cr_mipi_fld(l + 0x04, 13, 8, d);
	cr_mipi_fld(l + 0x10, 5, 0, 8);
	cr_mipi_fld(l + 0x10, 13, 8, 3);
	cr_mipi_fld(l + 0x10, 21, 16, 10);
}

/* data lanes from the highest down, then the clock lane */
void cr_mipi_program_lanes(const struct cr_mipi_hal *h, unsigned int n)
{
	int i;

	if (n < 1 || n > 4)
		return;
	for (i = (int)n - 1; i >= 0; i--)
		cr_mipi_program_lane(h, 0x60 + 0x20 * (unsigned int)i);
	cr_mipi_program_lane(h, LANE_CLK);
}

/* ---- 3.5 resets, source select ------------------------------------ */

static void phy_reset(const struct cr_mipi_cfg *c)
{
	uintptr_t a = c->rstctl + 4;
	uint32_t v = cr_rd32(a);

	cr_wr32(a, v | 0x80);
	cr_mipi_sleep_ms(3);
	cr_wr32(a, v & ~0x80u);
}

static void host_reset(const struct cr_mipi_cfg *c)
{
	uintptr_t a = c->rstctl;
	uint32_t v = cr_rd32(a);

	cr_wr32(a, (v & 0x00FFFFFFu) | 0x40000000u);
	cr_mipi_sleep_ms(3);
	cr_wr32(a, v & 0x00FFFFFFu);
	cr_mipi_sleep_ms(2);
}

void cr_mipi_set_src_sel(const struct cr_mipi_cfg *c)
{
	cr_mipi_fld(c->sysmux, 19, 16, c->src_sel);
	cr_mipi_fld(c->sysmux + 4, 19, 16, c->src_sel);
}

int cr_mipi_enabled_flag(uintptr_t host)
{
	return (int)fld_get(R(host, 0x200), 3, 3);
}

void cr_mipi_set_enabled_flag(uintptr_t host)
{
	cr_wr32(R(host, 0x200), cr_rd32(R(host, 0x200)) | 8);
}

/* R00C DPI flags and colour coding, then the system-mux mirror */
static void write_dpi(uintptr_t host, uintptr_t sysmux, uint32_t color,
		      uint32_t loosely_from_mode, uint32_t hs, uint32_t vs)
{
	cr_mipi_fld(R(host, 0x00C), 4, 2, color);
	cr_mipi_fld(R(host, 0x00C), 10, 10,
		    loosely_from_mode == 3 || loosely_from_mode == 4);
	cr_mipi_fld(R(host, 0x00C), 9, 9, 0);
	cr_mipi_fld(R(host, 0x00C), 8, 8, 0);
	cr_mipi_fld(R(host, 0x00C), 7, 7, hs == 1);
	cr_mipi_fld(R(host, 0x00C), 6, 6, vs == 1);
	cr_mipi_fld(R(host, 0x00C), 5, 5, 0);
	cr_mipi_fld(R(host, 0x00C), 1, 0, 0);
	cr_mipi_fld(sysmux + 4, 22, 20, color);
}

/* ---- 4.6 mode switches --------------------------------------------- */

static void video_onoff(const struct cr_mipi_hal *h, int on)
{
	uintptr_t host = h->c.host;
	uint32_t flags = h->c.t.dsi_flags;
	unsigned int bit;

	if (flags != CR_MIPI_DEFAULT_FLAGS) {
		cr_wr32(R(host, 0x01C), flags & ~2u);
		return;
	}
	cr_mipi_fld(R(host, 0x01C), 0, 0, on ? 1 : 0);
	cr_mipi_fld(R(host, 0x01C), 2, 1, 2);
	for (bit = 3; bit <= 9; bit++)
		cr_mipi_fld(R(host, 0x01C), bit, bit, 1);
}

static void video_timing(const struct cr_mipi_hal *h)
{
	const struct mipi_display_timing *t = &h->c.t;
	uintptr_t host = h->c.host;
	uint32_t bp = h->byte_ps ? h->byte_ps : 1;

	cr_mipi_fld(R(host, 0x028), 17, 9, t->h_back_len * h->pclk_ps / bp);
	cr_mipi_fld(R(host, 0x028), 31, 18, t->h_total_len * h->pclk_ps / bp);
	cr_mipi_fld(R(host, 0x028), 8, 0, t->h_sync_len * h->pclk_ps / bp);
	cr_mipi_fld(R(host, 0x02C), 26, 16, t->v_active_len);
	cr_mipi_fld(R(host, 0x02C), 15, 10, t->v_front_len);
	cr_mipi_fld(R(host, 0x02C), 9, 4, t->v_back_len);
	cr_mipi_fld(R(host, 0x02C), 3, 0, t->v_sync_len);
	cr_mipi_fld(R(host, 0x020), 10, 0, t->h_active_len);
}

static void video_timing_zero(uintptr_t host)
{
	cr_mipi_fld(R(host, 0x028), 17, 9, 0);
	cr_mipi_fld(R(host, 0x028), 31, 18, 0);
	cr_mipi_fld(R(host, 0x028), 8, 0, 0);
	cr_mipi_fld(R(host, 0x02C), 26, 16, 0);
	cr_mipi_fld(R(host, 0x02C), 15, 10, 0);
	cr_mipi_fld(R(host, 0x02C), 9, 4, 0);
	cr_mipi_fld(R(host, 0x02C), 3, 0, 0);
	cr_mipi_fld(R(host, 0x020), 10, 0, 0);
}

void cr_mipi_cmd_mode(const struct cr_mipi_hal *h)
{
	cr_mipi_fld(R(h->c.host, 0x05C), 0, 0, 1);
	video_onoff(h, 0);
	cr_mipi_fld(R(h->c.host, 0x024), 15, 0, 0x1FFF);
}

void cr_mipi_video_mode(const struct cr_mipi_hal *h)
{
	video_timing(h);
	cr_mipi_fld(R(h->c.host, 0x05C), 0, 0, 1);
	cr_mipi_fld(R(h->c.host, 0x024), 15, 0, 0x4000);
	video_onoff(h, 1);
}

/* ---- 4.4 panel power-up and controller bring-up ------------------- */

static int pin_ok(const struct cr_mipi_gpio *g)
{
	return g->pin != CR_MIPI_NO_PIN;
}

void cr_mipi_panel_power_up(const struct cr_mipi_cfg *c)
{
	int i;

	for (i = 0; i < CR_MIPI_MAX_LCD_EN; i++)
		if (pin_ok(&c->lcd_en[i]))
			cr_mipi_gpio_out(c->lcd_en[i].pin);
	if (pin_ok(&c->lcd_reset))
		cr_mipi_gpio_out(c->lcd_reset.pin);
	if (c->enable.valid)
		cr_mipi_gpio_out(c->enable.pin);
	if (c->reset.valid)
		cr_mipi_gpio_out(c->reset.pin);
	cr_mipi_sleep_ms(c->init_delay_ms);

	for (i = 0; i < CR_MIPI_MAX_LCD_EN; i++) {
		if (!pin_ok(&c->lcd_en[i]))
			continue;
		cr_mipi_gpio_set(c->lcd_en[i].pin, c->lcd_en[i].level ^ 1);
		cr_mipi_gpio_out(c->lcd_en[i].pin);
	}
	if (c->enable.valid)
		cr_mipi_gpio_set(c->enable.pin, c->enable.level);
	cr_mipi_sleep_ms(c->enable_delay_ms);

	if (pin_ok(&c->lcd_reset)) {
		cr_mipi_gpio_out(c->lcd_reset.pin);
		cr_mipi_gpio_set(c->lcd_reset.pin, c->lcd_reset.level);
	}
	if (c->reset.valid)
		cr_mipi_gpio_set(c->reset.pin, c->reset.level);
	cr_mipi_sleep_ms(c->reset_delay_ms);

	if (pin_ok(&c->lcd_reset)) {
		cr_mipi_gpio_out(c->lcd_reset.pin);
		cr_mipi_gpio_set(c->lcd_reset.pin, c->lcd_reset.level ^ 1);
	}
	if (c->reset.valid)
		cr_mipi_gpio_set(c->reset.pin, 1);
	cr_mipi_sleep_ms(c->prepare_delay_ms);
	cr_mipi_sleep_ms(10);
}

static uint32_t lane_pattern(uint32_t lanes)
{
	switch (lanes) {
	case 1: return 0x45;
	case 2: return 0x4D;
	case 3: return 0x5D;
	default: return 0x7D;
	}
}

static uint32_t drive_code(uint32_t ds)
{
	static const uint8_t code[4] = { 0x1, 0x3, 0xE, 0xF };

	return ds < 4 ? code[ds] : 0xF;
}

/* poll a status bit: up to 11 reads, 2 ms after each of the first 10
 * failures; returns the 1-based read on which it was seen, 0 if never */
static int poll_bit(uintptr_t a, unsigned int bit)
{
	int i;

	for (i = 1; i <= 11; i++) {
		if (fld_get(a, bit, bit))
			return i;
		if (i <= 10)
			cr_mipi_sleep_ms(2);
	}
	return 0;
}

#define BIST_TIMEOUT_MS	1000	/* the original has none, see STATUS.md */

int cr_mipi_bringup(struct cr_mipi_hal *h)
{
	const struct cr_mipi_cfg *c = &h->c;
	const struct mipi_display_timing *t = &c->t;
	uintptr_t host = c->host;
	uint32_t lanes, i;
	int seen, ret = 0;

	if (!c->valid)
		return -1;

	/* 1: BIST */
	phy_reset(c);
	cr_mipi_fld(R(host, 0x200), 24, 24, 1);
	phy_reset(c);
	cr_mipi_fld(R(host, 0x200), 25, 25, 1);
	cr_mipi_fld(R(host, 0x200), 24, 24, 1);
	for (i = 0; !fld_get(R(host, 0x200), 29, 29); i++) {
		if (i >= BIST_TIMEOUT_MS) {
			cr_mipi_note("mipi: BIST did not finish");
			return -1;
		}
		cr_mipi_sleep_ms(1);
	}
	if (!fld_get(R(host, 0x200), 28, 28)) {
		cr_mipi_note("mipi: BIST failed");
		return -1;
	}

	/* 2-3: PHY power-on */
	cr_mipi_fld(R(host, 0x200), 24, 24, 0);
	phy_reset(c);
	lanes = c->dupl_2lane ? 4 : t->lane_num;
	cr_mipi_fld(R(host, 0x104), 7, 0, h->fbdiv & 0xFF);
	cr_mipi_fld(R(host, 0x100), 29, 29, (h->fbdiv >> 8) & 1);
	cr_mipi_fld(R(host, 0x100), 28, 24, h->prediv);
	cr_mipi_sleep_ms(2);
	cr_mipi_fld(R(host, 0x100), 15, 8, 0xE4);
	cr_mipi_fld(R(host, 0x100), 7, 0, lane_pattern(lanes));
	cr_mipi_fld(R(host, 0x108), 3, 0, drive_code(t->drive_strength));
	cr_mipi_fld(R(host, 0x108), 27, 24, drive_code(t->drive_strength));
	cr_mipi_fld(R(host, 0x100), 15, 8, 0xE0);
	cr_mipi_sleep_ms(5);
	cr_mipi_fld(R(host, 0x120), 7, 0, 0x1E);
	cr_mipi_fld(R(host, 0x120), 7, 0, 0x1F);

	/* 4: calibration, host reset */
	cr_mipi_fld(R(host, 0x200), 23, 16, 0xF1);
	cr_mipi_sleep_ms(1);
	cr_mipi_fld(R(host, 0x200), 23, 16, 0x00);
	cr_mipi_sleep_ms(1);
	host_reset(c);

	/* 5: lanes */
	if (c->dupl_2lane) {
		cr_mipi_fld(R(host, 0x200), 27, 27, 1);
		cr_mipi_program_lanes(h, 4);
	} else {
		cr_mipi_program_lanes(h, t->lane_num);
	}

	/* 6: controller setup */
	write_dpi(host, c->sysmux, t->color_mode, t->color_mode,
		  t->h_sync_level, t->v_sync_level);
	cr_mipi_fld(R(host, 0x008), 7, 0, 7);
	cr_mipi_fld(R(host, 0x008), 15, 8, 1);
	cr_mipi_fld(R(host, 0x010), 5, 2, 0);
	cr_mipi_fld(R(host, 0x010), 12, 9, 0);
	cr_mipi_fld(R(host, 0x010), 1, 0, 1);
	cr_mipi_fld(R(host, 0x010), 8, 8, 0);
	cr_mipi_fld(R(host, 0x010), 7, 6, 1);
	cr_mipi_fld(R(host, 0x014), 15, 0, 0x1a);
	cr_mipi_fld(R(host, 0x014), 31, 16, 10);
	cr_mipi_fld(R(host, 0x018), 6, 0, h->pkt_cfg & 0xFF);
	cr_mipi_fld(R(host, 0x020), 10, 0, 0);
	cr_mipi_fld(R(host, 0x020), 20, 11, 0);
	cr_mipi_fld(R(host, 0x020), 30, 21, 0);
	cr_mipi_fld(R(host, 0x024), 15, 0, 0x1FFF);
	video_timing_zero(host);
	for (i = 0; i < 2; i++) {
		cr_mipi_fld(R(host, 0x030), 11, 0, 0);
		cr_mipi_fld(R(host, 0x030), 19, 12, 0x28);
		cr_mipi_fld(R(host, 0x030), 27, 20, 0x28);
	}
	cr_mipi_fld(R(host, 0x058), 1, 0, t->lane_num - 1);
	cr_mipi_fld(R(host, 0x054), 0, 0, 1);
	cr_mipi_fld(R(host, 0x054), 1, 1, 1);
	cr_mipi_fld(R(host, 0x054), 2, 2, 1);
	(void)cr_rd32(R(host, 0x060));
	cr_mipi_fld(R(host, 0x05C), 0, 0, 1);

	/* 7: host power, PLL lock, lane ready */
	cr_mipi_fld(R(host, 0x004), 0, 0, 1);
	seen = poll_bit(R(host, 0x060), 0);
	if (seen == 11) {		/* the original's only failure report */
		cr_mipi_note("mipi: phylock fail");
		ret = -1;
	} else if (!seen) {		/* reported here as well (spec 4.4) */
		cr_mipi_note("mipi: PHY PLL never locked");
		ret = -1;
	}
	(void)poll_bit(R(host, 0x060), 2);
	return ret;
}

/* ---- 4.7 packets --------------------------------------------------- */

static void push_long(uintptr_t host, const uint8_t *p, uint32_t len)
{
	uint32_t i, w;

	for (i = 0; i + 4 <= len; i += 4)
		cr_wr32(R(host, 0x038), (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 |
			(uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24);
	if (i < len) {
		w = 0;
		for (; i < len; i++)
			w |= (uint32_t)p[i] << (8 * (i & 3));
		cr_wr32(R(host, 0x038), w);
	}
}

int cr_mipi_send_packet(uintptr_t host, uint8_t type, uint8_t len,
			uint8_t delay_ms, const uint8_t *p)
{
	uint32_t hdr, st;

	if (type == 0x05) {
		cr_wr32(R(host, 0x034), 0x05u | (uint32_t)p[0] << 8);
	} else if (type == 0x15) {
		cr_wr32(R(host, 0x034), 0x15u | (uint32_t)p[0] << 8 |
					(uint32_t)p[1] << 16);
	} else if (type == 0x29 || type == 0x39) {
		push_long(host, p, len);
		cr_wr32(R(host, 0x034), (uint32_t)type | (uint32_t)len << 8);
	} else {
		if (len <= 2) {
			hdr = type;
			if (len >= 1)
				hdr |= (uint32_t)p[0] << 8;
			if (len == 2)
				hdr |= (uint32_t)p[1] << 16;
			cr_wr32(R(host, 0x034), hdr);
		} else {
			push_long(host, p, len);
			cr_wr32(R(host, 0x034),
				(uint32_t)type | (uint32_t)len << 8);
		}
		(void)fld_get(R(host, 0x048), 17, 0);
	}
	st = fld_get(R(host, 0x048), 17, 0);
	cr_mipi_sleep_ms(delay_ms ? delay_ms : 2);
	return (st & 0x80) ? -1 : 0;
}

/* records: type, delay_ms, length, payload[length] */
int cr_mipi_send_list(uintptr_t host, const uint8_t *buf, uint32_t count)
{
	uint32_t off = 0;
	int ret = 0;

	while (off < count) {
		if (count - off < 3 || buf[off + 2] > count - off - 3)
			return -1;
		ret = cr_mipi_send_packet(host, buf[off], buf[off + 2],
					  buf[off + 1], buf + off + 3);
		off += 3u + buf[off + 2];
	}
	return ret;
}

/* ---- 4.8 reading --------------------------------------------------- */

int cr_mipi_dcs_read(uintptr_t host, uint8_t type, uint8_t cmd0,
		     uint8_t cmd1, uint8_t timeout, uint8_t size,
		     uint8_t *data)
{
	uint32_t v, n = 0;

	cr_wr32(R(host, 0x034), (uint32_t)type | (uint32_t)cmd0 << 8 |
				(uint32_t)cmd1 << 16);
	(void)cr_rd32(R(host, 0x03C));
	while (n < timeout) {
		cr_mipi_sleep_ms(1);
		n++;
		if (!fld_get(R(host, 0x03C), 6, 6))
			break;
	}
	v = cr_rd32(R(host, 0x038));
	if (size >= 1 && size <= 3) {
		data[0] = (uint8_t)v;
		if (size >= 2)
			data[1] = (uint8_t)(v >> 8);
		if (size == 3)
			data[2] = (uint8_t)(v >> 16);
	}
	if (n > 19)
		cr_mipi_note("mipi: dcs read timeout");
	if (fld_get(R(host, 0x060), 4, 4))
		return 0;
	(void)cr_rd32(R(host, 0x060));
	cr_mipi_fld(R(host, 0x200), 12, 12, 1);
	cr_mipi_fld(R(host, 0x160), 31, 24, 7);
	cr_mipi_fld(R(host, 0x160), 31, 24, 0);
	cr_mipi_fld(R(host, 0x200), 12, 12, 0);
	return -1;
}

/* ---- ioctl helpers ---------------------------------------------------- */

void cr_mipi_set_format(struct cr_mipi_cfg *c, const struct cr_mipi_hal *h,
			uint32_t mode)
{
	c->t.color_mode = (mipi_lcd_color_mode_e)mode;
	write_dpi(c->host, c->sysmux, mode, h->c.t.color_mode,
		  h->c.t.h_sync_level, h->c.t.v_sync_level);
}

void cr_mipi_set_cfg(struct cr_mipi_cfg *c, struct cr_mipi_hal *h,
		     uint32_t cfg)
{
	c->t.packet_cfg = cfg & 0xFF;
	h->pkt_cfg = cfg & 0xFF;
	cr_mipi_fld(R(c->host, 0x018), 6, 0, cfg & 0xFF);
}

void cr_mipi_gpio_enable(const struct cr_mipi_cfg *c, unsigned long on)
{
	int i;

	for (i = 0; i < CR_MIPI_MAX_LCD_EN; i++) {
		if (!pin_ok(&c->lcd_en[i]))
			continue;
		cr_mipi_gpio_set(c->lcd_en[i].pin,
				 on ? c->lcd_en[i].level ^ 1 : c->lcd_en[i].level);
		cr_mipi_gpio_out(c->lcd_en[i].pin);
	}
	if (c->enable.valid)
		cr_mipi_gpio_set(c->enable.pin, on ? c->enable.level : 1);
}
