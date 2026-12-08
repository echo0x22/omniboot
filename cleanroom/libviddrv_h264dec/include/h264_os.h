/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation: OS services of the decoder instance
 *
 * Target: the SDK (FreeRTOS, mmz, the exported libviddrv OSAL of
 * specs/libviddrv/osal.md). Host acceptance tests (CR_HOST_TEST): the same
 * functions, implemented by the test harness with a modeled physical
 * address space and a scheduler the test controls.
 */
#ifndef CR_H264_OS_H
#define CR_H264_OS_H

#include <stdint.h>
#include <stddef.h>

#define H264_OS_FOREVER	0xffffffffu
#define H264_TASK_STACK	0x8000u		/* bytes: 0x2000 words (playback 7) */

#ifdef CR_HOST_TEST

typedef uintptr_t h264_irqarg_t;
void h264_os_irq_disable(void);
void h264_os_irq_enable(void);
void *h264_os_alloc(size_t size, size_t align);	/* media zone */
void h264_os_free(void *p);
uint32_t h264_os_phys(const void *p);
void *h264_os_uncached(void *p);
void h264_os_flush(const void *p, uint32_t n);
void h264_os_invalidate(const void *p, uint32_t n);
void *h264_os_sem_create(void);
void h264_os_sem_delete(void *sem);
void h264_os_sem_give(void *sem);		/* task or interrupt */
int h264_os_sem_take(void *sem, uint32_t ms);	/* 0 taken, -1 timeout */
int h264_os_task_create(void (*fn)(void *), void *arg, const char *name,
			unsigned int prio, unsigned int stack, void **task);
int h264_os_irq_install(unsigned int irq, void (*isr)(h264_irqarg_t),
			h264_irqarg_t arg);
void h264_os_irq_remove(unsigned int irq, void (*isr)(h264_irqarg_t));
void h264_os_sleep(uint32_t ms);
uint32_t h264_os_ticks(void);
#define H264_OS_IRQ_VE	9u
#define H264_TASK_PRIO	15u

#else /* target */

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <freertos/portable/int_handler.h>
#include <hcuapi/mmz.h>
#include <kernel/ld.h>

typedef uint32_t h264_irqarg_t;
void hc_osal_interrupt_disable(void);
void hc_osal_interrupt_enable(void);
void hc_osal_cache_flush(void *p, uint32_t n);
void hc_osal_cache_invalidate(void *p, uint32_t n);

#define H264_OS_IRQ_VE	((unsigned int)(uintptr_t)&H264_INTR)
#define H264_TASK_PRIO	15u		/* playback 7 */

static inline void h264_os_irq_disable(void) { hc_osal_interrupt_disable(); }
static inline void h264_os_irq_enable(void) { hc_osal_interrupt_enable(); }
static inline void *h264_os_alloc(size_t size, size_t align)
{
	return mmz_memalign(0, align, size);
}
static inline void h264_os_free(void *p)
{
	if (p)
		mmz_free(0, p);
}
static inline uint32_t h264_os_phys(const void *p)
{
	return (uint32_t)(uintptr_t)p & 0x1fffffffu;
}
static inline void *h264_os_uncached(void *p)
{
	return (void *)(uintptr_t)(h264_os_phys(p) | 0xa0000000u);
}
static inline void h264_os_flush(const void *p, uint32_t n)
{
	hc_osal_cache_flush((void *)(uintptr_t)p, n);
}
static inline void h264_os_invalidate(const void *p, uint32_t n)
{
	hc_osal_cache_invalidate((void *)(uintptr_t)p, n);
}
static inline void *h264_os_sem_create(void)
{
	return xSemaphoreCreateBinary();
}
static inline void h264_os_sem_delete(void *sem)
{
	if (sem)
		vSemaphoreDelete(sem);
}
static inline void h264_os_sem_give(void *sem)
{
	if (xPortIsInISR()) {
		BaseType_t woken = pdFALSE;
		xSemaphoreGiveFromISR(sem, &woken);
		portYIELD_FROM_ISR(woken);
	} else {
		xSemaphoreGive(sem);
	}
}
static inline int h264_os_sem_take(void *sem, uint32_t ms)
{
	TickType_t t = ms == H264_OS_FOREVER ? portMAX_DELAY : pdMS_TO_TICKS(ms);

	return xSemaphoreTake(sem, t) == pdTRUE ? 0 : -1;
}
static inline int h264_os_task_create(void (*fn)(void *), void *arg,
				      const char *name, unsigned int prio,
				      unsigned int stack, void **task)
{
	TaskHandle_t h = NULL;

	if (xTaskCreate(fn, name, (configSTACK_DEPTH_TYPE)(stack / 4), arg,
			(UBaseType_t)prio, &h) != pdPASS)
		return -1;
	*task = h;
	return 0;
}
static inline int h264_os_irq_install(unsigned int irq, void (*isr)(h264_irqarg_t),
				      h264_irqarg_t arg)
{
	return xPortInterruptInstallISR(irq, isr, arg);
}
static inline void h264_os_irq_remove(unsigned int irq, void (*isr)(h264_irqarg_t))
{
	xPortInterruptRemoveISR(irq, isr);
}
static inline void h264_os_sleep(uint32_t ms)
{
	vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
}
static inline uint32_t h264_os_ticks(void)
{
	return (uint32_t)xTaskGetTickCount();
}

#endif /* CR_HOST_TEST */

#endif /* CR_H264_OS_H */
