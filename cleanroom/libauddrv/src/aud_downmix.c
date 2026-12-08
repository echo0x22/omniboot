// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddrv.md (section 11)
 *
 * Multichannel -> stereo downmix: a 25-entry table per sample size.
 * Entry k is a function f(n, ch0, stride0, ..., chK, strideK, out) that
 * reads one sample per input channel and frame (advancing each channel by
 * its own stride, in samples) and writes left/right as the Q12 weighted
 * sum.  16-bit: int32 products and sum, result truncated to int16 (no
 * saturation).  24-bit (int32 samples): int64 sum, low 32 bits of the
 * arithmetic shift.  No SDK source declares the getters, so the table is
 * returned as an array of generic function pointers (aud_sdk.h).
 */
#include "aud_sdk.h"

#define Q 12

struct mix {
	int n;			/* input channels */
	int copy;		/* 2.1: left = c0, right = c1 unweighted */
	int16_t l[8], r[8];	/* Q12 weights per input channel */
};

static const struct mix mx_mono = { 1, 0, { 0xb54 }, { 0xb54 } };
static const struct mix mx_2point1 = { 2, 1, { 0 }, { 0 } };
static const struct mix mx_2_1 = { 3, 0,
	{ 0xaa9, 0, 0x557 }, { 0, 0xaa9, 0x557 } };
static const struct mix mx_surround = { 3, 0,
	{ 0xa07, 0, 0x5f9 }, { 0, 0xa07, 0x5f9 } };
static const struct mix mx_4point0 = { 4, 0,
	{ 0x834, 0, 0x4e3, 0x2e9 }, { 0, 0x834, 0x4e3, 0x2e9 } };
static const struct mix mx_2_2 = { 4, 0,
	{ 0x95e, 0, 0x6a2, 0 }, { 0, 0x95e, 0, 0x6a2 } };
static const struct mix mx_quad = { 4, 0,
	{ 0xaa9, 0, 0x557, 0 }, { 0, 0xaa9, 0, 0x557 } };
static const struct mix mx_5point0 = { 5, 0,
	{ 0x6f2, 0, 0x423, 0x4eb, 0 }, { 0, 0x6f2, 0x423, 0, 0x4eb } };
static const struct mix mx_5point0_back = { 5, 0,
	{ 0x7a1, 0, 0x48c, 0x3d3, 0 }, { 0, 0x7a1, 0x48c, 0, 0x3d3 } };
static const struct mix mx_6point0 = { 6, 0,
	{ 0x605, 0, 0x396, 0x443, 0, 0x223 },
	{ 0, 0x605, 0x396, 0, 0x443, 0x223 } };
static const struct mix mx_6point0_front = { 6, 0,
	{ 0x69f, 0x4b0, 0, 0, 0x4b0, 0 },
	{ 0, 0, 0x69f, 0x4b0, 0, 0x4b0 } };
static const struct mix mx_hexagonal = { 6, 0,
	{ 0x687, 0, 0x3e3, 0x345, 0, 0x251 },
	{ 0, 0x687, 0x3e3, 0, 0x345, 0x251 } };
static const struct mix mx_7point0 = { 7, 0,
	{ 0x5b4, 0, 0x366, 0x40a, 0, 0x2dc, 0 },
	{ 0, 0x5b4, 0x366, 0, 0x40a, 0, 0x2dc } };
static const struct mix mx_7point0_front = { 7, 0,
	{ 0x550, 0x3c3, 0, 0, 0x32a, 0x3c3, 0 },
	{ 0, 0, 0x550, 0x3c3, 0x32a, 0, 0x3c3 } };
static const struct mix mx_7point1_wide_back = { 7, 0,
	{ 0x5b4, 0x40a, 0, 0, 0x366, 0x2dc, 0 },
	{ 0, 0, 0x5b4, 0x40a, 0x366, 0, 0x2dc } };
static const struct mix mx_octagonal = { 8, 0,
	{ 0x510, 0, 0x304, 0x396, 0, 0x28a, 0, 0x1cc },
	{ 0, 0x510, 0x304, 0, 0x396, 0, 0x28a, 0x1cc } };

static void mix16(const struct mix *m, int n, const int16_t **p,
		  const int *stride, int16_t *out)
{
	int32_t l, r;
	int f, c;

	for (f = 0; f < n; f++) {
		if (m->copy) {
			l = *p[0];
			r = *p[1];
		} else {
			l = r = 0;
			for (c = 0; c < m->n; c++) {
				l += (int32_t)m->l[c] * *p[c];
				r += (int32_t)m->r[c] * *p[c];
			}
			l >>= Q;
			r >>= Q;
		}
		for (c = 0; c < m->n; c++)
			p[c] += stride[c];
		*out++ = (int16_t)l;
		*out++ = (int16_t)r;
	}
}

static void mix24(const struct mix *m, int n, const int32_t **p,
		  const int *stride, int32_t *out)
{
	int64_t l, r;
	int f, c;

	for (f = 0; f < n; f++) {
		if (m->copy) {
			l = *p[0];
			r = *p[1];
		} else {
			l = r = 0;
			for (c = 0; c < m->n; c++) {
				l += (int64_t)m->l[c] * *p[c];
				r += (int64_t)m->r[c] * *p[c];
			}
			l >>= Q;
			r >>= Q;
		}
		for (c = 0; c < m->n; c++)
			p[c] += stride[c];
		*out++ = (int32_t)l;
		*out++ = (int32_t)r;
	}
}

/* fixed-arity entry points, one pair (16/24-bit) per layout */
#define A1(T) const T *a0, int s0
#define A2(T) A1(T), const T *a1, int s1
#define A3(T) A2(T), const T *a2, int s2
#define A4(T) A3(T), const T *a3, int s3
#define A5(T) A4(T), const T *a4, int s4
#define A6(T) A5(T), const T *a5, int s5
#define A7(T) A6(T), const T *a6, int s6
#define A8(T) A7(T), const T *a7, int s7
#define P1 a0
#define P2 P1, a1
#define P3 P2, a2
#define P4 P3, a3
#define P5 P4, a4
#define P6 P5, a5
#define P7 P6, a6
#define P8 P7, a7
#define S1 s0
#define S2 S1, s1
#define S3 S2, s2
#define S4 S3, s3
#define S5 S4, s4
#define S6 S5, s5
#define S7 S6, s6
#define S8 S7, s7

#define DM(name, k)							\
static void dm16_##name(int n, A##k(int16_t), int16_t *out)		\
{									\
	const int16_t *p[k] = { P##k };					\
	const int st[k] = { S##k };					\
	mix16(&mx_##name, n, p, st, out);				\
}									\
static void dm24_##name(int n, A##k(int32_t), int32_t *out)		\
{									\
	const int32_t *p[k] = { P##k };					\
	const int st[k] = { S##k };					\
	mix24(&mx_##name, n, p, st, out);				\
}

DM(mono, 1)
DM(2point1, 2)
DM(2_1, 3)
DM(surround, 3)
DM(4point0, 4)
DM(2_2, 4)
DM(quad, 4)
DM(5point0, 5)
DM(5point0_back, 5)
DM(6point0, 6)
DM(6point0_front, 6)
DM(hexagonal, 6)
DM(7point0, 7)
DM(7point0_front, 7)
DM(7point1_wide_back, 7)
DM(octagonal, 8)

#define F(x) ((aud_downmix_fn)(x))
#define TABLE(w) {							\
	F(dm##w##_mono), F(dm##w##_2point1), F(dm##w##_2_1),		\
	F(dm##w##_surround), F(dm##w##_surround),			\
	F(dm##w##_4point0), F(dm##w##_4point0),				\
	F(dm##w##_2_2), F(dm##w##_quad),				\
	F(dm##w##_5point0), F(dm##w##_5point0),				\
	F(dm##w##_5point0_back), F(dm##w##_5point0_back),		\
	F(dm##w##_6point0), F(dm##w##_6point0_front),			\
	F(dm##w##_hexagonal), F(dm##w##_6point0),			\
	F(dm##w##_hexagonal), F(dm##w##_6point0_front),			\
	F(dm##w##_7point0), F(dm##w##_7point0_front),			\
	F(dm##w##_7point0), F(dm##w##_7point0_front),			\
	F(dm##w##_7point1_wide_back), F(dm##w##_octagonal) }

static const aud_downmix_fn tab16[AUD_DOWNMIX_LAYOUTS] = TABLE(16);
static const aud_downmix_fn tab24[AUD_DOWNMIX_LAYOUTS] = TABLE(24);

const aud_downmix_fn *get_audio_downmix_op_16bit(void)
{
	return tab16;
}

const aud_downmix_fn *get_audio_downmix_op_24bit(void)
{
	return tab24;
}
