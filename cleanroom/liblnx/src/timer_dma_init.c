// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md
 *
 * Timers (spec section 7), streaming DMA mapping (section 8) and the
 * device-model / IDR init hooks.
 *
 * Timers are work items on the SDK's high-priority work queue
 * (HPWORK = 2); one jiffy is one tick.  Defects F3 (add_timer legacy path
 * swapping work item and argument) and F4 (inverted del_timer result) are
 * fixed, as spec section 11 allows.
 */
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nuttx/wqueue.h>
#include <linux/timer.h>
#include <linux/dma-mapping.h>
#include <cpu_func.h>
#include "lnx_compat.h"

#define LNX_TIMER_QUEUE	HPWORK

_Static_assert(LNX_TIMER_QUEUE == 2, "HPWORK is queue 2");
_Static_assert(sizeof(struct timer_list) == 56, "timer_list");

static clock_t timer_delay(unsigned long expires)
{
	TickType_t now = xPortIsInISR() ? xTaskGetTickCountFromISR()
					: xTaskGetTickCount();

	return (clock_t)(expires - (unsigned long)now);
}

/* 1 when a pending timer was cancelled, 0 otherwise (Linux semantics) */
int del_timer(struct timer_list *timer)
{
	return work_cancel(LNX_TIMER_QUEUE, &timer->work) == 0 ? 1 : 0;
}

static void timer_queue(struct timer_list *t, clock_t delay)
{
	if (t->function2)
		work_queue(LNX_TIMER_QUEUE, &t->work, (worker_t)t->function2,
			   t, delay);
	else
		work_queue(LNX_TIMER_QUEUE, &t->work, (worker_t)t->function,
			   (void *)t->data, delay);
}

int mod_timer(struct timer_list *timer, unsigned long expires)
{
	del_timer(timer);
	timer_queue(timer, timer_delay(expires));	/* expires not stored */
	return 0;
}

void add_timer(struct timer_list *timer)
{
	if (!timer->expires || (!timer->function2 && !timer->function))
		return;
	timer_queue(timer, timer_delay(timer->expires));
}

static size_t round32(size_t len)
{
	return (len + 31) & ~(size_t)31;
}

dma_addr_t dma_map_single(struct device *dev, void *vaddr, size_t len,
			  enum dma_data_direction dir)
{
	(void)dev;
	if (dir == DMA_FROM_DEVICE)
		cache_flush_invalidate(vaddr, (uint32_t)round32(len));
	else
		cache_flush(vaddr, (uint32_t)round32(len));
	return (dma_addr_t)((uintptr_t)vaddr & 0x1FFFFFFFu);
}

void dma_unmap_single(struct device *dev, dma_addr_t addr, size_t len,
		      enum dma_data_direction dir)
{
	(void)dev;
	if (dir != DMA_TO_DEVICE)
		cache_invalidate((void *)((uintptr_t)addr | 0x80000000u),
				 (uint32_t)round32(len));
}

/*
 * Device model and IDR: this liblnx does not provide them (spec section 9
 * is partial; no clean-room library uses them), so their init hooks have
 * nothing to set up.
 */
int devices_init(void)
{
	return 0;
}

int buses_init(void)
{
	return 0;
}

int platform_bus_init(void)
{
	return 0;
}

int idr_init_cache(void)
{
	return 0;
}
