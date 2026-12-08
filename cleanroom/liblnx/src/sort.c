// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md (section 9: "Linux 5.x
 * bottom-up heapsort")
 *
 * The algorithm is the one of Linux lib/sort.c as of 5.x (GPL-2.0,
 * "A fast, small, non-recursive O(n log n) sort for the Linux kernel",
 * bottom-up heapsort by George Spelvin, 2019), reproduced here so that
 * the order of equal elements matches the original.  Element swapping:
 * the caller's swap function, else 32-bit word moves when base and size
 * are 4-aligned (an 8-aligned pair is moved as two words), else bytes.
 */
#include <stdint.h>
#include "lnx_compat.h"

static int aligned(const void *base, size_t size, unsigned int a)
{
	return (((uintptr_t)base | size) & (a - 1)) == 0;
}

static void swap_words(void *a, void *b, size_t n)
{
	uint32_t *p = a, *q = b, t;

	for (n /= 4; n; n--) {
		t = *p;
		*p++ = *q;
		*q++ = t;
	}
}

static void swap_bytes(void *a, void *b, size_t n)
{
	unsigned char *p = a, *q = b, t;

	while (n--) {
		t = *p;
		*p++ = *q;
		*q++ = t;
	}
}

struct sort_ops {
	cmp_func_t cmp;
	cmp_r_func_t cmp_r;
	const void *priv;
	swap_func_t swap;
	int words;
};

static int do_cmp(const struct sort_ops *o, const void *a, const void *b)
{
	return o->cmp_r ? o->cmp_r(a, b, o->priv) : o->cmp(a, b);
}

static void do_swap(const struct sort_ops *o, void *a, void *b, size_t size)
{
	if (o->swap)
		o->swap(a, b, (int)size);
	else if (o->words)
		swap_words(a, b, size);
	else
		swap_bytes(a, b, size);
}

/* parent of byte offset i in a heap of elements of 'size' bytes */
static size_t parent(size_t i, size_t lsbit, size_t size)
{
	i -= size;
	i -= size & -(i & lsbit);
	return i / 2;
}

static void heapsort_bu(char *base, size_t num, size_t size,
			struct sort_ops *o)
{
	size_t n = num * size, a = (num / 2) * size;
	const size_t lsbit = size & -size;
	size_t b, c, d;

	if (!a)		/* num < 2 || size == 0 */
		return;
	o->words = aligned(base, size, 4);

	for (;;) {
		if (a)			/* building the heap */
			a -= size;
		else if (n -= size)	/* sorting: root to the end */
			do_swap(o, base, base + n, size);
		else
			break;

		/* sift down: find the leaf path, one compare per level */
		for (b = a; c = 2 * b + size, (d = c + size) < n;)
			b = do_cmp(o, base + c, base + d) >= 0 ? c : d;
		if (d == n)		/* last leaf without a sibling */
			b = c;
		/* back up to where "a" belongs, then rotate it in */
		while (b != a && do_cmp(o, base + a, base + b) >= 0)
			b = parent(b, lsbit, size);
		c = b;
		while (b != a) {
			b = parent(b, lsbit, size);
			do_swap(o, base + b, base + c, size);
		}
	}
}

void sort_r(void *base, size_t num, size_t size, cmp_r_func_t cmp_func,
	    swap_func_t swap_func, const void *priv)
{
	struct sort_ops o = {
		.cmp_r = cmp_func, .priv = priv, .swap = swap_func,
	};

	heapsort_bu(base, num, size, &o);
}

void sort(void *base, size_t num, size_t size, cmp_func_t cmp_func,
	  swap_func_t swap_func)
{
	struct sort_ops o = { .cmp = cmp_func, .swap = swap_func };

	heapsort_bu(base, num, size, &o);
}
