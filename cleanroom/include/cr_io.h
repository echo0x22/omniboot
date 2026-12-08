/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation (shared by the clean-room USB libraries)
 *
 * MMIO and time primitives.  On the target these are plain volatile
 * accesses and the RTOS delay/tick services.  For host acceptance tests
 * (CR_HOST_TEST) every access goes to the test harness, which models the
 * register space (tests/harness/).
 */
#ifndef CR_IO_H
#define CR_IO_H

#include <stdint.h>

#ifdef CR_HOST_TEST

uint8_t cr_rd8(uintptr_t a);
uint16_t cr_rd16(uintptr_t a);
uint32_t cr_rd32(uintptr_t a);
void cr_wr8(uintptr_t a, uint8_t v);
void cr_wr16(uintptr_t a, uint16_t v);
void cr_wr32(uintptr_t a, uint32_t v);
void cr_udelay(unsigned int us);
void cr_msleep(unsigned int ms);
uint32_t cr_now_ms(void);
void cr_log(const char *fmt, ...);

#else /* target */

#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <linux/delay.h>

static inline uint8_t cr_rd8(uintptr_t a)
{
	return *(volatile uint8_t *)a;
}
static inline uint16_t cr_rd16(uintptr_t a)
{
	return *(volatile uint16_t *)a;
}
static inline uint32_t cr_rd32(uintptr_t a)
{
	return *(volatile uint32_t *)a;
}
static inline void cr_wr8(uintptr_t a, uint8_t v)
{
	*(volatile uint8_t *)a = v;
}
static inline void cr_wr16(uintptr_t a, uint16_t v)
{
	*(volatile uint16_t *)a = v;
}
static inline void cr_wr32(uintptr_t a, uint32_t v)
{
	*(volatile uint32_t *)a = v;
}
static inline void cr_udelay(unsigned int us)
{
	udelay(us);
}
static inline void cr_msleep(unsigned int ms)
{
	if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)
		vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
	else
		udelay(ms * 1000u);
}
static inline uint32_t cr_now_ms(void)
{
	return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}
#define cr_log(...) printf(__VA_ARGS__)

#endif /* CR_HOST_TEST */

#endif /* CR_IO_H */
