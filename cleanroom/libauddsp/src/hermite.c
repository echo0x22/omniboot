// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddsp.md (section 3)
 *
 * 4-point cubic Hermite (Catmull-Rom) resampler, 16.16 phase, Q31
 * fraction, ten PCM formats.  Kept for bit-compatibility: the interpolation
 * kernel and its wrap-around arithmetic, the 2-sample lag of a fresh state,
 * history kept in the buffer's own representation, the per-call phase
 * bookkeeping.  Fixed (spec section 11, "may fix"): history samples past
 * the end of the input read as 0 instead of reading beyond the buffer, and
 * non-interleaved output never writes past a channel's oframes slot.
 */
#include <errno.h>
#include <string.h>
#include "auddsp.h"

void init_hermite_scale(struct rescale_hermite *r, int in_freq, int out_freq)
{
	memset(r, 0, sizeof(*r));
	r->frequency = (unsigned int)in_freq;
	r->frequency_out = (unsigned int)out_freq;
	r->delta = out_freq ? (unsigned int)(((int64_t)in_freq << 16) /
					     out_freq) : 0;
}

void resample_flush(struct rescale_hermite *r)
{
	r->phase = 0;
	memset(r->history, 0, sizeof(r->history));
}

static int fmt_ok(int f)
{
	return (f >= SND_PCM_FORMAT_S8 && f <= SND_PCM_FORMAT_S24_LE) ||
	       f == SND_PCM_FORMAT_U24_LE || f == SND_PCM_FORMAT_S32_LE ||
	       f == SND_PCM_FORMAT_U32_LE;
}

/* raw element (sign/zero-extended from its type, not byte-swapped) */
static int32_t elem_get(const void *base, size_t i, int f)
{
	switch (f) {
	case SND_PCM_FORMAT_S8:
		return ((const int8_t *)base)[i];
	case SND_PCM_FORMAT_U8:
		return ((const uint8_t *)base)[i];
	case SND_PCM_FORMAT_S16_LE:
	case SND_PCM_FORMAT_S16_BE:
		return ((const int16_t *)base)[i];
	case SND_PCM_FORMAT_U16_LE:
	case SND_PCM_FORMAT_U16_BE:
		return ((const uint16_t *)base)[i];
	default:
		return ((const int32_t *)base)[i];
	}
}

static uint16_t bswap16(uint32_t v)
{
	return (uint16_t)(((v & 0xff) << 8) | ((v >> 8) & 0xff));
}

/* raw element -> sample value */
static int32_t elem_val(int32_t raw, int f)
{
	if (f == SND_PCM_FORMAT_S16_BE)
		return (int16_t)bswap16((uint32_t)raw);
	if (f == SND_PCM_FORMAT_U16_BE)
		return bswap16((uint32_t)raw);
	return raw;
}

static int32_t clamp(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static void elem_put(void *base, size_t i, int f, int32_t y)
{
	switch (f) {
	case SND_PCM_FORMAT_S8:
		((int8_t *)base)[i] = (int8_t)clamp(y, -128, 127);
		break;
	case SND_PCM_FORMAT_U8:
		((uint8_t *)base)[i] = (uint8_t)clamp(y, 0, 255);
		break;
	case SND_PCM_FORMAT_S16_LE:
		((int16_t *)base)[i] = (int16_t)clamp(y, -32768, 32767);
		break;
	case SND_PCM_FORMAT_S16_BE:
		((uint16_t *)base)[i] =
			bswap16((uint32_t)clamp(y, -32768, 32767));
		break;
	case SND_PCM_FORMAT_U16_LE:
		((uint16_t *)base)[i] = (uint16_t)clamp(y, 0, 65535);
		break;
	case SND_PCM_FORMAT_U16_BE:
		((uint16_t *)base)[i] = bswap16((uint32_t)clamp(y, 0, 65535));
		break;
	case SND_PCM_FORMAT_S24_LE:
		((int32_t *)base)[i] = clamp(y, -0x800000, 0x7FFFFF);
		break;
	case SND_PCM_FORMAT_U24_LE:
		((int32_t *)base)[i] = clamp(y, 0, 0xFFFFFF);
		break;
	default:			/* S32/U32: no saturation */
		((int32_t *)base)[i] = y;
		break;
	}
}

/* bits 62..31 of the signed 64-bit product */
static int32_t mq31(int32_t a, int32_t f)
{
	return (int32_t)(((int64_t)a * f) >> 31);
}

static int32_t wadd(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a + (uint32_t)b);
}

static int32_t wsub(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a - (uint32_t)b);
}

struct chan {
	const void *in;
	size_t stride, base;
	unsigned long frames;
	int f;
	const int32_t *hist;
};

/* raw element s[k] of the virtual stream (history for k < 0) */
static int32_t sraw(const struct chan *c, long k)
{
	if (k < 0)
		return c->hist[k + 3];
	if ((unsigned long)k >= c->frames)
		return 0;		/* past the input end (see header) */
	return elem_get(c->in, c->base + (size_t)k * c->stride, c->f);
}

int resample_process(struct rescale_hermite *r, int *in, int *out,
		     snd_pcm_uframes_t frames, snd_pcm_uframes_t ipitch,
		     snd_pcm_access_t access, snd_pcm_format_t format,
		     uint8_t channels)
{
	uint32_t oframes, phase, frac, last_phase = 0;
	int32_t x0, x1, x2, x3, v, c1, c2, c3, y, hist[3];
	unsigned long pos, j, produced = 0;
	struct chan ch;
	unsigned int c;
	int i;

	if (r->frequency_out == r->frequency)
		return (int)frames;
	if (!fmt_ok(format))
		return -EINVAL;
	oframes = (uint32_t)(r->frequency_out * (uint32_t)frames) /
		  r->frequency;

	for (c = 0; c < channels; c++) {
		ch.in = in;
		ch.frames = frames;
		ch.f = format;
		ch.hist = hist;
		if (access == SND_PCM_ACCESS_RW_NONINTERLEAVED) {
			ch.base = (size_t)c * ipitch;
			ch.stride = 1;
		} else {
			ch.base = c;
			ch.stride = channels;
		}
		for (i = 0; i < 3; i++)
			hist[i] = r->history[c][i];

		phase = r->phase;
		j = 0;
		for (pos = phase >> 16; pos < frames; pos = phase >> 16) {
			x0 = elem_val(sraw(&ch, (long)pos - 3), format);
			x1 = elem_val(sraw(&ch, (long)pos - 2), format);
			x2 = elem_val(sraw(&ch, (long)pos - 1), format);
			x3 = elem_val(sraw(&ch, (long)pos), format);
			frac = (phase & 0xFFFF) << 15;
			v = wsub(x2, x1);
			c3 = wsub(wsub(wsub(x3, x0), v) >> 1, v);
			c2 = wsub(wadd(wadd(v, v), x0), wadd(x1, x3) >> 1);
			c1 = wsub(x2, x0) >> 1;
			y = wadd(x1, mq31(wadd(c1, mq31(wadd(c2,
				mq31(c3, (int32_t)frac)), (int32_t)frac)),
				(int32_t)frac));
			if (access == SND_PCM_ACCESS_RW_NONINTERLEAVED) {
				if (j < oframes)
					elem_put(out, (size_t)c * oframes + j,
						 format, y);
			} else {
				elem_put(out, j * channels + c, format, y);
			}
			j++;
			phase += r->delta;
		}
		for (i = 0; i < 3; i++)
			r->history[c][i] = sraw(&ch, (long)pos - 3 + i);
		last_phase = phase - (uint32_t)(pos << 16);
		produced = j;
	}
	r->phase = channels ? last_phase : 0;
	return (int)produced;
}
