// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libviddrv/osal.md
 *
 * The OSAL members exported to libviddrv_h264dec (section 1), over
 * FreeRTOS and the SDK port.  The library-internal OSAL members (event
 * flags, mutexes, message queues, timers, deferred handlers) are not
 * provided yet: nothing outside libviddrv uses them.
 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/portable/int_handler.h>
#include <kernel/delay.h>
#include <kernel/lib/fdt_api.h>
#include <cpu_func.h>
#include "vid_osal.h"
#include "vid_chip.h"

struct task_start {
	FP task;
	uint32_t para1, para2;
};

static void task_entry(void *arg)
{
	struct task_start s = *(struct task_start *)arg;

	free(arg);
	s.task(s.para1, s.para2);
	vTaskDelete(NULL);
}

OSAL_ID hc_osal_task_create(OSAL_T_CTSK *c)
{
	struct task_start *s = malloc(sizeof(*s));
	TaskHandle_t h = NULL;
	char name[4];

	if (!s)
		return NULL;
	s->task = c->task;
	s->para1 = c->para1;
	s->para2 = c->para2;
	memcpy(name, c->name, 3);
	name[3] = '\0';
	xTaskCreate(task_entry, name, (configSTACK_DEPTH_TYPE)(c->stksz / 4),
		    s, (UBaseType_t)(int)c->itskpri, &h);
	return h;
}

OSAL_ER hc_osal_task_sleep(uint32_t ms)
{
	msleep(ms);
	return 0;
}

OSAL_ER hc_osal_task_delete(OSAL_ID id)
{
	vTaskDelete((TaskHandle_t)id);
	return 0;
}

OSAL_ER hc_osal_interrupt_register_lsr(uint32_t irq, ISR_PROC isr,
				      uint32_t param)
{
	return xPortInterruptInstallISR(irq, isr, param);
}

OSAL_ER hc_osal_interrupt_unregister_lsr(uint32_t irq, ISR_PROC isr)
{
	xPortInterruptRemoveISR(irq, isr);
	return 0;
}

void hc_osal_interrupt_disable(void)
{
	if (!uxInterruptNesting)
		vTaskEnterCritical();
}

void hc_osal_interrupt_enable(void)
{
	if (!uxInterruptNesting)
		vTaskExitCritical();
}

uint32_t hc_osal_get_tick(void)
{
	return xPortIsInISR() ? xTaskGetTickCountFromISR()
			      : xTaskGetTickCount();
}

void hc_osal_delay(uint32_t us)
{
	usleep(us);
}

void hc_osal_cache_flush(void *p, uint32_t n)
{
	cache_flush(p, n);
}

void hc_osal_cache_invalidate(void *p, uint32_t n)
{
	cache_invalidate(p, n);
}

/* chip.md section 3: CPU select 7 on the 1600 family */
uint32_t cr_vid_dt_cpu_pll_mhz(void)
{
	const char *path = get_processor_id() == 0 ? "/hcrtos/scpu"
						    : "/hcrtos/mcpu";
	const char *prop = get_processor_id() == 0 ? "scpu-dig-pll-clk"
						    : "mcpu-dig-pll-clk";
	const uint8_t *v;
	const char *st;
	int np, len;

	np = fdt_get_node_offset_by_path(path);
	if (np < 0)
		return 0;
	st = fdt_get_property_data_by_name(np, "status", &len);
	if (st && len > 0 && strncmp(st, "okay", (size_t)len) &&
	    strncmp(st, "ok", (size_t)len))
		return 0;
	v = fdt_get_property_data_by_name(np, prop, &len);
	if (!v || len < 4)
		return 0;
	return (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 |
	       (uint32_t)v[2] << 8 | v[3];
}
