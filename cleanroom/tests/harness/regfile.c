// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room test harness (host only): a flat little-endian register file
 * with an access log, implementing cr_io.h.  Sub-word accesses act on the
 * containing 32-bit word.  Used by tests whose spec vectors are expressed
 * as register reads/writes.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "cr_io.h"
#include "regfile.h"

#define RF_WORDS 4096
static struct { uintptr_t addr; uint32_t val; int used; } words[RF_WORDS];
static struct rf_access acc[RF_LOG_MAX];
static size_t nacc;
static uint64_t clk_us;
rf_hook_fn rf_hook;

void rf_reset(void)
{
	memset(words, 0, sizeof(words));
	nacc = 0;
}

static uint32_t *word(uintptr_t a)
{
	uintptr_t w = a & ~(uintptr_t)3;
	int i, freei = -1;

	for (i = 0; i < RF_WORDS; i++) {
		if (words[i].used && words[i].addr == w)
			return &words[i].val;
		if (!words[i].used && freei < 0)
			freei = i;
	}
	words[freei].used = 1;
	words[freei].addr = w;
	words[freei].val = 0;
	return &words[freei].val;
}

void rf_poke32(uintptr_t a, uint32_t v)
{
	*word(a) = v;
}

uint32_t rf_peek32(uintptr_t a)
{
	return *word(a);
}

void rf_log_clear(void)
{
	nacc = 0;
}

size_t rf_log_count(void)
{
	return nacc;
}

const struct rf_access *rf_log(size_t i)
{
	return i < nacc ? &acc[i] : NULL;
}

static void note(int write, unsigned int width, uintptr_t a, uint32_t v)
{
	if (nacc < RF_LOG_MAX) {
		acc[nacc].write = write;
		acc[nacc].width = width;
		acc[nacc].addr = a;
		acc[nacc].val = v;
		nacc++;
	}
}

static uint32_t rd(uintptr_t a, unsigned int width)
{
	unsigned int sh = (unsigned int)(a & 3) * 8;
	uint32_t v;

	if (rf_hook)
		rf_hook(0, width, a, 0);
	v = *word(a) >> sh;

	if (width == 1)
		v &= 0xff;
	else if (width == 2)
		v &= 0xffff;
	note(0, width, a, v);
	return v;
}

static void wr(uintptr_t a, unsigned int width, uint32_t v)
{
	unsigned int sh = (unsigned int)(a & 3) * 8;
	uint32_t mask = width == 4 ? 0xffffffffu :
			((width == 2 ? 0xffffu : 0xffu) << sh);
	uint32_t *w = word(a);

	note(1, width, a, v);
	*w = (*w & ~mask) | ((v << sh) & mask);
	if (rf_hook)
		rf_hook(1, width, a, v);
}

uint8_t cr_rd8(uintptr_t a) { return (uint8_t)rd(a, 1); }
uint16_t cr_rd16(uintptr_t a) { return (uint16_t)rd(a, 2); }
uint32_t cr_rd32(uintptr_t a) { return rd(a, 4); }
void cr_wr8(uintptr_t a, uint8_t v) { wr(a, 1, v); }
void cr_wr16(uintptr_t a, uint16_t v) { wr(a, 2, v); }
void cr_wr32(uintptr_t a, uint32_t v) { wr(a, 4, v); }
void cr_udelay(unsigned int us) { clk_us += us; }
void cr_msleep(unsigned int ms) { clk_us += (uint64_t)ms * 1000; }
uint32_t cr_now_ms(void) { return (uint32_t)(clk_us / 1000); }

void cr_log(const char *fmt, ...)
{
	(void)fmt;
}
