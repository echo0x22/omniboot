// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md
 *
 * Linux workqueues on the SDK's nuttx work engine (spec section 6): each
 * workqueue is one kthread running work_process() on its own queue and
 * event bit.  Defects F1 (flush/destroy acting on a NULL task) are fixed:
 * the queue's own thread is used.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/event_groups.h>
#include <nuttx/wqueue.h>
#include <kernel/completion.h>
#include <linux/kthread.h>
#include <linux/workqueue.h>
#include "lnx_compat.h"

/* SDK work engine (components/kernel/source/third_party/nuttx/sched/
 * wqueue/wqueue.h, internal header: declarations only) */
extern EventGroupHandle_t g_work_event;
void work_process(struct kwork_wqueue_s *wqueue, int wndx,
		  const EventBits_t waitbit);
int get_config_sched_lnxworkstacksize(void);

#define WQ_NAME_LEN	32
#define WQ_FLAG_HIGHPRI	0x10

struct workqueue_struct {
	dq_queue_t q;			/* struct kwork_wqueue_s starts here */
	struct kworker_s kw;
	EventBits_t waitbit;
	volatile int exit;
	TaskHandle_t task;		/* spec offset 36 */
};

_Static_assert(sizeof(struct workqueue_struct) == 40, "workqueue object");
_Static_assert(sizeof(struct work_struct) == 48, "work_struct");

static uint32_t wq_bit_pool = 0x0FFFFFE0u;	/* bits 0..4: SDK queues */

struct workqueue_struct *system_wq;
struct workqueue_struct *system_highpri_wq;
struct workqueue_struct *system_long_wq;
struct workqueue_struct *system_unbound_wq;
struct workqueue_struct *system_freezable_wq;
struct workqueue_struct *system_power_efficient_wq;
struct workqueue_struct *system_freezable_power_efficient_wq;

static int wq_thread(void *arg)
{
	struct workqueue_struct *wq = arg;

	while (!wq->exit)
		work_process((struct kwork_wqueue_s *)wq, 0, wq->waitbit);
	return wq->exit;
}

struct workqueue_struct *alloc_workqueue(const char *fmt, unsigned int flags,
					 int max_active, ...)
{
	char name[WQ_NAME_LEN];
	struct workqueue_struct *wq;
	struct task_struct *t;
	uint32_t bit;
	va_list ap;

	(void)max_active;
	memset(name, 0, sizeof(name));
	va_start(ap, max_active);
	vsnprintf(name, sizeof(name), fmt, ap);
	va_end(ap);

	wq = calloc(1, sizeof(*wq));
	if (!wq)
		return NULL;
	taskENTER_CRITICAL();
	bit = wq_bit_pool & -wq_bit_pool;
	if (!bit) {
		taskEXIT_CRITICAL();
		free(wq);
		return NULL;
	}
	/* created inside the section so the thread cannot run before its
	 * event bit and worker fields are set */
	t = __kthread_create_on_node(wq_thread,
				     get_config_sched_lnxworkstacksize(),
				     (flags & WQ_FLAG_HIGHPRI) ? 14 : 11,
				     name, wq);
	if ((uintptr_t)t >= LNX_NO_STATE) {
		printf("ERROR: kthread_create[%s] failed\n", name);
		taskEXIT_CRITICAL();
		free(wq);
		return NULL;
	}
	wq->waitbit = bit;
	wq_bit_pool &= ~bit;
	wq->kw.busy = true;
	wq->kw.pid = (TaskHandle_t)t;
	wq->task = (TaskHandle_t)t;
	init_completion(&wq->kw.completion);
	vTaskSetThreadLocalStoragePointer((TaskHandle_t)t, LNX_TLS_WQMARK,
					  (void *)LNX_NO_STATE);
	taskEXIT_CRITICAL();
	return wq;
}

static void wq_kick(struct workqueue_struct *wq)
{
	BaseType_t woken = pdFALSE;

	if (xPortIsInISR()) {
		if (xEventGroupSetBitsFromISR(g_work_event, wq->waitbit,
					      &woken) == pdPASS && woken)
			portYIELD();
	} else {
		xEventGroupSetBits(g_work_event, wq->waitbit);
	}
}

static bool wq_queue(struct workqueue_struct *wq, struct work_struct *work,
		     unsigned long delay)
{
	work->wq = wq;
	if (work->work.worker)
		return false;		/* already pending */
	work_qqueue((struct kwork_wqueue_s *)wq, &work->work,
		    (worker_t)work->func, work, (clock_t)delay);
	wq_kick(wq);
	return true;
}

bool queue_work_on(int cpu, struct workqueue_struct *wq,
		   struct work_struct *work)
{
	(void)cpu;
	return wq_queue(wq, work, 0);
}

bool queue_work_node(int node, struct workqueue_struct *wq,
		     struct work_struct *work)
{
	(void)node;
	return wq_queue(wq, work, 0);
}

bool queue_delayed_work_on(int cpu, struct workqueue_struct *wq,
			   struct delayed_work *dwork, unsigned long delay)
{
	(void)cpu;
	return wq_queue(wq, &dwork->work, delay);
}

bool mod_delayed_work_on(int cpu, struct workqueue_struct *wq,
			 struct delayed_work *dwork, unsigned long delay)
{
	(void)cpu;
	taskENTER_CRITICAL();
	if (dwork->work.work.worker) {
		dwork->work.work.delay = (clock_t)delay;
		taskEXIT_CRITICAL();
		return true;
	}
	taskEXIT_CRITICAL();
	wq_queue(wq, &dwork->work, delay);
	return false;
}

bool flush_work(struct work_struct *work)
{
	struct workqueue_struct *wq;

	taskENTER_CRITICAL();
	if (!work->work.worker) {
		taskEXIT_CRITICAL();
		return false;
	}
	work->work.delay = 0;
	wq = work->wq;
	taskEXIT_CRITICAL();
	if (wq && wq->task)
		xTaskAbortDelay(wq->task);
	wait_for_completion(&work->work.done);
	return true;
}

bool flush_delayed_work(struct delayed_work *dwork)
{
	return flush_work(&dwork->work);
}

void flush_workqueue(struct workqueue_struct *wq)
{
	dq_entry_t *e;

	taskENTER_CRITICAL();
	for (e = wq->q.head; e; e = e->flink)
		((struct work_s *)e)->delay = 0;
	taskEXIT_CRITICAL();
	init_completion(&wq->kw.completion);
	if (wq->task)
		xTaskAbortDelay(wq->task);
	wait_for_completion(&wq->kw.completion);
}

void drain_workqueue(struct workqueue_struct *wq)
{
	flush_workqueue(wq);
}

void destroy_workqueue(struct workqueue_struct *wq)
{
	flush_workqueue(wq);
	wq->exit = 1;
	wq_kick(wq);			/* let work_process return */
	if (wq->task)
		kthread_stop((struct task_struct *)wq->task);
	taskENTER_CRITICAL();
	wq_bit_pool |= wq->waitbit;
	taskEXIT_CRITICAL();
	free(wq);
}

bool cancel_work_sync(struct work_struct *work)
{
	return work_qcancel((struct kwork_wqueue_s *)work->wq,
			    &work->work) == 0;
}

bool cancel_delayed_work(struct delayed_work *dwork)
{
	return cancel_work_sync(&dwork->work);
}

bool cancel_delayed_work_sync(struct delayed_work *dwork)
{
	return cancel_work_sync(&dwork->work);
}

struct work_struct *current_work(void)
{
	if (xPortIsInISR() ||
	    (uintptr_t)pvTaskGetThreadLocalStoragePointer(NULL,
				LNX_TLS_WQMARK) != LNX_NO_STATE)
		return NULL;
	return pvTaskGetThreadLocalStoragePointer(NULL, LNX_TLS_WORK);
}

unsigned int work_busy(struct work_struct *work)
{
	return work->work.worker ? 1 : 0;
}

int workqueue_init(void)
{
	system_wq = alloc_workqueue("events", 0, 0);
	system_highpri_wq = alloc_workqueue("events_highpri", 0x10, 0);
	system_long_wq = alloc_workqueue("events_long", 0, 0);
	system_unbound_wq = alloc_workqueue("events_unbound", 0x2, 0);
	system_freezable_wq = alloc_workqueue("events_freezable", 0x4, 0);
	system_power_efficient_wq =
		alloc_workqueue("events_power_efficient", 0x80, 0);
	system_freezable_power_efficient_wq =
		alloc_workqueue("events_freezable_power_efficient", 0x84, 0);
	return 0;
}
