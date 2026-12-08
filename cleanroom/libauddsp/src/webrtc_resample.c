// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddsp.md (section 4)
 *
 * Fixed-ratio resampling planner on top of the WebRTC signal-processing
 * primitives (third_party/webrtc, BSD-3-Clause, used unmodified):
 * ratio classification, per-ratio block converters with per-channel
 * carry buffers, and the multi-channel entry point used by libauddrv.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "auddsp.h"

/* WebRTC primitives; declared here with the ABI-identical int/void*
 * types of this library's structs (int32_t is 'long' on the target) */
void WebRtcSpl_UpsampleBy2(const int16_t *in, size_t len, int16_t *out,
			   void *state);
void WebRtcSpl_DownsampleBy2(const int16_t *in, size_t len, int16_t *out,
			     void *state);
void WebRtcSpl_Resample16khzTo48khz(const int16_t *in, int16_t *out,
				    void *state, void *tmpmem);
void WebRtcSpl_Resample48khzTo16khz(const int16_t *in, int16_t *out,
				    void *state, void *tmpmem);
void WebRtcSpl_UpBy2ShortToInt(const int16_t *in, size_t len, void *out,
			       void *state);
void WebRtcSpl_UpBy2IntToShort(const void *in, size_t len, int16_t *out,
			       void *state);
void WebRtcSpl_Resample32khzTo24khz(const void *in, void *out, size_t k);

/* ---- 4.2 ------------------------------------------------------------ */

static int gcd(int a, int b)
{
	while (b) {
		int t = a % b;

		a = b;
		b = t;
	}
	return a;
}

int compute_mode(int in, int out)
{
	static const struct { short a, b, mode; } tab[] = {
		{1, 1, 0}, {1, 2, 1}, {1, 3, 2}, {1, 4, 3}, {1, 6, 4},
		{1, 12, 5}, {2, 3, 6}, {2, 11, 7}, {4, 11, 8}, {8, 11, 9},
		{11, 16, 10}, {11, 32, 11}, {2, 1, 12}, {3, 1, 13},
		{4, 1, 14}, {6, 1, 15}, {12, 1, 16}, {3, 2, 17},
		{11, 2, 18}, {11, 4, 19}, {11, 8, 20},
	};
	int g, a, b;
	unsigned int i;

	if (in / out == 8)
		return 21;
	if (in * 3 == out * 8)
		return 26;
	if (out / in == 8)
		return 22;
	if (in / 3 == out / 4)
		return 23;
	if (in / out == 16)
		return 24;
	if (in / out == 32)
		return 25;
	g = gcd(in, out);
	a = in / g;
	b = out / g;
	for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
		if (tab[i].a == a && tab[i].b == b)
			return tab[i].mode;
	return -1;
}

/* ---- 4.5 ------------------------------------------------------------ */

int buffer_size_ensure(int16_t **buf, size_t *size, size_t new_size)
{
	int16_t *p;

	if (!*buf) {
		*buf = malloc(new_size);
		if (!*buf)
			return -1;
		if (size)
			*size = new_size;
		return 0;
	}
	if (new_size <= *size)
		return -1;		/* big enough: callers accept this */
	p = realloc(*buf, new_size);
	if (!p) {
		free(*buf);
		*buf = NULL;
		return -1;
	}
	*buf = p;
	*size = new_size;
	return 0;
}

static int16_t *tmp_ensure(struct rescale_webrtc *p, size_t bytes)
{
	buffer_size_ensure(&p->tmp_mem, &p->tmp_mem_size, bytes);
	return p->tmp_mem;
}

/* ---- 4.4 block bookkeeping ------------------------------------------ */

struct blk {
	int16_t *carry;		/* carry block (NULL when there is none) */
	int16_t *rest;		/* first new sample after the carry block */
	size_t rest_len;	/* new samples to convert after it */
	size_t used;		/* samples converted in total */
};

/*
 * Common rule of section 4.4.  Returns 0 when the input only went into
 * the carry buffer, 1 when 'used' samples are ready (carry block first,
 * then 'rest').  The trailing 'left' samples are moved into the carry
 * buffer by blk_finish() after the conversion, because some converters
 * work in place in the caller's buffer.
 */
static int blk_plan(struct rescale_webrtc *p, int ch, int16_t *in, size_t n,
		    size_t B, struct blk *b)
{
	size_t rem = p->remains[ch], total = rem + n, left;

	if (total < B) {
		memcpy(p->remains_buf[ch] + rem, in, n * sizeof(int16_t));
		p->remains[ch] = total;
		return 0;
	}
	left = total % B;
	b->used = total - left;
	if (rem) {
		memcpy(p->remains_buf[ch] + rem, in, (B - rem) * sizeof(int16_t));
		b->carry = p->remains_buf[ch];
		b->rest = in + (B - rem);
		b->rest_len = b->used - B;
	} else {
		b->carry = NULL;
		b->rest = in;
		b->rest_len = b->used;
	}
	return 1;
}

static void blk_finish(struct rescale_webrtc *p, int ch, int16_t *in,
		       size_t n, const struct blk *b, size_t old_rem)
{
	size_t start = b->used - old_rem, left = n - start;

	memmove(p->remains_buf[ch], in + start, left * sizeof(int16_t));
	p->remains[ch] = left;
}

/* Resample16khzTo48khz over 'len' samples (multiple of 160) */
static int16_t *r16to48(struct rescale_webrtc *p, int ch, const int16_t *in,
			size_t len, int16_t *out)
{
	size_t i;

	for (i = 0; i + 160 <= len; i += 160, out += 480)
		WebRtcSpl_Resample16khzTo48khz(in + i, out, &p->state2[ch],
					       p->tmp_value);
	return out;
}

int resample_1_to_2(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	WebRtcSpl_UpsampleBy2(in, (size_t)n, out, p->state[ch]);
	*out_len = 2 * n;
	return 0;
}

int resample_1_to_3(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch];
	struct blk b;

	*out_len = 0;
	if (!blk_plan(p, ch, in, (size_t)n, 160, &b))
		return 0;
	if (b.carry)
		out = r16to48(p, ch, b.carry, 160, out);
	r16to48(p, ch, b.rest, b.rest_len, out);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(3 * b.used);
	return 0;
}

int resample_1_to_4(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	int16_t *t;

	*out_len = 0;
	t = tmp_ensure(p, 4u * (size_t)n);
	if (!t) {
		printf("tmp_mem is NULL\n");
		return -1;
	}
	WebRtcSpl_UpsampleBy2(in, (size_t)n, t, p->state[2 * ch]);
	WebRtcSpl_UpsampleBy2(t, 2u * (size_t)n, out, p->state[2 * ch + 1]);
	*out_len = 4 * n;
	return 0;
}

int resample_1_to_6(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch];
	struct blk b;
	int16_t *t;

	*out_len = 0;
	if (!blk_plan(p, ch, in, (size_t)n, 160, &b))
		return 0;
	t = tmp_ensure(p, 4 * b.used);
	if (!t) {
		blk_finish(p, ch, in, (size_t)n, &b, rem);
		return -1;
	}
	if (b.carry) {
		WebRtcSpl_UpsampleBy2(b.carry, 160, t, p->state[ch]);
		WebRtcSpl_UpsampleBy2(b.rest, b.rest_len, t + 320,
				      p->state[ch]);
	} else {
		WebRtcSpl_UpsampleBy2(b.rest, b.rest_len, t, p->state[ch]);
	}
	r16to48(p, ch, t, 2 * b.used, out);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(6 * b.used);
	return 0;
}

int resample_2_to_3(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch];
	struct blk b;
	int16_t *t, *e;

	*out_len = 0;
	if (!blk_plan(p, ch, in, (size_t)n, 160, &b))
		return 0;
	t = tmp_ensure(p, 6 * b.used);
	if (!t) {
		blk_finish(p, ch, in, (size_t)n, &b, rem);
		return 0;
	}
	e = t;
	if (b.carry)
		e = r16to48(p, ch, b.carry, 160, e);
	r16to48(p, ch, b.rest, b.rest_len, e);
	WebRtcSpl_DownsampleBy2(t, 3 * b.used, out, p->state[ch]);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)((3 * b.used) >> 1);
	return 0;
}

int resample_2_to_1(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch];
	struct blk b;

	*out_len = 0;
	if (!blk_plan(p, ch, in, (size_t)n, 4, &b))
		return 0;
	if (b.carry) {
		WebRtcSpl_DownsampleBy2(b.carry, 4, out, p->state[ch]);
		out += 2;
	}
	WebRtcSpl_DownsampleBy2(b.rest, b.rest_len, out, p->state[ch]);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(b.used >> 1);
	return 0;
}

int resample_4_to_1(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch];
	struct blk b;
	int16_t *t;

	*out_len = 0;
	if (!blk_plan(p, ch, in, (size_t)n, 8, &b))
		return 0;
	t = tmp_ensure(p, b.used);
	if (!t) {
		blk_finish(p, ch, in, (size_t)n, &b, rem);
		return 0;
	}
	if (b.carry) {
		WebRtcSpl_DownsampleBy2(b.carry, 8, t, p->state[2 * ch]);
		WebRtcSpl_DownsampleBy2(b.rest, b.rest_len, t + 4,
					p->state[2 * ch]);
	} else {
		WebRtcSpl_DownsampleBy2(b.rest, b.rest_len, t,
					p->state[2 * ch]);
	}
	WebRtcSpl_DownsampleBy2(t, b.used / 2, out, p->state[2 * ch + 1]);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(b.used >> 2);
	return 0;
}

/* k cascaded halvings of buf[0..len) in place; the last stage writes
 * 'dst'; states state[k*ch .. k*ch+k-1] */
static void down_cascade(struct rescale_webrtc *p, int ch, int k,
			 int16_t *buf, size_t len, int16_t *dst)
{
	int s;

	for (s = 0; s < k; s++, len /= 2)
		WebRtcSpl_DownsampleBy2(buf, len, s == k - 1 ? dst : buf,
					p->state[k * ch + s]);
}

static int down_pow2(struct rescale_webrtc *p, int n, int16_t *out,
		     int16_t *in, int ch, int *out_len, int k)
{
	size_t B = (size_t)1 << k, rem = p->remains[ch];
	struct blk b;

	if (!blk_plan(p, ch, in, (size_t)n, B, &b))
		return 0;		/* *out_len untouched */
	if (b.carry) {
		down_cascade(p, ch, k, b.carry, B, out);
		out += 1;
	}
	down_cascade(p, ch, k, b.rest, b.rest_len, out);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(b.used >> k);
	return 0;
}

int resample_8_to_1(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	return down_pow2(p, n, out, in, ch, out_len, 3);
}

int resample_16_to_1(struct rescale_webrtc *p, int n, int16_t *out,
		     int16_t *in, int ch, int *out_len)
{
	return down_pow2(p, n, out, in, ch, out_len, 4);
}

int resample_32_to_1(struct rescale_webrtc *p, int n, int16_t *out,
		     int16_t *in, int ch, int *out_len)
{
	return down_pow2(p, n, out, in, ch, out_len, 5);
}

int resample_8_to_3(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch];
	struct blk b;
	int16_t *t;

	if (!blk_plan(p, ch, in, (size_t)n, 1280, &b))
		return 0;
	t = tmp_ensure(p, 2 * b.used);
	if (!t) {
		blk_finish(p, ch, in, (size_t)n, &b, rem);
		return 0;
	}
	if (b.carry) {
		down_cascade(p, ch, 3, b.carry, 1280, t);
		down_cascade(p, ch, 3, b.rest, b.rest_len, t + 160);
	} else {
		down_cascade(p, ch, 3, b.rest, b.rest_len, t);
	}
	r16to48(p, ch, t, b.used >> 3, out);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(3 * (b.used >> 3));
	return 0;
}

int resample_1_to_8(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	int16_t *t;

	t = tmp_ensure(p, 12u * (size_t)n);
	if (!t) {
		printf("tmp_mem is NULL\n");
		*out_len = 0;
		return 0;
	}
	WebRtcSpl_UpsampleBy2(in, (size_t)n, t, p->state[3 * ch]);
	WebRtcSpl_UpsampleBy2(t, 2u * (size_t)n, t + 2 * n,
			      p->state[3 * ch + 1]);
	WebRtcSpl_UpsampleBy2(t + 2 * n, 4u * (size_t)n, out,
			      p->state[3 * ch + 2]);
	*out_len = 8 * n;
	return 0;
}

int resample_3_to_4(struct rescale_webrtc *p, int n, int16_t *out,
		    int16_t *in, int ch, int *out_len)
{
	size_t rem = p->remains[ch], i, third;
	struct blk b;
	int16_t *t, *e;

	*out_len = 0;
	if (!blk_plan(p, ch, in, (size_t)n, 480, &b))
		return 0;
	t = tmp_ensure(p, 6 * b.used);
	if (!t) {
		printf("tmp_mem is NULL\n");
		blk_finish(p, ch, in, (size_t)n, &b, rem);
		return -1;
	}
	e = t;
	if (b.carry) {
		WebRtcSpl_Resample48khzTo16khz(b.carry, e, &p->state3[ch],
					       p->tmp_value);
		e += 160;
	}
	for (i = 0; i + 480 <= b.rest_len; i += 480, e += 160)
		WebRtcSpl_Resample48khzTo16khz(b.rest + i, e, &p->state3[ch],
					       p->tmp_value);
	third = b.used / 3;
	WebRtcSpl_UpsampleBy2(t, third, t + third, p->state[2 * ch]);
	WebRtcSpl_UpsampleBy2(t + third, 2 * third, out,
			      p->state[2 * ch + 1]);
	blk_finish(p, ch, in, (size_t)n, &b, rem);
	*out_len = (int)(4 * third);
	return 0;
}

/* ---- 4.3 ------------------------------------------------------------ */

int resample_multi(struct rescale_webrtc *p, int n, int16_t *out,
		   int16_t *in, int ch, int *out_len)
{
	switch (compute_mode(p->sample_rate_in, p->sample_rate_out)) {
	case 1:
		WebRtcSpl_UpsampleBy2(in, (size_t)n, out, p->state[ch]);
		*out_len = 2 * n;
		break;
	case 2:  resample_1_to_3(p, n, out, in, ch, out_len); break;
	case 3:  resample_1_to_4(p, n, out, in, ch, out_len); break;
	case 4:  resample_1_to_6(p, n, out, in, ch, out_len); break;
	case 6:  resample_2_to_3(p, n, out, in, ch, out_len); break;
	case 12: resample_2_to_1(p, n, out, in, ch, out_len); break;
	case 14: resample_4_to_1(p, n, out, in, ch, out_len); break;
	case 21: resample_8_to_1(p, n, out, in, ch, out_len); break;
	case 22: resample_1_to_8(p, n, out, in, ch, out_len); break;
	case 23: resample_3_to_4(p, n, out, in, ch, out_len); break;
	case 24: resample_16_to_1(p, n, out, in, ch, out_len); break;
	case 25: resample_32_to_1(p, n, out, in, ch, out_len); break;
	case 26: resample_8_to_3(p, n, out, in, ch, out_len); break;
	default: break;			/* no conversion, nothing written */
	}
	return 0;
}

/* ---- 4.6 ------------------------------------------------------------ */

int resample_process_multi_times(struct rescale_webrtc *p, void *in,
				 void *out, int frames, int ipitch,
				 uint8_t channels)
{
	int c, n = 0;
	int16_t *planner;

	if (!p)
		return 0;
	if (channels == 1 && p->format == SND_PCM_FORMAT_S16_LE) {
		resample_multi(p, frames, out, in, 0, &n);
		return n;
	}
	if (!p->tmp_data_planner ||
	    p->tmp_data_planner_size < (size_t)frames * 4)
		buffer_size_ensure((int16_t **)&p->tmp_data_planner,
				   &p->tmp_data_planner_size,
				   (size_t)frames * 4);
	if (!p->tmp_data_planner)
		return 0;
	planner = p->tmp_data_planner;
	audsink_copy_to_s16lep(planner, in, frames, ipitch, channels,
			       p->format, p->access, p->align);
	for (c = 0; c < channels; c++)
		resample_multi(p, frames, (int16_t *)out + c * n,
			       planner + c * frames, c, &n);
	return n;
}

/* ---- 4.1: 16 -> 48 kHz chain for a partial block -------------------- */

void WebRtcSpl_Resample16khzTo48khz_left(const int16_t *in, int16_t *out,
					 WebRtcSpl_State16khzTo48khz *st,
					 int *tmp, int left)
{
	WebRtcSpl_UpBy2ShortToInt(in, (size_t)left, tmp + 16, st->S_16_32);
	memcpy(tmp + 8, st->S_32_24, 8 * sizeof(int));
	memcpy(st->S_32_24, tmp + 2 * left + 8, 8 * sizeof(int));
	WebRtcSpl_Resample32khzTo24khz(tmp + 8, tmp, (size_t)(left / 2));
	WebRtcSpl_UpBy2IntToShort(tmp, (size_t)(left * 3 / 2), out,
				  st->S_24_48);
}
