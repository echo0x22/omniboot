/* SPDX-License-Identifier: GPL-2.0-only */
/* clean-room implementation from specs/libviddrv/osal.md: interface types */
#ifndef CR_VID_OSAL_H
#define CR_VID_OSAL_H

#include <stdint.h>

typedef void *OSAL_ID;
typedef int32_t OSAL_ER;
typedef void (*FP)(uint32_t, uint32_t);
typedef void (*ISR_PROC)(uint32_t);
typedef void (*TMR_PROC)(unsigned int);

typedef struct {
	FP task;
	short itskpri;
	int32_t stksz;
	uint32_t quantum;
	uint32_t para1;
	uint32_t para2;
	char name[3];
} OSAL_T_CTSK;

_Static_assert(sizeof(OSAL_T_CTSK) == 0x1c, "OSAL_T_CTSK");

OSAL_ID hc_osal_task_create(OSAL_T_CTSK *c);
OSAL_ER hc_osal_task_sleep(uint32_t ms);
OSAL_ER hc_osal_task_delete(OSAL_ID id);
OSAL_ER hc_osal_interrupt_register_lsr(uint32_t irq, ISR_PROC isr,
				      uint32_t param);
OSAL_ER hc_osal_interrupt_unregister_lsr(uint32_t irq, ISR_PROC isr);
void hc_osal_interrupt_disable(void);
void hc_osal_interrupt_enable(void);
uint32_t hc_osal_get_tick(void);
void hc_osal_delay(uint32_t us);
void hc_osal_cache_flush(void *p, uint32_t n);
void hc_osal_cache_invalidate(void *p, uint32_t n);

#endif
