// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddrv.md
 *
 * Field access helpers (section 2.2), the rate helpers (section 3) and the
 * weak default effect hooks (section 2.1).
 */
#include "aud_sdk.h"

void aud_fld(uintptr_t addr, unsigned int hi, unsigned int lo, uint32_t v)
{
	unsigned int width = hi - lo + 1;
	uint32_t mask, old;

	if (width >= 32) {
		cr_wr32(addr, v);
		return;
	}
	mask = ((1u << width) - 1u) << lo;
	old = cr_rd32(addr);
	cr_wr32(addr, (old & ~mask) | ((v << lo) & mask));
}

uint32_t aud_get(uintptr_t addr, unsigned int hi, unsigned int lo)
{
	unsigned int width = hi - lo + 1;
	uint32_t v = cr_rd32(addr) >> lo;

	return width >= 32 ? v : v & ((1u << width) - 1u);
}

void aud_sleep_ms(unsigned int ms)
{
#ifdef CR_HOST_TEST
	cr_msleep(ms);
#else
	msleep(ms);
#endif
}

/* ---- section 3 ---- */

int rate_group(unsigned int hz)
{
	static const unsigned int g0[] = { 5512, 11025, 22050, 44100, 88200,
		176400, 352800, 705600, 1411200 };
	static const unsigned int g1[] = { 6000, 8000, 12000, 16000, 24000,
		32000, 36000, 48000, 64000, 96000, 128000, 192000, 384000,
		768000, 1536000 };
	unsigned int i;

	for (i = 0; i < sizeof(g0) / sizeof(g0[0]); i++)
		if (hz == g0[i])
			return 0;
	for (i = 0; i < sizeof(g1) / sizeof(g1[0]); i++)
		if (hz == g1[i])
			return 1;
	return 2;
}

uint32_t get_closest_rate_in_group(uint32_t hz, int group)
{
	static const uint32_t g1[] = { 8000, 12000, 16000, 24000, 32000,
				       48000, 64000, 96000, 128000 };
	unsigned int i;

	if (group == 1) {
		for (i = 0; i < sizeof(g1) / sizeof(g1[0]); i++)
			if (g1[i] >= hz)
				return g1[i];
		return 192000;
	}
	if (hz <= 5512)
		return 5512;
	if (hz <= 12000)
		return 11025;
	if (hz <= 24000)
		return 22050;
	if (hz <= 48000)
		return 44100;
	if (hz <= 96000)
		return 88200;
	if (hz <= 192000)
		return 176400;
	if (hz <= 384000)
		return 352800;
	return 705600;
}

uint32_t rates_filter(uint32_t mask, int group)
{
	uint32_t r = group == 0 ? (mask & 0x4925) :
		     group == 1 ? (mask & 0xb6da) : mask;

	return r ? r : mask;
}

/* the two playback families of sections 3 and 4 */
int aud_family(unsigned int rate)
{
	switch (rate) {
	case 5512: case 11025: case 22050: case 44100: case 88200:
	case 176400:
		return 0;
	case 8000: case 12000: case 16000: case 24000: case 32000:
	case 48000: case 64000: case 96000: case 128000: case 192000:
		return 1;
	default:
		return -1;
	}
}

/* ---- weak effect hooks (2.1): no-ops, overridden by libauddsp and the
 * optional effect libraries ---- */
__attribute__((weak)) void dsp_eq_init(int rate, int ch, int bits) { }
__attribute__((weak)) void dsp_eq_process(void *buf, uint32_t bytes) { }
__attribute__((weak)) void dsp_eq_enable(int on) { }
__attribute__((weak)) void dsp_set_eq_coefs(int band, int cutoff, int q,
					    int gain) { }
__attribute__((weak)) int dsp_pbe_init(int rate, int ch, int bits)
{
	return 0;
}
__attribute__((weak)) void dsp_pbe_process(void *buf, uint32_t bytes) { }
__attribute__((weak)) void dsp_pbe_enable(int strength) { }
__attribute__((weak)) void dsp_pbe_precut(int db) { }
__attribute__((weak)) int dsp_pbe_deinit(void)
{
	return 0;
}
__attribute__((weak)) void audio_drc_get_param(float *gain, float *peak) { }
__attribute__((weak)) void audio_drc_set_param(float gain, float peak) { }
__attribute__((weak)) void *audio_drc_init(int rate, int ch, int bits)
{
	return NULL;
}
__attribute__((weak)) void *audio_eq6_init(int rate, int ch, int bits,
					   int mode)
{
	return NULL;
}
__attribute__((weak)) void *audio_lrbalance_init(int rate, int ch, int bits)
{
	return NULL;
}
__attribute__((weak)) void *audio_twotone_init(int rate, int ch, int bits,
					       int bass, int treble)
{
	return NULL;
}
