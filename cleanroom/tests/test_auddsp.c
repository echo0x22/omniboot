// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libauddsp (resampler part): vectors
 * H1-H5 and W1-W4 of specs/libauddsp.md section 10.  Sample generator and
 * hash format as defined there.
 */
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "harness/sha256.h"
#include "auddsp.h"

TEST_GLOBALS;

void WebRtcSpl_UpsampleBy2(const int16_t *in, size_t len, int16_t *out,
			   int32_t *st);
void WebRtcSpl_DownsampleBy2(const int16_t *in, size_t len, int16_t *out,
			     int32_t *st);

/* only reached for multi-channel/non-S16 input; not used by the vectors */
void audsink_copy_to_s16lep(void *dst, void *src, int frames, int ipitch,
			    int channels, int format, int access, int align)
{
	(void)dst; (void)src; (void)frames; (void)ipitch; (void)channels;
	(void)format; (void)access; (void)align;
}

static void lcg(int16_t *dst, size_t n, uint32_t seed)
{
	uint32_t x = seed;
	size_t k;

	for (k = 0; k < n; k++) {
		x = x * 1103515245u + 12345u;
		dst[k] = (int16_t)(x >> 16);
	}
}

static void check_sha(const void *p, size_t bytes, const char *want)
{
	char got[17];

	sha256_hex16(p, bytes, got);
	CHECK(!strcmp(got, want));
	if (strcmp(got, want))
		printf("    sha %s, want %s\n", got, want);
}

static void check_i16(const int16_t *got, const int *want, int n)
{
	int i;

	for (i = 0; i < n; i++)
		CHECK_EQ(got[i], want[i]);
}

static void h1_h2(void)
{
	static const int want[18] = { 0, 0, -58, 732, 1674, 2593, 3512, 4431,
		5349, 6268, 7187, 8106, 9024, 9943, 10862, 11781, 12699,
		13618 };
	struct rescale_hermite r;
	int16_t in[16], out[32];
	int i;

	init_hermite_scale(&r, 44100, 48000);
	CHECK_EQ(r.delta, 60211);
	for (i = 0; i < 16; i++)
		in[i] = (int16_t)(i * 1000);
	CHECK_EQ(resample_process(&r, (int *)in, (int *)out, 16, 16,
				  SND_PCM_ACCESS_RW_INTERLEAVED,
				  SND_PCM_FORMAT_S16_LE, 1), 18);
	check_i16(out, want, 18);
	CHECK_EQ(r.phase, 0x8996);
	CHECK_EQ(r.history[0][0], 13000);
	CHECK_EQ(r.history[0][1], 14000);
	CHECK_EQ(r.history[0][2], 15000);
}

static void h3(void)
{
	static const int want[8] = { 0, 0, 954, -1535, 17126, -26950, 7242,
				     -17068 };
	struct rescale_hermite r;
	int16_t in[960 + 8], out[2 * 500];
	int n;

	lcg(in, 960, 1);
	memset(in + 960, 0, 16);	/* see hermite.c: past-the-end = 0 */
	init_hermite_scale(&r, 48000, 44100);
	n = resample_process(&r, (int *)in, (int *)out, 480, 480,
			     SND_PCM_ACCESS_RW_INTERLEAVED,
			     SND_PCM_FORMAT_S16_LE, 2);
	CHECK_EQ(n, 442);
	check_i16(out, want, 8);
	check_sha(out, (size_t)n * 4, "03788d5bcf50c052");
	n = resample_process(&r, (int *)in, (int *)out, 480, 480,
			     SND_PCM_ACCESS_RW_INTERLEAVED,
			     SND_PCM_FORMAT_S16_LE, 2);
	CHECK_EQ(n, 441);
	check_sha(out, (size_t)n * 4, "5b606bfad390e718");
}

static void h4(void)
{
	static const int w0[6] = { 0, -2428, 9707, 32765, 32767, 32767 };
	static const int w48[6] = { 0, 2426, -9709, -32768, -32768, -32768 };
	struct rescale_hermite r;
	int16_t in[64], out[100];
	int i;

	for (i = 0; i < 32; i++) {
		in[i] = 32767;
		in[32 + i] = -32768;
	}
	init_hermite_scale(&r, 32000, 48000);
	CHECK_EQ(resample_process(&r, (int *)in, (int *)out, 32, 32,
				  SND_PCM_ACCESS_RW_NONINTERLEAVED,
				  SND_PCM_FORMAT_S16_LE, 2), 49);
	check_i16(out, w0, 6);
	check_i16(out + 48, w48, 6);
}

static void h5(void)
{
	struct rescale_hermite r;
	int16_t in[32], out[64];

	memset(in, 0, sizeof(in));
	init_hermite_scale(&r, 44100, 48000);
	CHECK_EQ(resample_process(&r, (int *)in, (int *)out, 32, 32, 0, 7, 1),
		 -22);
	init_hermite_scale(&r, 8000, 8000);
	CHECK_EQ(resample_process(&r, (int *)in, (int *)out, 32, 32, 0,
				  SND_PCM_FORMAT_S16_LE, 1), 32);
}

static void w1_w2(void)
{
	static const int u[16] = { 141, 979, 3218, 6391, 7947, 5267, -459,
		-4064, -2194, 1961, 2629, -539, -2350, -272, 1912, 698 };
	static const int d[8] = { 448, 4291, 9577, 7768, 7675, 8511, 7461,
				  8506 };
	int32_t st[8];
	int16_t in[16], out[16];
	int i;

	memset(st, 0, sizeof(st));
	memset(in, 0, sizeof(in));
	in[0] = 10000;
	WebRtcSpl_UpsampleBy2(in, 8, out, st);
	check_i16(out, u, 16);
	memset(st, 0, sizeof(st));
	for (i = 0; i < 16; i++)
		in[i] = 8000;
	WebRtcSpl_DownsampleBy2(in, 16, out, st);
	check_i16(out, d, 8);
}

static void w3_case(int rin, int rout, int frames, int mode, int nout,
		    const int *first6, const char *sha)
{
	struct rescale_webrtc *p = calloc(1, sizeof(*p));
	int16_t *in = calloc((size_t)frames + 16, 2);
	int16_t *out = calloc((size_t)frames * 8 + 64, 2);
	int n;

	p->sample_rate_in = rin;
	p->sample_rate_out = rout;
	p->format = SND_PCM_FORMAT_S16_LE;
	lcg(in, (size_t)frames, 7);
	CHECK_EQ(compute_mode(rin, rout), mode);
	n = resample_process_multi_times(p, in, out, frames, frames, 1);
	CHECK_EQ(n, nout);
	if (first6)
		check_i16(out, first6, 6);
	if (sha)
		check_sha(out, (size_t)n * 2, sha);
	free(p->tmp_mem);
	free(p->tmp_data_planner);
	free(p);
	free(in);
	free(out);
}

static void w3(void)
{
	static const int a[6] = { 0, 0, 0, 0, -1, -2 };
	static const int b[6] = { -577, -1950, 8924, 21787, 7372, 14888 };
	static const int c[6] = { 0, 0, -1, -4, -9, -21 };
	static const int d[6] = { 0, 0, 0, 0, 0, 0 };

	w3_case(16000, 48000, 160, 2, 480, a, "782366b2498e19d8");
	w3_case(48000, 16000, 480, 13, 0, NULL, NULL);
	w3_case(48000, 24000, 480, 12, 240, b, "9ce028c28a683e46");
	w3_case(8000, 64000, 100, 22, 800, c, "0338f39a7316adbd");
	w3_case(36000, 48000, 480, 23, 640, d, "86b9443b3d85257c");
	w3_case(48000, 32000, 480, 17, 0, NULL, NULL);
	w3_case(44100, 48000, 441, -1, 0, NULL, NULL);
}

static void w4(void)
{
	static const int v[][3] = {
		{48000, 48000, 0}, {24000, 48000, 1}, {16000, 48000, 2},
		{12000, 48000, 3}, {8000, 48000, 4}, {4000, 48000, 5},
		{32000, 48000, 6}, {22050, 44100, 1}, {44100, 48000, -1},
		{48000, 24000, 12}, {48000, 16000, 13}, {48000, 12000, 14},
		{48000, 8000, 15}, {96000, 8000, 16}, {48000, 32000, 17},
		{44100, 8000, -1}, {44100, 16000, -1}, {11025, 32000, -1},
		{64000, 8000, 21}, {8000, 64000, 22}, {36000, 48000, 23},
		{128000, 8000, 24}, {256000, 8000, 25}, {128000, 48000, 26},
		{49000, 6000, 21}, {7, 3, -1},
	};
	unsigned int i;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++)
		CHECK_EQ(compute_mode(v[i][0], v[i][1]), v[i][2]);
}

/* behaviour (no vector): carry buffers keep a block-split stream
 * identical to one big call */
static void carry_continuity(void)
{
	struct rescale_webrtc *a = calloc(1, sizeof(*a));
	struct rescale_webrtc *b = calloc(1, sizeof(*b));
	int16_t in[1000], in2[1000], o1[3000], o2[3000];
	int n1 = 0, n2 = 0, k, got, off = 0;

	a->sample_rate_in = b->sample_rate_in = 16000;
	a->sample_rate_out = b->sample_rate_out = 48000;
	a->format = b->format = SND_PCM_FORMAT_S16_LE;
	lcg(in, 960, 9);
	memcpy(in2, in, sizeof(in));
	n1 = resample_process_multi_times(a, in, o1, 960, 960, 1);
	for (k = 0; k < 960; k += 70) {
		int len = 960 - k < 70 ? 960 - k : 70;

		got = resample_process_multi_times(b, in2 + k, o2 + off, len,
						   len, 1);
		off += got;
	}
	n2 = off;
	CHECK_EQ(n1, 2880);
	CHECK_EQ(n2, 2880);
	CHECK(!memcmp(o1, o2, (size_t)n1 * 2));
	free(a);
	free(b);
}

int main(void)
{
	RUN(h1_h2);
	RUN(h3);
	RUN(h4);
	RUN(h5);
	RUN(w1_w2);
	RUN(w3);
	RUN(w4);
	RUN(carry_continuity);
	TEST_MAIN_END();
}
