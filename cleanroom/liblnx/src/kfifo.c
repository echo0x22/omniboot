// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md
 * (spec pending when written; behaviour follows the public Linux kfifo API
 *  as declared in the SDK's third_party/linux/include/linux/kfifo.h and
 *  documented in mainline Linux include/linux/kfifo.h -- see SOURCES.md)
 *
 * Byte/element FIFO with free-running in/out indices.  The buffer size is
 * a power of two (in elements) so "index & mask" is the ring position and
 * "in - out" is the fill level even across 32-bit wrap.
 */
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "lnx_compat.h"

static unsigned int fifo_unused(const struct __kfifo *f)
{
	return (f->mask + 1) - (f->in - f->out);
}

static unsigned int pow2_floor(unsigned int v)
{
	unsigned int r = 1;

	if (!v)
		return 0;
	while (r <= v / 2)
		r <<= 1;
	return r;
}

static unsigned int pow2_ceil(unsigned int v)
{
	unsigned int r = 1;

	while (r < v && r)
		r <<= 1;
	return r;
}

/* Copy len elements into the ring starting at element position pos. */
static void ring_put(struct __kfifo *f, const void *src, unsigned int len,
		     unsigned int pos)
{
	unsigned int cap = f->mask + 1;
	unsigned int es = f->esize;
	unsigned int first;

	pos &= f->mask;
	if (es != 1) {
		pos *= es;
		cap *= es;
		len *= es;
	}
	first = cap - pos;
	if (first > len)
		first = len;
	memcpy((char *)f->data + pos, src, first);
	memcpy(f->data, (const char *)src + first, len - first);
	lnx_barrier();
}

static void ring_get(const struct __kfifo *f, void *dst, unsigned int len,
		     unsigned int pos)
{
	unsigned int cap = f->mask + 1;
	unsigned int es = f->esize;
	unsigned int first;

	pos &= f->mask;
	if (es != 1) {
		pos *= es;
		cap *= es;
		len *= es;
	}
	first = cap - pos;
	if (first > len)
		first = len;
	memcpy(dst, (const char *)f->data + pos, first);
	memcpy((char *)dst + first, f->data, len - first);
	lnx_barrier();
}

int __kfifo_init(struct __kfifo *fifo, void *buffer, unsigned int size,
		 size_t esize)
{
	if (esize)
		size /= esize;
	size = pow2_floor(size);

	fifo->in = 0;
	fifo->out = 0;
	fifo->esize = esize;
	fifo->data = buffer;
	if (size < 2) {
		fifo->mask = 0;
		return -EINVAL;
	}
	fifo->mask = size - 1;
	return 0;
}

int __kfifo_alloc(struct __kfifo *fifo, unsigned int size, size_t esize,
		  gfp_t gfp_mask)
{
	(void)gfp_mask;
	size = pow2_ceil(size);

	fifo->in = 0;
	fifo->out = 0;
	fifo->esize = esize;
	if (size < 2) {
		fifo->data = NULL;
		fifo->mask = 0;
		return -EINVAL;
	}
	fifo->data = calloc(esize ? esize : 1, size);
	if (!fifo->data) {
		fifo->mask = 0;
		return -ENOMEM;
	}
	fifo->mask = size - 1;
	return 0;
}

void __kfifo_free(struct __kfifo *fifo)
{
	free(fifo->data);
	fifo->in = 0;
	fifo->out = 0;
	fifo->esize = 0;
	fifo->data = NULL;
	fifo->mask = 0;
}

unsigned int __kfifo_in(struct __kfifo *fifo, const void *buf,
			unsigned int len)
{
	unsigned int room = fifo_unused(fifo);

	if (len > room)
		len = room;
	ring_put(fifo, buf, len, fifo->in);
	fifo->in += len;
	return len;
}

unsigned int __kfifo_out_peek(struct __kfifo *fifo, void *buf,
			      unsigned int len)
{
	unsigned int used = fifo->in - fifo->out;

	if (len > used)
		len = used;
	ring_get(fifo, buf, len, fifo->out);
	return len;
}

unsigned int __kfifo_out(struct __kfifo *fifo, void *buf, unsigned int len)
{
	len = __kfifo_out_peek(fifo, buf, len);
	fifo->out += len;
	return len;
}

/*
 * Record mode: every record is preceded by a 1- or 2-byte little length
 * header (recsize).  Records are byte oriented.
 */
static unsigned int rec_hdr_get(const struct __kfifo *f, size_t recsize)
{
	const unsigned char *d = f->data;
	unsigned int n = d[f->out & f->mask];

	if (recsize > 1)
		n |= (unsigned int)d[(f->out + 1) & f->mask] << 8;
	return n;
}

static void rec_hdr_put(struct __kfifo *f, unsigned int n, size_t recsize)
{
	unsigned char *d = f->data;

	d[f->in & f->mask] = (unsigned char)n;
	if (recsize > 1)
		d[(f->in + 1) & f->mask] = (unsigned char)(n >> 8);
}

unsigned int __kfifo_max_r(unsigned int len, size_t recsize)
{
	unsigned int max = (1u << (recsize * 8)) - 1;

	return len > max ? max : len;
}

unsigned int __kfifo_len_r(struct __kfifo *fifo, size_t recsize)
{
	if (fifo->in == fifo->out)
		return 0;
	return rec_hdr_get(fifo, recsize);
}

unsigned int __kfifo_in_r(struct __kfifo *fifo, const void *buf,
			  unsigned int len, size_t recsize)
{
	len = __kfifo_max_r(len, recsize);
	if (len + recsize > fifo_unused(fifo))
		return 0;
	rec_hdr_put(fifo, len, recsize);
	ring_put(fifo, buf, len, fifo->in + recsize);
	fifo->in += len + recsize;
	return len;
}

unsigned int __kfifo_out_peek_r(struct __kfifo *fifo, void *buf,
				unsigned int len, size_t recsize)
{
	unsigned int n;

	if (fifo->in == fifo->out)
		return 0;
	n = rec_hdr_get(fifo, recsize);
	if (len > n)
		len = n;
	ring_get(fifo, buf, len, fifo->out + recsize);
	return len;
}

unsigned int __kfifo_out_r(struct __kfifo *fifo, void *buf,
			   unsigned int len, size_t recsize)
{
	unsigned int n;

	if (fifo->in == fifo->out)
		return 0;
	n = rec_hdr_get(fifo, recsize);
	if (len > n)
		len = n;
	ring_get(fifo, buf, len, fifo->out + recsize);
	fifo->out += n + recsize;
	return len;
}

void __kfifo_skip_r(struct __kfifo *fifo, size_t recsize)
{
	unsigned int n = rec_hdr_get(fifo, recsize);

	fifo->out += n + recsize;
}
