// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/boot-path.md (section 7)
 *
 * Interpreter for the generated register sequences (src/vid_seq_data.c).
 * Register addresses in the tables are physical, as in the spec's vector
 * files; accesses go through KSEG1.  Every read of the original is
 * performed too. The values matter for the SYS read-modify-writes (VS_WM:
 * the bits outside the spec's keep mask come from the register) and for
 * the chip word (VS_RCHIP: the sequences are the HC16xx ones and run on
 * no other chip; the VF320 sequences have no other data-dependent branch,
 * see boot-path.md 8 for the polls).
 */
#include "vid_sdk.h"
#include "vid_seq.h"

static uint32_t rd(uint32_t phys, unsigned int width)
{
	uintptr_t a = vid_kseg1(phys);

	if (width == 1)
		return cr_rd8(a);
	if (width == 2)
		return cr_rd16(a);
	return cr_rd32(a);
}

static void wr(uint32_t phys, unsigned int width, uint32_t v)
{
	uintptr_t a = vid_kseg1(phys);

	if (width == 1)
		cr_wr8(a, (uint8_t)v);
	else if (width == 2)
		cr_wr16(a, (uint16_t)v);
	else
		cr_wr32(a, v);
}

static int last_read(const struct vid_seq_ctx *c, uint32_t phys, uint32_t *v)
{
	unsigned int i;

	for (i = 1; i <= 32 && i <= c->hist_n; i++)
		if (c->hist_addr[(c->hist_n - i) & 31] == phys) {
			*v = c->hist_val[(c->hist_n - i) & 31];
			return 1;
		}
	return 0;
}

uint32_t vid_seq_last_read(const struct vid_seq_ctx *c, uint32_t phys)
{
	uint32_t v = 0;

	(void)last_read(c, phys, &v);
	return v;
}

/* last value read from or written to a SYS word in this context: the base
 * of the next read-modify-write of that word (the original keeps the value
 * it read and writes the word more than once from it) */
static int reg_find(const struct vid_seq_ctx *c, uint32_t phys)
{
	unsigned int i;

	for (i = 0; i < c->reg_n; i++)
		if (c->reg_addr[i] == phys)
			return (int)i;
	return -1;
}

static void reg_note(struct vid_seq_ctx *c, uint32_t phys, uint32_t v)
{
	int i;

	if (phys < 0x18800000u || phys >= 0x18801000u)
		return;
	i = reg_find(c, phys);
	if (i < 0) {
		if (c->reg_n >= 16)
			return;
		i = (int)c->reg_n++;
		c->reg_addr[i] = phys;
	}
	c->reg_val[i] = v;
}

int vid_seq_run(struct vid_seq_ctx *c, const struct vid_op *ops,
		unsigned int n)
{
	const struct vid_op *o;
	unsigned int i, k, np, w;
	uint32_t last = 0, base;
	int ri;
	int r;

	for (i = 0; i < n; i++) {
		o = &ops[i];
		switch (o->op) {
		case VS_RCHIP:
			last = rd(o->addr, o->width);
			c->chip = last;
			reg_note(c, o->addr, last);
			if ((last >> 16) != VID_CHIP_HC16XX)
				return -2;
			break;
		case VS_R:
			last = rd(o->addr, o->width);
			c->hist_addr[c->hist_n & 31] = o->addr;
			c->hist_val[c->hist_n++ & 31] = last;
			if (o->width == 4)
				reg_note(c, o->addr, last);
			break;
		case VS_W:
			wr(o->addr, o->width, o->val);
			if (o->width == 4)
				reg_note(c, o->addr, o->val);
			break;
		case VS_WM:
			w = o->width ? o->width : 4;
			if (o->addr >= 0x18800000u && o->addr < 0x18801000u) {
				ri = reg_find(c, o->addr);
				if (ri < 0) {
					last = rd(o->addr, 4);	/* not in the vectors */
					reg_note(c, o->addr, last);
					ri = reg_find(c, o->addr);
				}
				base = ri < 0 ? last : c->reg_val[ri];
			} else if (!last_read(c, o->addr, &base)) {
				base = rd(o->addr, w);		/* not in the vectors */
			}
			last = (base & ~o->x) | (o->val & o->x);
			wr(o->addr, w, last);
			if (w == 4)
				reg_note(c, o->addr, last);
			break;
		case VS_WP:
			if (o->aux >= VID_SEQ_SLOTS || !c->slot[o->aux])
				return -1;
			wr(o->addr, o->width,
			   (uint32_t)(uintptr_t)c->slot[o->aux] & 0x1fffffffu);
			break;
		case VS_WB:
			np = o->x >> 24;
			for (k = 0; k < (o->x & 0xffffffu); k++)
				wr(o->addr + ((o->y >> (8 * (k % np))) & 0xff), 1,
				   vid_seq_bytes[o->val + k]);
			break;
		case VS_CALL:
			r = c->call(c, o);
			if (r)
				return r;
			break;
		default:
			return -1;
		}
	}
	return 0;
}
