// SPDX-License-Identifier: GPL-2.0-only
/* Frame stores: ITU-T H.264 8.2.4/8.2.5 for frames and the spec 9 output
 * rule, with display references holding buffers. */
#include <string.h>
#include "h264dec.h"
#include "harness/test.h"

static unsigned int outs[64], nout;

static void out(void *arg, unsigned int idx)
{
	CHECK(arg == &nout);
	if (nout < 64)
		outs[nout++] = idx;
}

static void setup(struct h264_dpb *p, unsigned int count, unsigned int size,
		  unsigned int refs)
{
	struct h264_frame_mem mem[H264_MAX_FB];

	for (unsigned int i = 0; i < count; i++) {
		mem[i].y = 0x01000000u + i * 0x200000u;
		mem[i].c = mem[i].y + 0xe6000u;
	}
	CHECK_EQ(h264_dpb_setup(p, mem, count, size, refs, 16), 0);
	nout = 0;
}

/* decode one frame: type, frame_num, POC, reference flag */
static int pic(struct h264_dpb *p, struct h264_slice *s, uint32_t type,
	       uint32_t frame_num, int32_t poc, uint32_t ref, int idr)
{
	int idx;

	memset(s, 0, sizeof(*s));
	s->slice_type = type;
	s->frame_num = frame_num;
	s->nal_ref_idc = ref;
	s->idr = (uint32_t)idr;
	s->nal_unit_type = idr ? 5 : 1;
	idx = h264_dpb_begin(p, s, poc, poc);
	CHECK(idx >= 0);
	return idx;
}

static void finish(struct h264_dpb *p, const struct h264_slice *s)
{
	CHECK(h264_dpb_finish(p, s, 0, out, &nout) >= 0);
}

void test_h264_dpb(void)
{
	static struct h264_dpb p;
	struct h264_frame_mem bad = {0x01000100u, 0x01000000u};
	struct h264_slot_info si[H264_MAX_FB];
	struct h264_slice s;
	uint8_t l0[33];
	unsigned int n;
	int a, b, c, d, e;

	CHECK(h264_dpb_setup(&p, &bad, 1, 1, 1, 16) < 0);	/* 512-byte rule */

	/* sliding window with two references, P list in descending PicNum */
	setup(&p, 6, 2, 2);
	a = pic(&p, &s, H264_I, 0, 0, 1, 1);
	finish(&p, &s);
	b = pic(&p, &s, H264_P, 1, 2, 1, 0);
	s.num_ref_idx_l0_active_minus1 = 0;
	CHECK_EQ(h264_dpb_list0(&p, &s, l0, &n), 0);
	CHECK_EQ(n, 1);
	CHECK_EQ(l0[0], a);
	finish(&p, &s);
	c = pic(&p, &s, H264_P, 2, 4, 1, 0);
	s.num_ref_idx_l0_active_minus1 = 2;	/* longer than the list: repeat */
	CHECK_EQ(h264_dpb_list0(&p, &s, l0, &n), 0);
	CHECK_EQ(n, 3);
	CHECK_EQ(l0[0], b);
	CHECK_EQ(l0[1], a);
	CHECK_EQ(l0[2], a);
	h264_dpb_slots(&p, si);
	CHECK_EQ(si[c].in_use, 1);
	CHECK_EQ(si[c].ref_info, 0);		/* current, reference */
	CHECK_EQ(si[c].slot, (uint32_t)c);
	finish(&p, &s);
	/* window full: the oldest short-term frame (a) is no reference now */
	CHECK_EQ(p.f[a].ref, H264_REF_NONE);
	CHECK_EQ(p.f[b].ref, H264_REF_SHORT);
	CHECK_EQ(h264_dpb_ref_info(&p, (unsigned)a), 0x22);
	/* modification: abs_diff 0 picks PicNum 1 (b), then idc 0 again: a? no,
	 * a is unused; choose c = PicNum 2 via idc 1 */
	d = pic(&p, &s, H264_P, 3, 6, 1, 0);
	s.num_ref_idx_l0_active_minus1 = 1;
	s.rplm_flag[0] = 1;
	s.n_rplm[0] = 2;
	s.rplm[0][0] = (struct h264_rplm){0, 1};	/* 3 - 2 = PicNum 1 */
	s.rplm[0][1] = (struct h264_rplm){1, 0};	/* 1 + 1 = PicNum 2 */
	CHECK_EQ(h264_dpb_list0(&p, &s, l0, &n), 0);
	CHECK_EQ(n, 2);
	CHECK_EQ(l0[0], b);
	CHECK_EQ(l0[1], c);
	s.rplm[0][1] = (struct h264_rplm){0, 5};	/* PicNum -5: absent */
	CHECK(h264_dpb_list0(&p, &s, l0, &n) < 0);
	s.rplm_flag[0] = 0;
	/* MMCO 1 drops b, MMCO 6 makes the current frame long-term 0 */
	s.adaptive_ref_pic_marking_mode_flag = 1;
	s.n_mmco = 2;
	s.mmco[0] = (struct h264_mmco){.op = 1, .difference_of_pic_nums_minus1 = 1};
	s.mmco[1] = (struct h264_mmco){.op = 6, .long_term_frame_idx = 0};
	finish(&p, &s);
	CHECK_EQ(p.f[b].ref, H264_REF_NONE);
	CHECK_EQ(p.f[c].ref, H264_REF_SHORT);
	CHECK_EQ(p.f[d].ref, H264_REF_LONG);
	CHECK_EQ(h264_dpb_ref_info(&p, (unsigned)d), 0x11);
	/* long-term after short-term in list0 */
	e = pic(&p, &s, H264_P, 4, 8, 0, 0);
	s.num_ref_idx_l0_active_minus1 = 1;
	CHECK_EQ(h264_dpb_list0(&p, &s, l0, &n), 0);
	CHECK_EQ(l0[0], c);
	CHECK_EQ(l0[1], d);
	h264_dpb_slots(&p, si);
	CHECK_EQ(si[e].ref_info, 0x22);		/* current, non-reference */
	finish(&p, &s);
	/* output so far follows the POC sequence 0, 2, 4, 6, 8 */
	CHECK_EQ(nout, 5);
	CHECK_EQ(outs[0], a);
	CHECK_EQ(outs[4], e);

	/* frames on screen are not reused even when free in the DPB */
	setup(&p, 2, 1, 1);
	a = pic(&p, &s, H264_I, 0, 0, 1, 1);
	finish(&p, &s);
	b = pic(&p, &s, H264_P, 1, 2, 1, 0);
	finish(&p, &s);
	CHECK_EQ(nout, 2);
	memset(&s, 0, sizeof(s));
	s.slice_type = H264_P;
	s.frame_num = 2;
	s.nal_ref_idc = 1;
	CHECK(h264_dpb_begin(&p, &s, 4, 4) < 0);	/* both held by display */
	CHECK_EQ(h264_dpb_retire(&p, (unsigned)a), 0);
	CHECK(h264_dpb_retire(&p, (unsigned)a) < 0);
	CHECK_EQ(h264_dpb_begin(&p, &s, 4, 4), a);
	CHECK_EQ(h264_dpb_abort(&p), 0);

	/* reordered POCs (I0 P8 b4 b2 b6) with DPB size 2: the bump rule
	 * outputs the smallest POC, then the expected sequence */
	setup(&p, 8, 2, 2);
	pic(&p, &s, H264_I, 0, 0, 1, 1);
	finish(&p, &s);
	CHECK_EQ(nout, 1);
	pic(&p, &s, H264_P, 1, 8, 1, 0);
	finish(&p, &s);
	CHECK_EQ(nout, 1);			/* 8 is not the expected 2 */
	c = pic(&p, &s, H264_P, 2, 4, 0, 0);
	finish(&p, &s);
	/* 3 frames > 2: smallest pending (4) goes out */
	CHECK_EQ(nout, 2);
	CHECK_EQ(outs[1], c);
	d = pic(&p, &s, H264_P, 2, 2, 0, 0);
	finish(&p, &s);
	CHECK_EQ(nout, 3);
	CHECK_EQ(outs[2], d);
	CHECK_EQ(h264_dpb_flush(&p, out, &nout), 1);	/* POC 8 remains */
	CHECK_EQ(nout, 4);

	/* an IDR restarts the expected sequence at its own POC */
	setup(&p, 4, 1, 1);
	pic(&p, &s, H264_I, 0, 0, 1, 1);
	finish(&p, &s);
	pic(&p, &s, H264_P, 1, 2, 1, 0);
	finish(&p, &s);
	pic(&p, &s, H264_I, 0, 0, 1, 1);
	finish(&p, &s);
	CHECK_EQ(nout, 3);
}
