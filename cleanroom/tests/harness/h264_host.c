// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room test harness (host only): the decoder instance's OS services
 * (libviddrv_h264dec/include/h264_os.h) over a modeled physical memory,
 * non-blocking semaphores and a manual clock, plus a VE register model on
 * the regfile hook.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "h264_host.h"
#include "regfile.h"
#include "h264_os.h"

struct h264_host h264_host;
static uint8_t *dram;

void h264_host_reset(void)
{
	if (!dram)
		dram = calloc(1, H264_HOST_DRAM_SIZE);
	for (unsigned int i = 0; i < h264_host.nsem; i++)
		free(h264_host.sems[i]);
	memset(&h264_host, 0, sizeof(h264_host));
	memset(dram, 0, H264_HOST_DRAM_SIZE);
}

void *h264_host_ptr(uint32_t phys)
{
	if (phys < H264_HOST_DRAM_PHYS ||
	    phys - H264_HOST_DRAM_PHYS >= H264_HOST_DRAM_SIZE)
		return NULL;
	return dram + (phys - H264_HOST_DRAM_PHYS);
}

void h264_os_irq_disable(void)
{
	h264_host.irq_depth++;
}

void h264_os_irq_enable(void)
{
	h264_host.irq_depth--;
}

void *h264_os_alloc(size_t size, size_t align)
{
	struct h264_host_alloc *a;
	size_t at;

	if (h264_host.fail_alloc && h264_host.nalloc + 1 == h264_host.fail_alloc)
		return NULL;
	if (h264_host.nalloc >= H264_HOST_ALLOCS || !align || (align & (align - 1)))
		return NULL;
	at = (h264_host.brk + align - 1) & ~(align - 1);
	if (at + size > H264_HOST_DRAM_SIZE)
		return NULL;
	h264_host.brk = at + size;
	a = &h264_host.alloc[h264_host.nalloc++];
	a->phys = H264_HOST_DRAM_PHYS + (uint32_t)at;
	a->size = (uint32_t)size;
	a->align = (uint32_t)align;
	a->live = 1;
	return dram + at;
}

void h264_os_free(void *p)
{
	unsigned int i, live = 0;

	if (!p)
		return;
	for (i = 0; i < h264_host.nalloc; i++) {
		struct h264_host_alloc *a = &h264_host.alloc[i];
		if (a->live && h264_host_ptr(a->phys) == p) {
			a->live = 0;
			h264_host.frees++;
		}
		live += a->live;
	}
	if (!live)			/* everything returned: start over */
		h264_host.brk = 0;
}

unsigned int h264_host_live(void)
{
	unsigned int i, n = 0;

	for (i = 0; i < h264_host.nalloc; i++)
		n += h264_host.alloc[i].live;
	return n;
}

uint32_t h264_os_phys(const void *p)
{
	const uint8_t *b = p;

	if (b < dram || b >= dram + H264_HOST_DRAM_SIZE) {
		printf("h264 host: address outside modeled DRAM\n");
		abort();
	}
	return H264_HOST_DRAM_PHYS + (uint32_t)(b - dram);
}

void *h264_os_uncached(void *p)
{
	return p;
}

void h264_os_flush(const void *p, uint32_t n)
{
	h264_host.flushes++;
}

void h264_os_invalidate(const void *p, uint32_t n)
{
	h264_host.invalidates++;
}

void *h264_os_sem_create(void)
{
	if (h264_host.nsem >= H264_HOST_SEMS)
		return NULL;
	return h264_host.sems[h264_host.nsem++] = calloc(1, sizeof(int));
}

void h264_os_sem_delete(void *sem)
{
	unsigned int i;

	for (i = 0; i < h264_host.nsem; i++)
		if (h264_host.sems[i] == sem) {
			free(sem);
			h264_host.sems[i] = h264_host.sems[--h264_host.nsem];
			return;
		}
}

void h264_os_sem_give(void *sem)
{
	*(int *)sem = 1;
	h264_host.gives++;
}

int h264_os_sem_take(void *sem, uint32_t ms)
{
	if (*(int *)sem) {
		*(int *)sem = 0;
		return 0;
	}
	h264_host.timeouts++;
	return -1;
}

int h264_os_task_create(void (*fn)(void *), void *arg, const char *name,
			unsigned int prio, unsigned int stack, void **task)
{
	h264_host.tasks++;
	*task = arg;
	return 0;
}

int h264_os_irq_install(unsigned int irq, void (*isr)(h264_irqarg_t), h264_irqarg_t arg)
{
	h264_host.irq = irq;
	h264_host.isr = isr;
	h264_host.isr_arg = arg;
	return 0;
}

void h264_os_irq_remove(unsigned int irq, void (*isr)(h264_irqarg_t))
{
	if (h264_host.isr == isr)
		h264_host.isr = NULL;
}

void h264_os_sleep(uint32_t ms)
{
	h264_host.ms += ms;
}

uint32_t h264_os_ticks(void)
{
	return h264_host.ms;
}

/* ---- VE model ---- */

#define VE_INT		0xb88020ccu
#define VE_START	0xb88020c8u
#define VE_STATE	0xb8802288u

static void ve_hook(int write, unsigned int width, uintptr_t a, uint32_t v)
{
	if (!write)
		return;
	if (a == VE_START && (v & 1))
		h264_host.ve_starts++;
	else if (a == VE_INT)		/* write 1 to acknowledge */
		rf_poke32(VE_INT, h264_host.ve_int & ~v);
	else if (a == VE_STATE)		/* status bits 0-2 clear on 1 */
		rf_poke32(VE_STATE, h264_host.ve_state & ~(v & 7u));
	if (a == VE_INT)
		h264_host.ve_int = rf_peek32(VE_INT);
	if (a == VE_STATE)
		h264_host.ve_state = rf_peek32(VE_STATE);
}

void h264_host_ve_attach(void)
{
	rf_hook = ve_hook;
}

void h264_host_ve_finish(uint32_t state, uint32_t mbs)
{
	h264_host.ve_int = 1;
	h264_host.ve_state = state;
	rf_poke32(VE_INT, 1);
	rf_poke32(VE_STATE, state);
	rf_poke32(0xb880228cu, mbs);
	/* MBA of the last macroblock, as the vector model (x 79, row 44) */
	rf_poke32(0xb8802290u, h264_host.ve_mba ? h264_host.ve_mba : 0x004f002cu);
}
