// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/liblnx.md
 * (spec pending when written; semantics = public Linux rw_semaphore and
 *  notifier-chain API as declared in the SDK's linux/rwsem.h and
 *  linux/notifier.h -- see SOURCES.md)
 *
 * Reader/writer semaphore over FreeRTOS: the counter in struct
 * rw_semaphore is >0 for N readers, -1 for one writer, 0 when free.
 * Waiters queue FIFO on wait_list; each waiter sleeps on its own binary
 * semaphore so task notifications stay free for other users.  A releasing
 * task hands the lock directly to the queued waiter(s) (no barging), which
 * keeps a released lock from being stolen.  Unlike Linux, a reader is
 * admitted while writers wait (spec section 7).  downgrade_write() leaves
 * the critical section properly (liblnx.md 11, defect list item F2: fixed).
 */
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <linux/list.h>
#include <linux/rwsem.h>
#include <linux/notifier.h>
#include <linux/errno.h>
#include <stdio.h>
#include "lnx_compat.h"

struct rwsem_waiter {
	struct list_head node;
	int writer;
	volatile int granted;
	SemaphoreHandle_t wake;
	StaticSemaphore_t wake_buf;
};

/* Called with the critical section held: grant the lock to waiters at the
 * head of the queue that can now run. */
static void rwsem_grant(struct rw_semaphore *sem)
{
	struct rwsem_waiter *w;

	while (!list_empty(&sem->wait_list)) {
		w = list_first_entry(&sem->wait_list, struct rwsem_waiter, node);
		if (w->writer) {
			if (sem->activity != 0)
				return;
			sem->activity = -1;
		} else {
			if (sem->activity < 0)
				return;
			sem->activity++;
		}
		list_del(&w->node);
		w->granted = 1;
		xSemaphoreGive(w->wake);
		if (w->writer)
			return;
	}
}

static void rwsem_wait(struct rw_semaphore *sem, int writer)
{
	struct rwsem_waiter w;

	w.writer = writer;
	w.granted = 0;
	w.wake = xSemaphoreCreateBinaryStatic(&w.wake_buf);
	list_add_tail(&w.node, &sem->wait_list);
	taskEXIT_CRITICAL();

	while (!w.granted)
		xSemaphoreTake(w.wake, portMAX_DELAY);
	vSemaphoreDelete(w.wake);
}

/* spec 7: queued writers do not hold back new readers */
void down_read(struct rw_semaphore *sem)
{
	taskENTER_CRITICAL();
	if (sem->activity >= 0) {
		sem->activity++;
		taskEXIT_CRITICAL();
		return;
	}
	rwsem_wait(sem, 0);	/* exits the critical section */
}

int down_read_trylock(struct rw_semaphore *sem)
{
	int ok = 0;

	taskENTER_CRITICAL();
	if (sem->activity >= 0 && list_empty(&sem->wait_list)) {
		sem->activity++;
		ok = 1;
	}
	taskEXIT_CRITICAL();
	return ok;
}

void down_write(struct rw_semaphore *sem)
{
	taskENTER_CRITICAL();
	if (sem->activity == 0 && list_empty(&sem->wait_list)) {
		sem->activity = -1;
		taskEXIT_CRITICAL();
		return;
	}
	rwsem_wait(sem, 1);
}

int down_write_trylock(struct rw_semaphore *sem)
{
	int ok = 0;

	taskENTER_CRITICAL();
	if (sem->activity == 0 && list_empty(&sem->wait_list)) {
		sem->activity = -1;
		ok = 1;
	}
	taskEXIT_CRITICAL();
	return ok;
}

void up_read(struct rw_semaphore *sem)
{
	taskENTER_CRITICAL();
	if (sem->activity > 0 && --sem->activity == 0)
		rwsem_grant(sem);
	taskEXIT_CRITICAL();
}

void up_write(struct rw_semaphore *sem)
{
	taskENTER_CRITICAL();
	sem->activity = 0;
	rwsem_grant(sem);
	taskEXIT_CRITICAL();
}

void downgrade_write(struct rw_semaphore *sem)
{
	taskENTER_CRITICAL();
	sem->activity = 1;
	rwsem_grant(sem);	/* queued readers may now join */
	taskEXIT_CRITICAL();
}

/* ---- notifier chains ------------------------------------------------- */

/* Insert keeping descending priority; equal priorities keep insertion
 * order.  A block already on the chain is reported and left alone. */
static int chain_insert(struct notifier_block **pp, struct notifier_block *n)
{
	while (*pp) {
		if (*pp == n) {
			printf("double register detected");
			return 0;
		}
		if (n->priority > (*pp)->priority)
			break;
		pp = &(*pp)->next;
	}
	n->next = *pp;
	*pp = n;
	return 0;
}

static int chain_remove(struct notifier_block **pp, struct notifier_block *n)
{
	while (*pp) {
		if (*pp == n) {
			*pp = n->next;
			return 0;
		}
		pp = &(*pp)->next;
	}
	return -ENOENT;
}

static int chain_call(struct notifier_block *nb, unsigned long val, void *v)
{
	int ret = NOTIFY_DONE;
	struct notifier_block *next;

	while (nb) {
		next = nb->next;	/* callee may unregister itself */
		ret = nb->notifier_call(nb, val, v);
		if (ret & NOTIFY_STOP_MASK)
			break;
		nb = next;
	}
	return ret;
}

int blocking_notifier_chain_register(struct blocking_notifier_head *nh,
				     struct notifier_block *nb)
{
	int ret;

	down_write(&nh->rwsem);
	ret = chain_insert(&nh->head, nb);
	up_write(&nh->rwsem);
	return ret;
}

int blocking_notifier_chain_unregister(struct blocking_notifier_head *nh,
				       struct notifier_block *nb)
{
	int ret;

	down_write(&nh->rwsem);
	ret = chain_remove(&nh->head, nb);
	up_write(&nh->rwsem);
	return ret;
}

int blocking_notifier_call_chain(struct blocking_notifier_head *nh,
				 unsigned long val, void *v)
{
	int ret = NOTIFY_DONE;

	if (!nh->head)
		return ret;
	down_read(&nh->rwsem);
	ret = chain_call(nh->head, val, v);
	up_read(&nh->rwsem);
	return ret;
}

/* Atomic chains may be called from interrupt context: the list is only
 * edited inside a critical section and walked without sleeping. */
int atomic_notifier_chain_register(struct atomic_notifier_head *nh,
				   struct notifier_block *nb)
{
	int ret;
	UBaseType_t s = taskENTER_CRITICAL_FROM_ISR();

	ret = chain_insert(&nh->head, nb);
	taskEXIT_CRITICAL_FROM_ISR(s);
	return ret;
}

int atomic_notifier_chain_unregister(struct atomic_notifier_head *nh,
				     struct notifier_block *nb)
{
	int ret;
	UBaseType_t s = taskENTER_CRITICAL_FROM_ISR();

	ret = chain_remove(&nh->head, nb);
	taskEXIT_CRITICAL_FROM_ISR(s);
	return ret;
}

int atomic_notifier_call_chain(struct atomic_notifier_head *nh,
			       unsigned long val, void *v)
{
	return chain_call(nh->head, val, v);
}
