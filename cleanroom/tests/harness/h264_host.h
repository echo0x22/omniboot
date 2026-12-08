/* SPDX-License-Identifier: GPL-2.0-only */
/* clean-room test harness (host only): OS services and VE model for the
 * H.264 decoder instance */
#ifndef CR_TEST_H264_HOST_H
#define CR_TEST_H264_HOST_H

#include <stdint.h>

#define H264_HOST_DRAM_PHYS	0x02000000u
#define H264_HOST_DRAM_SIZE	(64u << 20)
#define H264_HOST_ALLOCS	64
#define H264_HOST_SEMS		16

struct h264_host_alloc {
	uint32_t phys, size, align;
	int live;
};

struct h264_host {
	struct h264_host_alloc alloc[H264_HOST_ALLOCS];
	unsigned int nalloc, frees, fail_alloc;
	size_t brk;
	void *sems[H264_HOST_SEMS];
	unsigned int nsem, gives, timeouts, tasks;
	int irq_depth;
	unsigned int irq;
	void (*isr)(uintptr_t);
	uintptr_t isr_arg;
	unsigned int flushes, invalidates;
	uint32_t ms;
	/* VE model */
	uint32_t ve_int, ve_state, ve_mba;
	unsigned int ve_starts;
};

extern struct h264_host h264_host;

void h264_host_reset(void);
void *h264_host_ptr(uint32_t phys);
unsigned int h264_host_live(void);
void h264_host_ve_attach(void);		/* install the VE register model */
/* A queue finished: CMDQ_INT_STATUS bit 0, CTRL_STATE, MB_COUNT, MBA. */
void h264_host_ve_finish(uint32_t state, uint32_t mbs);

#endif
