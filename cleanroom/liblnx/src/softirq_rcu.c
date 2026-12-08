// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md
 *
 * Softirqs and tasklets (spec section 5) and Tiny RCU (section 7).
 *
 * Two banks: the "hi" bank carries softirq 0 (HI) and its tasklets, the
 * normal bank everything else.  Pending softirqs run on interrupt exit
 * (__do_softirq, called by the FreeRTOS port) within a budget of 2 ticks
 * and 10 passes, and otherwise in the bank's kthread.  Softirqs 2/3/10 can
 * be configured "task only" (second pending word, never run from an ISR).
 */
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <linux/interrupt.h>
#include <linux/kthread.h>
#include <linux/sched.h>
#include <linux/rcupdate.h>
#include "lnx_compat.h"

#define NR_SIRQ		11
#define SIRQ_HI		0
#define SIRQ_NET_TX	2
#define SIRQ_NET_RX	3
#define SIRQ_TASKLET	6
#define SIRQ_RCU	9
#define SIRQ_TASKLET2	10
#define TASKLET_SCHED	(1ul << TASKLET_STATE_SCHED)

_Static_assert(NR_SOFTIRQS == NR_SIRQ, "softirq numbering");

struct tl_list {
	struct tasklet_struct *head;
	struct tasklet_struct **tail;
};

struct sirq_bank {
	volatile uint32_t pending;
	volatile uint32_t pending2;	/* task-only softirqs */
	TaskHandle_t task;
	struct softirq_action vec[NR_SIRQ];
	struct tl_list tasklet_vec, tasklet_vec2, tasklet_hi_vec;
	int enable_resched;
	int resched_priority;
};

static struct sirq_bank bank_norm, bank_hi;

unsigned int softirq_action_stats[NR_SIRQ];

/* ---- configuration getters: weak defaults (SDK init.c overrides) ---- */
__attribute__((weak)) int get_config_softirqd_priority(void) { return 21; }
__attribute__((weak)) int get_config_softirqd_hi_priority(void) { return 21; }
__attribute__((weak)) int get_config_softirqd_resched_priority(void) { return 11; }
__attribute__((weak)) int get_config_softirqd_hi_resched_priority(void) { return 11; }
__attribute__((weak)) int get_config_softirqd_resched(void) { return 1; }
__attribute__((weak)) int get_config_softirqd_hi_resched(void) { return 1; }
__attribute__((weak)) int get_config_net_rx_softirq_in_task_only(void) { return 0; }
__attribute__((weak)) int get_config_net_tx_softirq_in_task_only(void) { return 0; }
__attribute__((weak)) int get_config_tasklet_softirq2_in_task_only(void) { return 0; }

static TickType_t ticks_now(void)
{
	return xPortIsInISR() ? xTaskGetTickCountFromISR()
			      : xTaskGetTickCount();
}

void open_softirq(int nr, void (*action)(struct softirq_action *))
{
	if (nr >= 0 && nr < NR_SIRQ)
		bank_norm.vec[nr].action = action;
}

void open_softirq_hi(int nr, void (*action)(struct softirq_action *))
{
	if (nr >= 0 && nr < NR_SIRQ)
		bank_hi.vec[nr].action = action;
}

static void bank_wake(struct sirq_bank *b)
{
	if (b->task)
		wake_up_process((struct task_struct *)b->task);
}

void raise_softirq_irqoff(unsigned int nr)
{
	struct sirq_bank *b = &bank_norm;

	if (nr >= NR_SIRQ)
		return;
	if (nr == SIRQ_HI) {
		b = &bank_hi;
		b->pending |= 1u;
	} else if ((nr == SIRQ_NET_TX &&
		    get_config_net_tx_softirq_in_task_only()) ||
		   (nr == SIRQ_NET_RX &&
		    get_config_net_rx_softirq_in_task_only()) ||
		   (nr == SIRQ_TASKLET2 &&
		    get_config_tasklet_softirq2_in_task_only())) {
		b->pending2 |= 1u << nr;
	} else {
		b->pending |= 1u << nr;
	}
	if (!xPortIsInISR())
		bank_wake(b);
}

void raise_softirq(unsigned int nr)
{
	taskENTER_CRITICAL();
	raise_softirq_irqoff(nr);
	taskEXIT_CRITICAL();
}

/* Entered and left with the critical section held. */
static void bank_process(struct sirq_bank *b)
{
	int isr = xPortIsInISR() ? 1 : 0;
	TickType_t end = ticks_now() + 2;
	uint32_t pend = b->pending | (isr ? 0 : b->pending2);
	unsigned int nr, pass;

	for (pass = 1;; pass++) {
		b->pending = 0;
		if (!isr)
			b->pending2 = 0;
		taskEXIT_CRITICAL();
		for (nr = 0; nr < NR_SIRQ; nr++) {
			if (!(pend & (1u << nr)))
				continue;
			softirq_action_stats[nr]++;
			if (b->vec[nr].action)
				b->vec[nr].action(&b->vec[nr]);
			rcu_bh_qs(0);
		}
		taskENTER_CRITICAL();
		pend = b->pending | (isr ? 0 : b->pending2);
		if (!pend) {
			if (b->pending2)	/* only in ISR context */
				bank_wake(b);
			return;
		}
		if ((int32_t)(ticks_now() - end) >= 0 || pass >= 10) {
			bank_wake(b);
			return;
		}
	}
}

void __do_softirq(void)
{
	taskENTER_CRITICAL();
	if (bank_hi.pending || bank_hi.pending2)
		bank_process(&bank_hi);
	if (bank_norm.pending || bank_norm.pending2)
		bank_process(&bank_norm);
	taskEXIT_CRITICAL();
}

static int ksoftirqd_loop(void *arg)
{
	struct sirq_bank *b = arg;
	UBaseType_t cur;

	for (;;) {
		taskENTER_CRITICAL();
		if (!b->pending && !b->pending2) {
			/* suspend inside the section: a raise cannot slip in
			 * between the check and the sleep */
			vTaskSuspend(NULL);
			taskEXIT_CRITICAL();
			continue;
		}
		bank_process(b);
		taskEXIT_CRITICAL();
		if (b->enable_resched) {
			cur = uxTaskPriorityGet(NULL);
			if ((UBaseType_t)b->resched_priority == cur) {
				portYIELD();
			} else {
				vTaskPrioritySet(NULL,
						 (UBaseType_t)b->resched_priority);
				portYIELD();
				vTaskPrioritySet(NULL, cur);
			}
		}
	}
	return 0;
}

static int bank_spawn(struct sirq_bank *b, const char *name, int prio)
{
	struct task_struct *t;

	t = kthread_create_on_node(ksoftirqd_loop, b, name, 0);
	if ((uintptr_t)t >= LNX_NO_STATE)
		return (int)(intptr_t)t;
	b->task = (TaskHandle_t)t;
	vTaskPrioritySet(b->task, (UBaseType_t)prio);
	return 0;
}

int spawn_ksoftirqd(void)
{
	int ret;

	bank_norm.enable_resched = get_config_softirqd_resched();
	bank_norm.resched_priority = get_config_softirqd_resched_priority();
	ret = bank_spawn(&bank_norm, "ksoftirqd/%u",
			 get_config_softirqd_priority());
	if (ret)
		return ret;
	bank_hi.enable_resched = get_config_softirqd_hi_resched();
	bank_hi.resched_priority = get_config_softirqd_hi_resched_priority();
	return bank_spawn(&bank_hi, "ksoftirqdhi",
			  get_config_softirqd_hi_priority());
}

int softirqd_set_priority(int priority, bool is_softirq_hi)
{
	struct sirq_bank *b = is_softirq_hi ? &bank_hi : &bank_norm;

	if (b->task)
		vTaskPrioritySet(b->task, (UBaseType_t)priority);
	return 0;
}

int softirqd_set_resched_priority(int priority, bool is_softirq_hi)
{
	(is_softirq_hi ? &bank_hi : &bank_norm)->resched_priority = priority;
	return 0;
}

/* ---- tasklets ------------------------------------------------------- */

static void tl_append(struct tl_list *l, struct tasklet_struct *t)
{
	taskENTER_CRITICAL();
	t->next = NULL;
	*l->tail = t;
	l->tail = &t->next;
	taskEXIT_CRITICAL();
}

static int test_and_set_sched(struct tasklet_struct *t)
{
	int was;

	taskENTER_CRITICAL();
	was = (t->state & TASKLET_SCHED) != 0;
	t->state |= TASKLET_SCHED;
	taskEXIT_CRITICAL();
	return was;
}

static int test_and_clear_sched(struct tasklet_struct *t)
{
	int was;

	taskENTER_CRITICAL();
	was = (t->state & TASKLET_SCHED) != 0;
	t->state &= ~TASKLET_SCHED;
	taskEXIT_CRITICAL();
	return was;
}

void tasklet_schedule(struct tasklet_struct *t)
{
	if (!test_and_set_sched(t)) {
		tl_append(&bank_norm.tasklet_vec, t);
		raise_softirq(SIRQ_TASKLET);
	}
}

void tasklet_schedule2(struct tasklet_struct *t)
{
	if (!test_and_set_sched(t)) {
		tl_append(&bank_norm.tasklet_vec2, t);
		raise_softirq(SIRQ_TASKLET2);
	}
}

void tasklet_hi_schedule(struct tasklet_struct *t)
{
	if (!test_and_set_sched(t)) {
		tl_append(&bank_hi.tasklet_hi_vec, t);
		raise_softirq(SIRQ_HI);
	}
}

static void tasklet_run(struct tl_list *l, unsigned int nr)
{
	struct tasklet_struct *t, *next;

	taskENTER_CRITICAL();
	t = l->head;
	l->head = NULL;
	l->tail = &l->head;
	taskEXIT_CRITICAL();

	for (; t; t = next) {
		next = t->next;
		if (atomic_read(&t->count) == 0) {
			if (!test_and_clear_sched(t))
				__assert_func(__FILE__, __LINE__, __func__, "0");
			if (t->use_callback)
				t->callback(t);
			else
				t->func(t->data);
			continue;
		}
		tl_append(l, t);
		raise_softirq(nr);
	}
}

static void tasklet_action(struct softirq_action *a)
{
	(void)a;
	tasklet_run(&bank_norm.tasklet_vec, SIRQ_TASKLET);
}

static void tasklet2_action(struct softirq_action *a)
{
	(void)a;
	tasklet_run(&bank_norm.tasklet_vec2, SIRQ_TASKLET2);
}

static void tasklet_hi_action(struct softirq_action *a)
{
	(void)a;
	tasklet_run(&bank_hi.tasklet_hi_vec, SIRQ_HI);
}

void tasklet_init(struct tasklet_struct *t, void (*func)(unsigned long),
		  unsigned long data)
{
	t->next = NULL;
	t->state = 0;
	t->count.counter = 0;
	t->use_callback = false;
	t->func = func;
	t->data = data;
}

void tasklet_setup(struct tasklet_struct *t,
		   void (*callback)(struct tasklet_struct *))
{
	t->next = NULL;
	t->state = 0;
	t->count.counter = 0;
	t->use_callback = true;
	t->callback = callback;
	t->data = 0;
}

void tasklet_kill(struct tasklet_struct *t)
{
	while (test_and_set_sched(t))
		portYIELD();
	test_and_clear_sched(t);
}

static void tl_init(struct tl_list *l)
{
	l->head = NULL;
	l->tail = &l->head;
}

int softirq_init(void)
{
	tl_init(&bank_norm.tasklet_vec);
	tl_init(&bank_norm.tasklet_vec2);
	tl_init(&bank_norm.tasklet_hi_vec);
	tl_init(&bank_hi.tasklet_vec);
	tl_init(&bank_hi.tasklet_vec2);
	tl_init(&bank_hi.tasklet_hi_vec);
	open_softirq(SIRQ_TASKLET, tasklet_action);
	open_softirq(SIRQ_TASKLET2, tasklet2_action);
	open_softirq_hi(SIRQ_HI, tasklet_hi_action);
	return 0;
}

/* ---- Tiny RCU ------------------------------------------------------- */

static struct {
	struct rcu_head *list;
	struct rcu_head **donetail;
	struct rcu_head **curtail;
} rcu_ctrl = { NULL, &rcu_ctrl.list, &rcu_ctrl.list };

void call_rcu(struct rcu_head *head, void (*func)(struct rcu_head *head))
{
	head->func = func;
	head->next = NULL;
	taskENTER_CRITICAL();
	*rcu_ctrl.curtail = head;
	rcu_ctrl.curtail = &head->next;
	taskEXIT_CRITICAL();
}

void rcu_bh_qs(int cpu)
{
	(void)cpu;
	taskENTER_CRITICAL();
	if (rcu_ctrl.list && rcu_ctrl.donetail != rcu_ctrl.curtail) {
		rcu_ctrl.donetail = rcu_ctrl.curtail;
		raise_softirq(SIRQ_RCU);
	}
	taskEXIT_CRITICAL();
}

static void rcu_process(struct softirq_action *a)
{
	struct rcu_head *list, *next;
	uintptr_t f;

	(void)a;
	taskENTER_CRITICAL();
	if (rcu_ctrl.donetail == &rcu_ctrl.list) {
		taskEXIT_CRITICAL();
		return;
	}
	list = rcu_ctrl.list;
	rcu_ctrl.list = *rcu_ctrl.donetail;
	*rcu_ctrl.donetail = NULL;
	if (rcu_ctrl.curtail == rcu_ctrl.donetail)
		rcu_ctrl.curtail = &rcu_ctrl.list;
	rcu_ctrl.donetail = &rcu_ctrl.list;
	taskEXIT_CRITICAL();

	for (; list; list = next) {
		next = list->next;
		f = (uintptr_t)list->func;
		if (f < 4096)
			free((char *)list - f);		/* kfree_rcu */
		else
			list->func(list);
	}
}

int rcu_init(void)
{
	open_softirq(SIRQ_RCU, rcu_process);
	return 0;
}
