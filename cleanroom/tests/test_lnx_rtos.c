// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host tests for the RTOS-facing parts of the clean-room liblnx
 * (specs/liblnx.md sections 3-8, vectors 1, 3, 4, 6-8, 10, 14, 15 in the
 * forms the spec permits) on the models in harness/lnx_rtos_shim.c.
 * Also covers the paths the OmniBoot loader reaches at boot: the system
 * notifier chain nested inside itself while a registration waits (the
 * automounter sends USB_MSC_NOTIFY_MOUNT from its USB_MSC_NOTIFY_CONNECT
 * callback), the MSC removal retry on system_freezable_wq, timers re-armed
 * from their own callback (input autorepeat, key ADC polling), SPI DMA
 * mapping and cond_resched in flash polling loops.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "harness/lnx_rtos_shim.h"
#include "harness/test.h"

TEST_GLOBALS;

#define NO_STATE	((void *)0xFFFFF001u)
#define CALL(i)		(&shim_calls[i])

int devices_init(void);
int buses_init(void);
int platform_bus_init(void);
int idr_init_cache(void);
int rcu_init(void);
int softirq_init(void);
int spawn_ksoftirqd(void);
int workqueue_init(void);
void __do_softirq(void);
void rcu_bh_qs(int cpu);
void set_task_state(struct task_struct *tsk, long state);
void add_timer(struct timer_list *timer);
extern unsigned int softirq_action_stats[11];

static int dummy_fn(void *p) { return (int)(uintptr_t)p; }

/* ---- spec 3, vector 1 ------------------------------------------------------ */
static void t_workqueue_init(void)
{
	static const char *const names[7] = {
		"events", "events_highpri", "events_long", "events_unbound",
		"events_freezable", "events_power_efficient",
		"events_freezable_power_efficien" };
	struct workqueue_struct **wqs[7] = {
		&system_wq, &system_highpri_wq, &system_long_wq, &system_unbound_wq,
		&system_freezable_wq, &system_power_efficient_wq,
		&system_freezable_power_efficient_wq };
	int i, c = 0;

	shim_reset();
	CHECK_EQ(workqueue_init(), 0);
	for (i = 0; i < 7; i++) {
		uint32_t *o = (uint32_t *)*wqs[i];
		TaskHandle_t h;

		c = shim_find("xTaskCreate", c);
		CHECK(c >= 0);
		if (c < 0 || !o)
			return;
		CHECK(!strcmp((const char *)CALL(c)->a[1], names[i]));
		CHECK_EQ(CALL(c)->a[2], 0x1000);
		CHECK_EQ(CALL(c)->a[4], i == 1 ? 14 : 11);
		h = (TaskHandle_t)o[2];			/* kworker pid @8 */
		CHECK(h != NULL);
		CHECK(pvTaskGetThreadLocalStoragePointer(h, 2) == NO_STATE);
		CHECK(pvTaskGetThreadLocalStoragePointer(h, 0) != NULL);
		CHECK_EQ(o[7], 1u << (5 + i));		/* waitbit @28 */
		CHECK_EQ(o[8], 0);			/* exit @32 */
		CHECK(o[9] == (uint32_t)(uintptr_t)h);	/* @36: F1 fixed, the queue's thread */
		CHECK_EQ(*(uint8_t *)&o[3], 1);		/* busy @12 */
		c++;
	}
	CHECK_EQ(shim_count("xTaskCreate"), 7);
	CHECK_EQ(shim_crit_depth(), 0);
}

/* ---- spec 4, vector 3 --------------------------------------------------------- */
static void t_kthread_create(void)
{
	struct task_struct *t;
	uint32_t *d;
	int c;

	shim_reset();
	t = kthread_create_on_node(dummy_fn, (void *)0x55, "usb-%s", "storage");
	CHECK((uintptr_t)t < 0xFFFFF001u);
	c = shim_find("xTaskCreate", 0);
	CHECK(c >= 0);
	if (c < 0)
		return;
	CHECK(!strcmp((const char *)CALL(c)->a[1], "usb-storage"));
	CHECK_EQ(CALL(c)->a[2], 8192);
	CHECK_EQ(CALL(c)->a[4], 11);
	d = pvTaskGetThreadLocalStoragePointer((TaskHandle_t)t, 0);
	CHECK(d != NULL && (void *)CALL(c)->a[3] == d);
	if (d) {
		CHECK(d[0] == (uint32_t)(uintptr_t)dummy_fn);
		CHECK_EQ(d[1], 0x55);
		CHECK_EQ(d[2], 0);
		CHECK_EQ(d[3], 0);
		CHECK_EQ(d[4], 0);
	}
	shim_fail_create = 1;
	CHECK_EQ((intptr_t)kthread_create_on_node(dummy_fn, NULL, "x"), -14);
	shim_fail_create = 0;
}

/* ---- spec 5, vector 4 (weak getters) -------------------------------------------- */
static TaskHandle_t softirqd[2];

static void t_spawn_ksoftirqd(void)
{
	int c, p;

	shim_reset();
	CHECK_EQ(spawn_ksoftirqd(), 0);
	c = shim_find("xTaskCreate", 0);
	CHECK(c >= 0 && !strcmp((const char *)CALL(c)->a[1], "ksoftirqd/0"));
	CHECK(c >= 0 && CALL(c)->a[2] == 8192 && CALL(c)->a[4] == 11);
	p = shim_find("vTaskPrioritySet", c);
	CHECK(p > c && CALL(p)->a[1] == 21);
	softirqd[0] = p > 0 ? (TaskHandle_t)CALL(p)->a[0] : NULL;
	c = shim_find("xTaskCreate", c + 1);
	CHECK(c > p && !strcmp((const char *)CALL(c)->a[1], "ksoftirqdhi"));
	p = shim_find("vTaskPrioritySet", c);
	CHECK(p > c && CALL(p)->a[1] == 21);
	softirqd[1] = p > 0 ? (TaskHandle_t)CALL(p)->a[0] : NULL;
	CHECK(softirqd[0] && softirqd[1] && softirqd[0] != softirqd[1]);
}

/* ---- spec 7 timers, vectors 6 and 7 (F3, F4 fixed) --------------------------------- */
static struct timer_list rearm;
static int rearm_runs;
static void rearm_fn(struct timer_list *t)
{
	CHECK(t == &rearm);
	rearm_runs++;
	mod_timer(t, shim_tick + 30);		/* input.c autorepeat re-arms itself */
}

static void legacy_fn(unsigned long d) { (void)d; }

static void t_timers(void)
{
	struct timer_list t;
	int c;

	shim_reset();
	memset(&t, 0, sizeof(t));
	t.expires = 1500;
	t.function = legacy_fn;
	t.data = 0xD00D;
	add_timer(&t);
	c = shim_find("work_queue", 0);
	CHECK(c >= 0 && CALL(c)->a[0] == 2 && CALL(c)->a[1] == (uintptr_t)&t &&
	      CALL(c)->a[2] == (uintptr_t)legacy_fn && CALL(c)->a[3] == 0xD00D &&
	      CALL(c)->a[4] == 500);
	shim_ncalls = 0;
	CHECK_EQ(mod_timer(&t, 1100), 0);
	CHECK(shim_ncalls >= 2 && !strcmp(CALL(0)->fn, "work_cancel") &&
	      CALL(0)->a[0] == 2 && CALL(0)->a[1] == (uintptr_t)&t);
	c = shim_find("work_queue", 0);
	CHECK(c > 0 && CALL(c)->a[1] == (uintptr_t)&t && CALL(c)->a[3] == 0xD00D &&
	      CALL(c)->a[4] == 100);
	CHECK_EQ(t.expires, 1500);		/* mod_timer does not store expires */
	CHECK_EQ(shim_queue_len(NULL), 1);
	CHECK_EQ(del_timer(&t), 1);		/* Linux: 1 = a pending timer was cancelled */
	CHECK_EQ(del_timer(&t), 0);
	CHECK_EQ(shim_queue_len(NULL), 0);

	/* new-style timer re-armed from its own callback, and from an ISR */
	memset(&rearm, 0, sizeof(rearm));
	rearm.function2 = rearm_fn;
	mod_timer(&rearm, shim_tick + 10);
	mod_timer(&rearm, shim_tick + 20);	/* re-arm while pending: one entry */
	CHECK_EQ(shim_queue_len(NULL), 1);
	shim_tick += 25;
	CHECK_EQ(shim_run_queue(NULL), 1);
	CHECK_EQ(rearm_runs, 1);
	CHECK_EQ(shim_queue_len(NULL), 1);
	shim_set_isr(1);
	mod_timer(&rearm, shim_tick + 5);	/* xTaskGetTickCount in ISR fails the shim */
	shim_set_isr(0);
	CHECK_EQ(shim_queue_len(NULL), 1);
	shim_tick += 5;
	CHECK_EQ(shim_run_queue(NULL), 1);
	CHECK_EQ(rearm_runs, 2);
	CHECK_EQ(del_timer(&rearm), 1);
	CHECK_EQ(shim_queue_len(NULL), 0);
}

/* ---- spec 8, vector 10 ------------------------------------------------------------ */
static void t_dma(void)
{
	shim_reset();
	CHECK_EQ(dma_map_single(NULL, (void *)0x80401234u, 33, DMA_TO_DEVICE), 0x00401234u);
	CHECK(shim_ncalls == 1 && !strcmp(CALL(0)->fn, "cache_flush") &&
	      CALL(0)->a[0] == 0x80401234u && CALL(0)->a[1] == 64);
	CHECK_EQ(dma_map_single(NULL, (void *)0xa0400010u, 1, DMA_FROM_DEVICE), 0x00400010u);
	CHECK(!strcmp(CALL(1)->fn, "cache_flush_invalidate") && CALL(1)->a[1] == 32);
	dma_map_single(NULL, (void *)0x80400000u, 64, DMA_BIDIRECTIONAL);
	CHECK(!strcmp(CALL(2)->fn, "cache_flush") && CALL(2)->a[1] == 64);
	dma_unmap_single(NULL, 0x00400000u, 40, DMA_TO_DEVICE);
	CHECK_EQ(shim_ncalls, 3);		/* nothing for TO_DEVICE */
	dma_unmap_single(NULL, 0x00400000u, 40, DMA_FROM_DEVICE);
	CHECK(shim_ncalls == 4 && !strcmp(CALL(3)->fn, "cache_invalidate") &&
	      CALL(3)->a[0] == 0x80400000u && CALL(3)->a[1] == 64);
	dma_unmap_single(NULL, 0x00400000u, 0, DMA_BIDIRECTIONAL);
	CHECK(shim_ncalls == 5 && CALL(4)->a[1] == 0);
}

/* ---- spec 4, vectors 14, 15 ---------------------------------------------------------- */
static void t_sched_shims(void)
{
	uint32_t *desc = calloc(8, sizeof(uint32_t));	/* KSEG-like pool address */

	shim_reset();
	CHECK(desc && (int32_t)(uintptr_t)desc < 0);
	CHECK_EQ(cond_resched(), 0);
	CHECK(shim_ncalls == 3 && !strcmp(CALL(0)->fn, "vTaskPrioritySet") &&
	      CALL(0)->a[0] == 0 && CALL(0)->a[1] == 11 && !strcmp(CALL(1)->fn, "yield") &&
	      !strcmp(CALL(2)->fn, "vTaskPrioritySet") && CALL(2)->a[1] == 21);
	CHECK_EQ(shim_prio, 21);
	shim_ncalls = 0;
	shim_set_isr(1);
	CHECK_EQ(cond_resched(), 0);
	shim_set_isr(0);
	CHECK_EQ(shim_ncalls, 0);

	/* vector 15: from a kthread (slot 0 = its descriptor) */
	vTaskSetThreadLocalStoragePointer(NULL, 0, desc);
	shim_ncalls = 0;
	CHECK_EQ(schedule_timeout(50), 0);
	CHECK(shim_find("vTaskDelay", 0) >= 0 && CALL(shim_find("vTaskDelay", 0))->a[0] == 50);
	shim_timeout_left = 7;
	CHECK_EQ(schedule_timeout(50), 7);
	shim_timeout_left = 0;
	vTaskSetThreadLocalStoragePointer(NULL, 0, NO_STATE);
	shim_ncalls = 0;
	CHECK_EQ(schedule_timeout(50), 50);	/* "no state": yield, timeout returned */
	CHECK(shim_ncalls >= 1 && !strcmp(CALL(shim_ncalls - 1)->fn, "yield"));
	CHECK_EQ(shim_count("vTaskDelay"), 0);
	vTaskSetThreadLocalStoragePointer(NULL, 0, NULL);
}

/* ---- set_task_state (vector 8, F5 fixed) and wake_up_process -------------------------- */
static void t_task_state(void)
{
	struct shim_task *a = shim_task_new("a", NULL, NULL);
	TaskHandle_t h = shim_handle(a);

	shim_reset();
	vTaskSetThreadLocalStoragePointer(NULL, 0, (void *)2);
	vTaskSetThreadLocalStoragePointer(h, 0, (void *)0);
	set_task_state((struct task_struct *)h, 1);
	CHECK(pvTaskGetThreadLocalStoragePointer(h, 0) == (void *)1);
	CHECK(pvTaskGetThreadLocalStoragePointer(NULL, 0) == (void *)2);	/* caller untouched */
	shim_ncalls = 0;
	CHECK_EQ(wake_up_process((struct task_struct *)h), 1);
	CHECK(pvTaskGetThreadLocalStoragePointer(h, 0) == (void *)0);
	CHECK(shim_find("xTaskAbortDelay", 0) >= 0 && shim_find("vTaskResume", 0) >= 0);
	shim_ncalls = 0;
	shim_set_isr(1);
	CHECK_EQ(wake_up_process((struct task_struct *)h), 1);
	shim_set_isr(0);
	CHECK(shim_find("xTaskResumeFromISR", 0) >= 0 && shim_find("vTaskResume", 0) < 0);
	vTaskSetThreadLocalStoragePointer(h, 0, NO_STATE);
	shim_ncalls = 0;
	CHECK_EQ(wake_up_process((struct task_struct *)h), 1);
	CHECK_EQ(shim_ncalls, 0);
	CHECK_EQ(wake_up_process(NULL), 1);
	vTaskSetThreadLocalStoragePointer(NULL, 0, NULL);
}

/* ---- notifier chains (spec 7) ------------------------------------------------------ */
static int order[16], norder;
static int ret_of[8];
static struct notifier_block nbs[6];

static int nb_call(struct notifier_block *nb, unsigned long val, void *v)
{
	int id = (int)(nb - nbs);

	(void)val; (void)v;
	if (norder < 16)
		order[norder++] = id;
	return ret_of[id & 7];
}

static void t_notifier_order(void)
{
	struct blocking_notifier_head h = { { 0, LIST_HEAD_INIT(h.rwsem.wait_list) }, NULL };
	static const int prio[6] = { 0, 5, 0, 10, 5, -3 };
	static const int want[6] = { 3, 1, 4, 0, 2, 5 };	/* equal priorities: FIFO */
	struct notifier_block *nb = nbs;
	struct notifier_block *p;
	int i;

	for (i = 0; i < 6; i++)
		nbs[i] = (struct notifier_block){ nb_call, NULL, prio[i] };
	shim_reset();
	norder = 0;
	CHECK_EQ(blocking_notifier_call_chain(&h, 1, NULL), 0);
	CHECK_EQ(shim_ncalls, 0);		/* empty chain: no lock taken */
	for (i = 0; i < 6; i++)
		CHECK_EQ(blocking_notifier_chain_register(&h, &nb[i]), 0);
	CHECK_EQ(blocking_notifier_chain_register(&h, &nb[1]), 0);	/* double */
	CHECK_EQ(blocking_notifier_chain_register(&h, &nb[5]), 0);	/* double, tail */
	for (i = 0, p = h.head; p && i < 8; p = p->next, i++)
		CHECK(i < 6 && p == &nb[want[i]]);
	CHECK_EQ(i, 6);
	for (i = 0; i < 8; i++)
		ret_of[i] = NOTIFY_OK;
	ret_of[4] = NOTIFY_STOP_MASK | NOTIFY_OK;
	CHECK_EQ(blocking_notifier_call_chain(&h, 7, NULL), NOTIFY_STOP_MASK | NOTIFY_OK);
	CHECK_EQ(norder, 3);
	CHECK(order[0] == 3 && order[1] == 1 && order[2] == 4);
	CHECK_EQ(blocking_notifier_chain_unregister(&h, &nb[2]), 0);
	CHECK_EQ(blocking_notifier_chain_unregister(&h, &nb[2]), -ENOENT);
	CHECK_EQ(h.rwsem.activity, 0);
	CHECK(list_empty(&h.rwsem.wait_list));
	CHECK_EQ(shim_crit_depth(), 0);
}

/* Boot path: the automounter's CONNECT callback mounts the stick and sends
 * MOUNT through the same chain; meanwhile another task registers. */
static struct blocking_notifier_head sys_chain = {
	{ 0, LIST_HEAD_INIT(sys_chain.rwsem.wait_list) }, NULL };
static struct notifier_block nb_late;
static struct shim_task *writer;
static int events[16], nevents;

static void ev(int e)
{
	if (nevents < 16)
		events[nevents++] = e;
}

static int late_cb(struct notifier_block *nb, unsigned long val, void *v)
{
	(void)nb; (void)v;
	ev(300 + (int)val);
	return NOTIFY_OK;
}

static void writer_task(void *arg)
{
	(void)arg;
	ev(1);
	nb_late.notifier_call = late_cb;
	blocking_notifier_chain_register(&sys_chain, &nb_late);
	ev(2);
}

static int automount_cb(struct notifier_block *nb, unsigned long val, void *v)
{
	(void)nb; (void)v;
	ev(100 + (int)val);
	if (val == 1) {			/* CONNECT */
		shim_switch_to(writer);		/* the writer arrives and must wait */
		CHECK_EQ(shim_blocked(), 1);
		blocking_notifier_call_chain(&sys_chain, 2, NULL);	/* MOUNT */
	}
	return NOTIFY_OK;
}

static int loader_cb(struct notifier_block *nb, unsigned long val, void *v)
{
	(void)nb; (void)v;
	ev(200 + (int)val);
	return NOTIFY_OK;
}

static void t_notifier_nested_with_writer(void)
{
	static struct notifier_block a = { automount_cb, NULL, 0 }, b = { loader_cb, NULL, 0 };
	static const int want[] = { 201, 101, 1, 202, 102, 2, 203, 103, 303 };
	int i;

	shim_reset();
	nevents = 0;
	blocking_notifier_chain_register(&sys_chain, &b);
	blocking_notifier_chain_register(&sys_chain, &a);
	writer = shim_task_new("register", writer_task, NULL);
	CHECK_EQ(blocking_notifier_call_chain(&sys_chain, 1, NULL), NOTIFY_OK);
	CHECK_EQ(shim_blocked(), 0);		/* granted when the outer chain ended */
	CHECK_EQ(shim_run_ready(), 1);
	CHECK_EQ(shim_blocked(), 0);
	blocking_notifier_call_chain(&sys_chain, 3, NULL);
	/* the inner MOUNT call ran while the writer waited; the registration
	 * completed after the outer CONNECT call */
	CHECK_EQ(nevents, 9);
	for (i = 0; i < 9 && i < nevents; i++)
		CHECK_EQ(events[i], want[i]);
	CHECK_EQ(sys_chain.rwsem.activity, 0);
	CHECK(list_empty(&sys_chain.rwsem.wait_list));
	CHECK_EQ(shim_crit_depth(), 0);
}

/* ---- rwsem hand-over (spec 7) --------------------------------------------------- */
static struct rw_semaphore sem = { 0, LIST_HEAD_INIT(sem.wait_list) };
static int log_rw[16], nlog_rw;

static void reader(void *arg)
{
	down_read(&sem);
	log_rw[nlog_rw++] = (int)(uintptr_t)arg;
}

static void reader_done(void)
{
	up_read(&sem);
}

static void writer2(void *arg)
{
	down_write(&sem);
	log_rw[nlog_rw++] = (int)(uintptr_t)arg;
	up_write(&sem);
}

static void t_rwsem_handover(void)
{
	struct shim_task *r1 = shim_task_new("r1", reader, (void *)1);
	struct shim_task *r2 = shim_task_new("r2", reader, (void *)2);
	struct shim_task *w = shim_task_new("w", writer2, (void *)9);

	shim_reset();
	nlog_rw = 0;
	down_write(&sem);
	CHECK_EQ(sem.activity, -1);
	CHECK_EQ(down_read_trylock(&sem), 0);
	shim_switch_to(r1);
	shim_switch_to(r2);
	shim_switch_to(w);
	CHECK_EQ(shim_blocked(), 3);
	CHECK_EQ(nlog_rw, 0);
	up_write(&sem);			/* leading readers get it, the writer stays queued */
	CHECK_EQ(sem.activity, 2);
	CHECK_EQ(shim_run_ready(), 2);
	CHECK_EQ(shim_blocked(), 1);
	CHECK(nlog_rw == 2 && log_rw[0] == 1 && log_rw[1] == 2);
	down_read(&sem);		/* a queued writer does not hold back readers */
	CHECK_EQ(sem.activity, 3);
	CHECK_EQ(down_read_trylock(&sem), 0);	/* ... but trylock needs an empty queue */
	CHECK_EQ(down_write_trylock(&sem), 0);
	up_read(&sem);
	reader_done();
	reader_done();			/* last reader out: the writer is granted */
	CHECK_EQ(sem.activity, -1);
	CHECK_EQ(shim_run_ready(), 1);
	CHECK(nlog_rw == 3 && log_rw[2] == 9);
	CHECK_EQ(sem.activity, 0);
	CHECK_EQ(shim_blocked(), 0);
	down_write(&sem);
	downgrade_write(&sem);		/* F2 fixed: the critical section is left */
	CHECK_EQ(sem.activity, 1);
	CHECK_EQ(shim_crit_depth(), 0);
	up_read(&sem);
	CHECK_EQ(sem.activity, 0);
}

/* ---- work items (spec 6): the MSC removal retry on system_freezable_wq ------------- */
static struct delayed_work retry;
static int retry_runs, retry_budget;

static void retry_fn(struct work_struct *w)
{
	CHECK(w == &retry.work);
	retry_runs++;
	if (retry_runs < retry_budget)	/* disk still open: try again in 2000 ticks */
		CHECK(queue_delayed_work_on(1, system_freezable_wq, &retry, 2000));
}

static void t_work_items(void)
{
	struct workqueue_struct *wq = system_freezable_wq;
	uint32_t *o = (uint32_t *)wq;
	int c;

	shim_reset();
	CHECK(wq != NULL);
	if (!wq)
		return;
	memset(&retry, 0, sizeof(retry));
	retry.work.func = retry_fn;
	retry_runs = 0;
	retry_budget = 3;
	CHECK(queue_delayed_work_on(1, wq, &retry, 2000));
	c = shim_find("work_qqueue", 0);
	CHECK(c >= 0 && CALL(c)->a[0] == (uintptr_t)wq && CALL(c)->a[1] == (uintptr_t)&retry &&
	      CALL(c)->a[2] == (uintptr_t)retry_fn && CALL(c)->a[3] == (uintptr_t)&retry &&
	      CALL(c)->a[4] == 2000);
	c = shim_find("xEventGroupSetBits", 0);
	CHECK(c >= 0 && CALL(c)->a[0] == (uintptr_t)g_work_event && CALL(c)->a[1] == o[7]);
	CHECK(retry.work.wq == wq);
	CHECK_EQ(work_busy(&retry.work), 1);
	CHECK(!queue_delayed_work_on(1, wq, &retry, 10));	/* already pending */
	CHECK_EQ(shim_count("work_qqueue"), 1);
	CHECK_EQ(shim_queue_len(wq), 1);
	shim_tick += 1999;
	CHECK_EQ(shim_run_queue(wq), 0);
	shim_tick += 1;
	CHECK_EQ(shim_run_queue(wq), 1);	/* re-queued itself from its own function */
	CHECK_EQ(shim_queue_len(wq), 1);
	shim_tick += 2000;
	CHECK_EQ(shim_run_queue(wq), 1);
	shim_tick += 2000;
	CHECK_EQ(shim_run_queue(wq), 1);
	CHECK_EQ(retry_runs, 3);
	CHECK_EQ(shim_queue_len(wq), 0);
	CHECK_EQ(work_busy(&retry.work), 0);

	/* ISR queueing kicks the event group from the ISR and yields */
	shim_ncalls = 0;
	shim_set_isr(1);
	CHECK(queue_delayed_work_on(1, wq, &retry, 5));
	shim_set_isr(0);
	CHECK(shim_find("xEventGroupSetBitsFromISR", 0) >= 0 && shim_find("yield", 0) >= 0);
	CHECK(mod_delayed_work_on(1, wq, &retry, 77));	/* pending: delay changed */
	CHECK_EQ(retry.work.work.delay, 77);
	CHECK(cancel_delayed_work(&retry));
	CHECK(!cancel_delayed_work_sync(&retry));
	CHECK_EQ(shim_queue_len(wq), 0);
	CHECK(!flush_work(&retry.work));
	CHECK(current_work() == NULL);		/* not a work-queue thread */
	CHECK_EQ(shim_crit_depth(), 0);
}

/* ---- softirqs, tasklets, RCU (spec 5, 7) ---------------------------------------------- */
static int h3_runs, loop_runs, tl_runs, rcu_runs;
static void h3(struct softirq_action *a) { (void)a; h3_runs++; }
static void h_loop(struct softirq_action *a) { (void)a; loop_runs++; raise_softirq(4); }
static void tl_fn(unsigned long d) { CHECK_EQ(d, 0x7777); tl_runs++; }
static void rcu_cb(struct rcu_head *h) { (void)h; rcu_runs++; }

static void t_softirq(void)
{
	static struct tasklet_struct tl, tl_off;
	static struct rcu_head rh;
	unsigned int stats3;
	int c;

	shim_reset();
	CHECK_EQ(softirq_init(), 0);
	CHECK_EQ(rcu_init(), 0);
	open_softirq(3, h3);
	stats3 = softirq_action_stats[3];
	raise_softirq(3);
	CHECK_EQ(h3_runs, 0);
	shim_set_isr(1);
	__do_softirq();				/* interrupt exit */
	shim_set_isr(0);
	CHECK_EQ(h3_runs, 1);
	CHECK_EQ(softirq_action_stats[3], stats3 + 1);

	tasklet_init(&tl, tl_fn, 0x7777);
	tasklet_schedule(&tl);
	tasklet_schedule(&tl);			/* already scheduled: queued once */
	shim_set_isr(1);
	__do_softirq();
	shim_set_isr(0);
	CHECK_EQ(tl_runs, 1);
	tasklet_schedule(&tl);			/* runnable again after it ran */
	tasklet_init(&tl_off, tl_fn, 0x7777);
	tl_off.count.counter = 1;		/* disabled */
	tasklet_schedule(&tl_off);
	call_rcu(&rh, rcu_cb);
	rcu_bh_qs(0);
	shim_set_isr(1);
	__do_softirq();
	__do_softirq();
	shim_set_isr(0);
	CHECK_EQ(tl_runs, 2);
	CHECK_EQ(tl.state & 1, 0);
	CHECK_EQ(tl_off.state & 1, 1);		/* still queued */
	CHECK_EQ(rcu_runs, 1);

	/* budget: a softirq that keeps raising itself runs 10 passes per
	 * interrupt exit, then the bank thread is woken */
	open_softirq(4, h_loop);
	raise_softirq(4);
	shim_ncalls = 0;
	shim_set_isr(1);
	__do_softirq();
	shim_set_isr(0);
	CHECK(loop_runs >= 10 && loop_runs <= 20);
	c = shim_find("xTaskResumeFromISR", 0);
	CHECK(c >= 0 && (TaskHandle_t)CALL(c)->a[0] == softirqd[0]);
	open_softirq(4, NULL);
	tl_off.count.counter = 0;
	shim_set_isr(1);
	__do_softirq();
	__do_softirq();
	shim_set_isr(0);
	CHECK_EQ(tl_runs, 3);
	CHECK_EQ(shim_crit_depth(), 0);
}

static void t_init_hooks(void)
{
	CHECK_EQ(devices_init(), 0);
	CHECK_EQ(buses_init(), 0);
	CHECK_EQ(platform_bus_init(), 0);
	CHECK_EQ(idr_init_cache(), 0);
}

int main(void)
{
	RUN(t_workqueue_init);
	RUN(t_kthread_create);
	RUN(t_spawn_ksoftirqd);
	RUN(t_timers);
	RUN(t_dma);
	RUN(t_sched_shims);
	RUN(t_task_state);
	RUN(t_notifier_order);
	RUN(t_notifier_nested_with_writer);
	RUN(t_rwsem_handover);
	RUN(t_work_items);
	RUN(t_softirq);
	RUN(t_init_hooks);
	TEST_MAIN_END();
}
