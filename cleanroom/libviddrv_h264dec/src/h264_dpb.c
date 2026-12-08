// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv_h264dec.md (section 9)
 * and ITU-T H.264 (8.2.4 reference lists, 8.2.5 reference marking)
 *
 * Frame stores of the hardware decoder: buffer choice, hardware slots,
 * reference marking for progressive frames, list0 construction with
 * modification, and the original's output rule (not C.4.5.3). A frame
 * handed to the display stays allocated until the display retires it.
 */
#include <string.h>
#include "h264dec.h"

enum { FS_FREE, FS_DECODING, FS_STORED };

int h264_dpb_setup(struct h264_dpb *p, const struct h264_frame_mem *mem,
		   unsigned int count, unsigned int dpb_size,
		   unsigned int max_refs, uint32_t max_frame_num)
{
	unsigned int i;

	if (!p || !mem || !count || count > H264_MAX_FB || !dpb_size ||
	    dpb_size > 16 || !max_frame_num)
		return -1;
	for (i = 0; i < count; i++)
		if ((mem[i].y | mem[i].c) & 511)
			return -1;
	memset(p, 0, sizeof(*p));
	for (i = 0; i < count; i++) {
		p->f[i].y = mem[i].y;
		p->f[i].c = mem[i].c;
		p->f[i].slot = i;
	}
	p->count = count;
	p->size = dpb_size;
	p->max_refs = max_refs ? max_refs : 1;
	p->max_frame_num = max_frame_num;
	p->cur = -1;
	return 0;
}

static int stored(const struct h264_frame *f)
{
	return f->state == FS_STORED;
}

static unsigned int stored_count(const struct h264_dpb *p)
{
	unsigned int i, n = 0;

	for (i = 0; i < p->count; i++)
		n += stored(&p->f[i]);
	return n;
}

/* 8.2.4.1 for frames: PicNum = FrameNumWrap of short-term references */
static int32_t pic_num(const struct h264_dpb *p, const struct h264_frame *f,
		       uint32_t cur_frame_num)
{
	return f->frame_num > cur_frame_num ?
		(int32_t)f->frame_num - (int32_t)p->max_frame_num :
		(int32_t)f->frame_num;
}

static void unmark_all(struct h264_dpb *p)
{
	unsigned int i;

	for (i = 0; i < p->count; i++)
		if (stored(&p->f[i]))
			p->f[i].ref = H264_REF_NONE;
}

/* "Before every new picture all output, unreferenced frames are freed." */
static void free_unused(struct h264_dpb *p)
{
	unsigned int i;

	for (i = 0; i < p->count; i++) {
		struct h264_frame *f = &p->f[i];

		if (stored(f) && f->ref == H264_REF_NONE && !f->output_pending)
			f->state = FS_FREE;
	}
}

static int slot_taken(const struct h264_dpb *p, uint32_t slot)
{
	unsigned int i;

	for (i = 0; i < p->count; i++)
		if (p->f[i].state != FS_FREE && p->f[i].slot == slot)
			return 1;
	return 0;
}

int h264_dpb_free_buffer(struct h264_dpb *p)
{
	unsigned int i;

	if (!p || p->cur >= 0)
		return -1;
	free_unused(p);
	for (i = 0; i < p->count; i++)
		if (p->f[i].state == FS_FREE && !p->f[i].display)
			return (int)i;
	return -1;
}

int h264_dpb_begin(struct h264_dpb *p, const struct h264_slice *s,
		   int32_t top, int32_t bottom)
{
	unsigned int i;

	if (!p || !s || p->cur >= 0)
		return -1;
	free_unused(p);
	for (i = 0; i < p->count; i++) {
		struct h264_frame *f = &p->f[i];

		if (f->state != FS_FREE || f->display)
			continue;
		/* With 19 buffers the hardware has slots 0..17 for them
		 * (spec 9); otherwise slot = buffer index. */
		if (p->count == H264_MAX_FB) {
			uint32_t slot;

			for (slot = 0; slot < 18 && slot_taken(p, slot); slot++)
				;
			if (slot == 18)
				return -1;
			f->slot = slot;
		}
		f->state = FS_DECODING;
		f->ref = H264_REF_NONE;
		f->output_pending = 0;
		f->error = 0;
		f->frame_num = s->frame_num;
		f->top_poc = top;
		f->bottom_poc = bottom;
		f->poc = top < bottom ? top : bottom;
		f->nal_ref = s->nal_ref_idc != 0;
		f->pts = 0;
		p->cur = (int)i;
		if (s->idr) {
			/* an IDR starts a new output sequence at its own POC */
			p->expect_poc = f->poc;
			p->expect_valid = 1;
			p->poc_odd = 0;
		}
		return (int)i;
	}
	return -1;	/* every buffer is referenced, waiting or on screen */
}

/* 8.2.4.2.1 and 8.2.4.3, frames only */
int h264_dpb_list0(const struct h264_dpb *p, const struct h264_slice *s,
		   uint8_t *list0, unsigned int *n)
{
	uint8_t init[H264_MAX_FB + 1], list[33 + 1];
	int32_t cur_num, pred, max = (int32_t)p->max_frame_num;
	unsigned int i, j, k, ni = 0, active, ref_idx = 0;

	if (!p || !s || !list0 || !n || p->cur < 0)
		return -1;
	if (s->slice_type == H264_I || s->slice_type == H264_SI) {
		*n = 0;
		return 0;
	}
	if (s->slice_type != H264_P && s->slice_type != H264_SP)
		return -1;
	active = s->num_ref_idx_l0_active_minus1 + 1;
	cur_num = (int32_t)s->frame_num;
	/* short-term descending PicNum, then long-term ascending */
	for (i = 0; i < p->count; i++) {
		const struct h264_frame *f = &p->f[i];

		if (!stored(f) || f->ref != H264_REF_SHORT)
			continue;
		for (j = ni; j > 0; j--) {
			const struct h264_frame *g = &p->f[init[j - 1]];
			if (pic_num(p, g, s->frame_num) >= pic_num(p, f, s->frame_num))
				break;
			init[j] = init[j - 1];
		}
		init[j] = (uint8_t)i;
		ni++;
	}
	k = ni;
	for (i = 0; i < p->count; i++) {
		const struct h264_frame *f = &p->f[i];

		if (!stored(f) || f->ref != H264_REF_LONG)
			continue;
		for (j = ni; j > k; j--) {
			if (p->f[init[j - 1]].long_term_frame_idx <= f->long_term_frame_idx)
				break;
			init[j] = init[j - 1];
		}
		init[j] = (uint8_t)i;
		ni++;
	}
	if (!ni)
		return -1;	/* P slice without any reference frame */
	for (i = 0; i < active; i++)
		list[i] = init[i < ni ? i : ni - 1];
	list[active] = list[active - 1];

	pred = cur_num;
	for (k = 0; s->rplm_flag[0] && k < s->n_rplm[0]; k++) {
		const struct h264_rplm *m = &s->rplm[0][k];
		int found = -1, is_long = m->idc == 2;
		int32_t num = 0;

		if (m->idc > 2 || ref_idx >= active)
			return -1;
		if (!is_long) {
			int32_t d = (int32_t)m->value + 1;

			if (m->idc == 0) {
				pred -= d;
				if (pred < 0)
					pred += max;
			} else {
				pred += d;
				if (pred >= max)
					pred -= max;
			}
			num = pred > cur_num ? pred - max : pred;
		}
		for (i = 0; i < p->count && found < 0; i++) {
			const struct h264_frame *f = &p->f[i];

			if (!stored(f))
				continue;
			if (is_long ? f->ref == H264_REF_LONG &&
				      f->long_term_frame_idx == m->value :
				      f->ref == H264_REF_SHORT &&
				      pic_num(p, f, s->frame_num) == num)
				found = (int)i;
		}
		if (found < 0)
			return -1;
		for (i = active; i > ref_idx; i--)
			list[i] = list[i - 1];
		list[ref_idx++] = (uint8_t)found;
		for (i = j = ref_idx; i <= active; i++) {
			const struct h264_frame *f = &p->f[list[i]];
			int same = is_long ? f->ref == H264_REF_LONG &&
					     f->long_term_frame_idx == m->value :
					     f->ref == H264_REF_SHORT &&
					     pic_num(p, f, s->frame_num) == num;
			if (!same)
				list[j++] = list[i];
		}
	}
	memcpy(list0, list, active);
	*n = active;
	return 0;
}

uint32_t h264_dpb_ref_info(const struct h264_dpb *p, unsigned int idx)
{
	const struct h264_frame *f = &p->f[idx];
	uint32_t t;

	if ((int)idx == p->cur)
		t = f->nal_ref ? 0 : 2;
	else
		t = f->ref == H264_REF_SHORT ? 0 : f->ref == H264_REF_LONG ? 1 : 2;
	return t | t << 4;	/* frame structure 0: progressive frame */
}

void h264_dpb_slots(const struct h264_dpb *p, struct h264_slot_info *si)
{
	unsigned int i;

	for (i = 0; i < p->count; i++) {
		const struct h264_frame *f = &p->f[i];

		si[i].in_use = f->state != FS_FREE;
		si[i].slot = f->slot;
		si[i].y = f->y;
		si[i].c = f->c;
		si[i].top_poc = f->top_poc;
		si[i].bottom_poc = f->bottom_poc;
		si[i].ref_info = h264_dpb_ref_info(p, i);
	}
}

static struct h264_frame *short_by_num(struct h264_dpb *p, int32_t num,
				       uint32_t cur_frame_num)
{
	unsigned int i;

	for (i = 0; i < p->count; i++) {
		struct h264_frame *f = &p->f[i];
		if (stored(f) && f->ref == H264_REF_SHORT &&
		    pic_num(p, f, cur_frame_num) == num)
			return f;
	}
	return NULL;
}

static void drop_long_idx(struct h264_dpb *p, uint32_t idx,
			  const struct h264_frame *keep)
{
	unsigned int i;

	for (i = 0; i < p->count; i++) {
		struct h264_frame *f = &p->f[i];
		if (f != keep && stored(f) && f->ref == H264_REF_LONG &&
		    f->long_term_frame_idx == idx)
			f->ref = H264_REF_NONE;
	}
}

/* 8.2.5.3 */
static void sliding_window(struct h264_dpb *p, uint32_t cur_frame_num)
{
	struct h264_frame *oldest = NULL;
	unsigned int i, refs = 0;

	for (i = 0; i < p->count; i++) {
		struct h264_frame *f = &p->f[i];

		if (!stored(f) || f->ref == H264_REF_NONE)
			continue;
		refs++;
		if (f->ref == H264_REF_SHORT &&
		    (!oldest || pic_num(p, f, cur_frame_num) <
				pic_num(p, oldest, cur_frame_num)))
			oldest = f;
	}
	if (refs >= p->max_refs && oldest)
		oldest->ref = H264_REF_NONE;
}

/* 8.2.5.4; returns 1 when the current picture became long-term (op 6) */
static int mmco(struct h264_dpb *p, struct h264_frame *cur,
		const struct h264_slice *s)
{
	int32_t cur_num = (int32_t)s->frame_num;
	unsigned int k, i;
	int cur_long = 0;

	for (k = 0; k < s->n_mmco; k++) {
		const struct h264_mmco *m = &s->mmco[k];
		struct h264_frame *f;

		switch (m->op) {
		case 1:
			f = short_by_num(p, cur_num -
					 (int32_t)(m->difference_of_pic_nums_minus1 + 1),
					 s->frame_num);
			if (f)
				f->ref = H264_REF_NONE;
			break;
		case 2:
			for (i = 0; i < p->count; i++)
				if (stored(&p->f[i]) && p->f[i].ref == H264_REF_LONG &&
				    p->f[i].long_term_frame_idx == m->long_term_pic_num)
					p->f[i].ref = H264_REF_NONE;
			break;
		case 3:
			f = short_by_num(p, cur_num -
					 (int32_t)(m->difference_of_pic_nums_minus1 + 1),
					 s->frame_num);
			drop_long_idx(p, m->long_term_frame_idx, f);
			if (f) {
				f->ref = H264_REF_LONG;
				f->long_term_frame_idx = m->long_term_frame_idx;
			}
			break;
		case 4:
			p->max_long_idx_plus1 = m->max_long_term_frame_idx_plus1;
			for (i = 0; i < p->count; i++)
				if (stored(&p->f[i]) && p->f[i].ref == H264_REF_LONG &&
				    p->f[i].long_term_frame_idx + 1 > p->max_long_idx_plus1)
					p->f[i].ref = H264_REF_NONE;
			break;
		case 5:
			unmark_all(p);
			p->max_long_idx_plus1 = 0;
			/* 8.2.1: the picture's POC becomes relative to itself */
			cur->top_poc -= cur->poc;
			cur->bottom_poc -= cur->poc;
			cur->poc = 0;
			cur->frame_num = 0;
			break;
		case 6:
			drop_long_idx(p, m->long_term_frame_idx, cur);
			cur->long_term_frame_idx = m->long_term_frame_idx;
			cur_long = 1;
			break;
		}
	}
	return cur_long;
}

static int output_one(struct h264_dpb *p, int idx, h264_dpb_out_fn out, void *arg)
{
	struct h264_frame *f = &p->f[idx];

	f->output_pending = 0;
	p->expect_poc = f->poc + (p->poc_odd ? 1 : 2);
	p->expect_valid = 1;
	if (f->error && !p->show_errors)
		return 0;
	f->display++;
	if (out)
		out(arg, (unsigned int)idx);
	return 1;
}

static int smallest_pending(const struct h264_dpb *p)
{
	unsigned int i;
	int best = -1;

	for (i = 0; i < p->count; i++) {
		const struct h264_frame *f = &p->f[i];
		if (stored(f) && f->output_pending &&
		    (best < 0 || f->poc < p->f[best].poc))
			best = (int)i;
	}
	return best;
}

static int pending_with_poc(const struct h264_dpb *p, int32_t poc)
{
	unsigned int i;

	for (i = 0; i < p->count; i++)
		if (stored(&p->f[i]) && p->f[i].output_pending && p->f[i].poc == poc)
			return (int)i;
	return -1;
}

int h264_dpb_finish(struct h264_dpb *p, const struct h264_slice *s, int error,
		    h264_dpb_out_fn out, void *arg)
{
	struct h264_frame *cur;
	unsigned int i;
	int n = 0, idx;

	if (!p || !s || p->cur < 0)
		return -1;
	cur = &p->f[p->cur];
	cur->error = error ? 1 : 0;
	if (s->nal_ref_idc) {
		if (s->idr) {
			unmark_all(p);
			p->max_long_idx_plus1 = s->long_term_reference_flag ? 1 : 0;
			cur->ref = s->long_term_reference_flag ? H264_REF_LONG :
								 H264_REF_SHORT;
			cur->long_term_frame_idx = 0;
		} else if (s->adaptive_ref_pic_marking_mode_flag) {
			cur->ref = mmco(p, cur, s) ? H264_REF_LONG : H264_REF_SHORT;
		} else {
			sliding_window(p, s->frame_num);
			cur->ref = H264_REF_SHORT;
		}
	}
	cur->state = FS_STORED;
	cur->output_pending = 1;
	p->cur = -1;
	p->decoded++;
	if (cur->poc & 1)
		p->poc_odd = 1;

	/* spec 9: bump while the DPB holds more frames than its size */
	while (stored_count(p) > p->size) {
		idx = smallest_pending(p);
		if (idx < 0)
			break;
		n += output_one(p, idx, out, arg);
		for (i = 0; i < p->count; i++) {
			struct h264_frame *f = &p->f[i];
			if (stored(f) && f->ref == H264_REF_NONE && !f->output_pending) {
				f->state = FS_FREE;
				break;
			}
		}
	}
	/* then follow the expected POC sequence (step 1 or 2) */
	while (p->expect_valid && (idx = pending_with_poc(p, p->expect_poc)) >= 0)
		n += output_one(p, idx, out, arg);
	return n;
}

int h264_dpb_abort(struct h264_dpb *p)
{
	if (!p || p->cur < 0)
		return -1;
	p->f[p->cur].state = FS_FREE;
	p->cur = -1;
	return 0;
}

int h264_dpb_flush(struct h264_dpb *p, h264_dpb_out_fn out, void *arg)
{
	int idx, n = 0;

	if (!p)
		return -1;
	while ((idx = smallest_pending(p)) >= 0)
		n += output_one(p, idx, out, arg);
	return n;
}

int h264_dpb_retire(struct h264_dpb *p, unsigned int idx)
{
	if (!p || idx >= p->count || !p->f[idx].display)
		return -1;
	p->f[idx].display--;
	return 0;
}

void h264_dpb_reset(struct h264_dpb *p)
{
	unsigned int i;

	for (i = 0; i < p->count; i++) {
		struct h264_frame *f = &p->f[i];
		f->state = FS_FREE;
		f->ref = H264_REF_NONE;
		f->output_pending = 0;
	}
	p->cur = -1;
	p->expect_valid = 0;
	p->poc_odd = 0;
}
