// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md
 *
 * kthreads and the scheduler shims (spec sections 2 and 4).  Task state
 * lives in FreeRTOS thread-local slot 0: a kthread descriptor pointer for
 * kthreads, the raw state value (0/1/2) for other tasks, or a value
 * >= 0xFFFFF001 meaning "no state tracking".
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <kernel/completion.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include "lnx_compat.h"

#define LNX_SHOULD_STOP		(1ul << 1)

struct lnx_kthread {
	int (*threadfn)(void *data);
	void *data;
	unsigned long flags;
	long state;
	int exit_code;
	struct completion exited;
};

_Static_assert(sizeof(struct lnx_kthread) == 32, "kthread descriptor");

static void *slot0(TaskHandle_t t)
{
	return pvTaskGetThreadLocalStoragePointer(t, LNX_TLS_STATE);
}

static int no_state(void *v)
{
	return (uintptr_t)v >= LNX_NO_STATE;
}

static struct lnx_kthread *as_kthread(void *v)
{
	if (no_state(v) || (int32_t)(uintptr_t)v >= 0)
		return NULL;
	return v;
}

static long task_state(TaskHandle_t t)
{
	void *v = slot0(t);
	struct lnx_kthread *k = as_kthread(v);

	return k ? k->state : (long)(uintptr_t)v;
}

/*
 * The original writes the caller's slot for a non-kthread target (item
 * F5 of the defect list, liblnx.md section 11); this implementation
 * writes the target's, as that section allows ("may fix").
 */
void set_task_state(struct task_struct *tsk, long state)
{
	TaskHandle_t t = (TaskHandle_t)tsk;
	void *v = slot0(t);
	struct lnx_kthread *k = as_kthread(v);

	if (k)
		k->state = state;
	else if (!no_state(v))
		vTaskSetThreadLocalStoragePointer(t, LNX_TLS_STATE,
						  (void *)(uintptr_t)state);
}

void set_current_state(long state_value)
{
	set_task_state(NULL, state_value);
}

static void kthread_trampoline(void *arg)
{
	struct lnx_kthread *k = arg;

	/* also done by the creator; set here too so the thread never runs
	 * without its descriptor link */
	vTaskSetThreadLocalStoragePointer(NULL, LNX_TLS_STATE, k);
	k->exit_code = k->threadfn(k->data);
	complete(&k->exited);
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule();
	}
}

struct task_struct *__kthread_create_on_node(int (*threadfn)(void *data),
					     int stacksz, unsigned long prio,
					     const char *const name,
					     void *data)
{
	struct lnx_kthread *k = calloc(1, sizeof(*k));
	TaskHandle_t h = NULL;

	if (!k)
		return (struct task_struct *)(intptr_t)-12;
	k->threadfn = threadfn;
	k->data = data;
	init_completion(&k->exited);
	xTaskCreate(kthread_trampoline, name, (configSTACK_DEPTH_TYPE)stacksz,
		    k, (UBaseType_t)prio, &h);
	if (!h) {
		free(k);
		return (struct task_struct *)(intptr_t)-14;
	}
	vTaskSetThreadLocalStoragePointer(h, LNX_TLS_STATE, k);
	return (struct task_struct *)h;
}

struct task_struct *kthread_create_on_node(int (*threadfn)(void *data),
					   void *data, const char namefmt[],
					   ...)
{
	char name[16];
	va_list ap;

	va_start(ap, namefmt);
	vsnprintf(name, sizeof(name), namefmt, ap);
	va_end(ap);
	return __kthread_create_on_node(threadfn, 8192, 11, name, data);
}

bool kthread_should_stop(void)
{
	struct lnx_kthread *k = as_kthread(slot0(NULL));

	return k ? (k->flags & LNX_SHOULD_STOP) != 0 : false;
}

int wake_up_process(struct task_struct *tsk)
{
	TaskHandle_t t = (TaskHandle_t)tsk;
	long old;

	if (!t || no_state(slot0(t)))
		return 1;
	taskENTER_CRITICAL();
	old = task_state(t);
	set_task_state(tsk, TASK_RUNNING);
	taskEXIT_CRITICAL();
	if (xPortIsInISR()) {
		xTaskResumeFromISR(t);
	} else {
		if (old)
			xTaskAbortDelay(t);
		vTaskResume(t);
	}
	return 1;
}

void schedule(void)
{
	void *v = slot0(NULL);
	long st;

	if (no_state(v)) {
		portYIELD();
		return;
	}
	taskENTER_CRITICAL();
	st = task_state(NULL);
	if (st == TASK_INTERRUPTIBLE || st == TASK_UNINTERRUPTIBLE)
		vTaskSuspend(NULL);	/* switches when the section ends */
	else
		portYIELD();
	taskEXIT_CRITICAL();
}

signed long schedule_timeout(signed long timeout)
{
	TimeOut_t to;
	TickType_t left;

	if (no_state(slot0(NULL))) {
		portYIELD();
	} else if ((TickType_t)timeout == (TickType_t)MAX_SCHEDULE_TIMEOUT) {
		schedule();
	} else {
		vTaskSetTimeOutState(&to);
		vTaskDelay((TickType_t)((uint32_t)timeout * 1000u / 1000u));
		left = (TickType_t)timeout;
		xTaskCheckForTimeOut(&to, &left);
		timeout = (signed long)left;
	}
	return timeout < 0 ? 0 : timeout;
}

int cond_resched(void)
{
	UBaseType_t prio;

	if (xPortIsInISR() ||
	    xTaskGetSchedulerState() != taskSCHEDULER_RUNNING)
		return 0;
	prio = uxTaskBasePriorityGet(NULL);
	vTaskPrioritySet(NULL, 11);
	portYIELD();
	vTaskPrioritySet(NULL, prio);
	return 0;
}

int kthread_stop(struct task_struct *k)
{
	TaskHandle_t t = (TaskHandle_t)k;
	struct lnx_kthread *d = as_kthread(slot0(t));
	int code;

	if (!d)
		return 0;
	taskENTER_CRITICAL();
	d->flags |= LNX_SHOULD_STOP;
	taskEXIT_CRITICAL();
	wake_up_process(k);
	wait_for_completion(&d->exited);
	code = d->exit_code;
	vTaskDelete(t);
	free(d);
	return code;
}

void complete_and_exit(struct completion *comp, long code)
{
	(void)code;
	if (comp)
		complete(comp);
	kthread_stop(NULL);
}
