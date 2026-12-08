// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host models of the FreeRTOS / SDK services used by the RTOS-facing
 * liblnx sources (see lnx_rtos_shim.h).  Test-only.
 *
 * Tasks: every model task is a host thread, but only the one named by
 * `cur` runs (a uniprocessor without preemption).  shim_switch_to() runs a
 * task until it blocks on a semaphore or returns; a blocked task gives the
 * CPU back to the task that switched to it.  xSemaphoreGive() makes the
 * waiter ready; shim_run_ready() runs ready tasks.  A task that would
 * block with nothing else to run is a deadlock: the program reports it and
 * exits with a failure.
 */
#include <pthread.h>
#include <sys/mman.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lnx_rtos_shim.h"
#include "test.h"

struct shim_task {
	char name[32];
	void *tls[5];
	UBaseType_t base;
	void (*fn)(void *);
	void *arg;
	enum { T_CREATED, T_READY, T_RUNNING, T_BLOCKED, T_DONE } state;
	struct shim_sem *wait;
	struct shim_task *resumer;
	int crit;
	int started;
	pthread_t th;
};

static pthread_mutex_t gil = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static struct shim_task main_task = { .base = 21, .state = T_RUNNING };
static struct shim_task *cur = &main_task;
static struct shim_task *tasks[64];
static int ntasks;
static int gil_held;

struct shim_call shim_calls[SHIM_MAX_CALLS];
int shim_ncalls;
TickType_t shim_tick = 1000;
int shim_sched_state = taskSCHEDULER_RUNNING;
int shim_work_cancel_ret, shim_qcancel_ret;
UBaseType_t shim_prio = 21;
volatile UBaseType_t uxInterruptNesting;
EventGroupHandle_t g_work_event = (EventGroupHandle_t)0x8abc0000u;

static void logc(const char *fn, int n, ...)
{
	struct shim_call *c;
	va_list ap;
	int i;

	if (shim_ncalls >= SHIM_MAX_CALLS)
		return;
	c = &shim_calls[shim_ncalls++];
	memset(c, 0, sizeof(*c));
	c->fn = fn;
	va_start(ap, n);
	for (i = 0; i < n && i < 6; i++)
		c->a[i] = va_arg(ap, uintptr_t);
	va_end(ap);
}

#define LOG(fn, ...)	logc(fn, (int)(sizeof((uintptr_t[]){ 0, __VA_ARGS__ }) / sizeof(uintptr_t)) - 1, __VA_ARGS__)
#define LOG0(fn)	logc(fn, 0)
#define U(x)		((uintptr_t)(x))

void shim_reset(void)
{
	shim_ncalls = 0;
	shim_tick = 1000;
	shim_sched_state = taskSCHEDULER_RUNNING;
	shim_work_cancel_ret = 0;
	shim_qcancel_ret = 0;
	shim_prio = 21;
	main_task.base = 21;
	memset(main_task.tls, 0, sizeof(main_task.tls));
	shim_set_isr(0);
}

int shim_find(const char *fn, int from)
{
	int i;

	for (i = from < 0 ? 0 : from; i < shim_ncalls; i++)
		if (!strcmp(shim_calls[i].fn, fn))
			return i;
	return -1;
}

int shim_count(const char *fn)
{
	int i, n = 0;

	for (i = 0; i < shim_ncalls; i++)
		n += !strcmp(shim_calls[i].fn, fn);
	return n;
}

void shim_set_isr(int on)
{
	uxInterruptNesting = on ? 1 : 0;
}

/* ---- cooperative tasks ---------------------------------------------------- */

static void lock_gil(void)
{
	if (!gil_held) {
		pthread_mutex_lock(&gil);
		gil_held = 1;
	}
}

static void wait_turn(struct shim_task *me)
{
	while (cur != me)
		pthread_cond_wait(&cv, &gil);
}

static void *thread_main(void *p)
{
	struct shim_task *me = p;

	pthread_mutex_lock(&gil);
	wait_turn(me);
	me->fn(me->arg);
	me->state = T_DONE;
	CHECK_EQ(me->crit, 0);
	cur = me->resumer;
	pthread_cond_broadcast(&cv);
	pthread_mutex_unlock(&gil);
	return NULL;
}

static struct shim_task *task_alloc(const char *name)
{
	struct shim_task *t = calloc(1, sizeof(*t));

	if (!t || ntasks >= (int)(sizeof(tasks) / sizeof(tasks[0]))) {
		fprintf(stderr, "shim: out of tasks\n");
		exit(2);
	}
	snprintf(t->name, sizeof(t->name), "%s", name ? name : "");
	t->base = 11;
	tasks[ntasks++] = t;
	return t;
}

struct shim_task *shim_task_new(const char *name, void (*fn)(void *), void *arg)
{
	struct shim_task *t = task_alloc(name);

	t->fn = fn;
	t->arg = arg;
	t->state = T_READY;
	return t;
}

TaskHandle_t shim_handle(struct shim_task *t)
{
	return t;
}

void shim_switch_to(struct shim_task *t)
{
	struct shim_task *prev = cur;

	lock_gil();
	t->resumer = prev;
	t->state = T_RUNNING;
	cur = t;
	if (!t->started) {
		t->started = 1;
		pthread_create(&t->th, NULL, thread_main, t);
	}
	pthread_cond_broadcast(&cv);
	wait_turn(prev);
	if (t->state == T_DONE && t->started) {
		pthread_mutex_unlock(&gil);
		pthread_join(t->th, NULL);
		pthread_mutex_lock(&gil);
		t->started = 0;
		t->fn = NULL;
	}
}

int shim_run_ready(void)
{
	int i, ran = 0, again = 1;

	while (again) {
		again = 0;
		for (i = 0; i < ntasks; i++) {
			if (tasks[i]->state == T_READY && tasks[i]->fn) {
				shim_switch_to(tasks[i]);
				ran++;
				again = 1;
			}
		}
	}
	return ran;
}

int shim_blocked(void)
{
	int i, n = 0;

	for (i = 0; i < ntasks; i++)
		n += tasks[i]->state == T_BLOCKED;
	return n;
}

int shim_crit_depth(void)
{
	return cur->crit;
}

/*
 * Allocations of the code under test come from a pool at a KSEG0-like
 * address: liblnx tells a kthread descriptor from a raw task state by the
 * sign of the 32-bit pointer, as on the target (spec 2).  Linked with
 * --wrap=calloc,--wrap=malloc,--wrap=free; the pool is never reused.
 */
#define POOL_BASE	0x90000000u
#define POOL_SIZE	(4u << 20)
static char *pool_next, *pool_end;
void *__real_malloc(size_t n);
void __real_free(void *p);

void *__wrap_malloc(size_t n)
{
	void *p;

	if (!pool_next) {
		p = mmap((void *)POOL_BASE, POOL_SIZE, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
		if (p != (void *)POOL_BASE) {
			fprintf(stderr, "shim: cannot map the pool at %#x\n", POOL_BASE);
			exit(2);
		}
		pool_next = p;
		pool_end = pool_next + POOL_SIZE;
	}
	n = (n + 15) & ~(size_t)15;
	if (!n || n > (size_t)(pool_end - pool_next))
		return NULL;
	p = pool_next;
	pool_next += n;
	return p;
}

void *__wrap_calloc(size_t n, size_t sz)
{
	void *p = sz && n > (size_t)-1 / sz ? NULL : __wrap_malloc(n * sz);

	if (p)
		memset(p, 0, n * sz);
	return p;
}

void __wrap_free(void *p)
{
	if ((char *)p >= (char *)POOL_BASE && (char *)p < (char *)POOL_BASE + POOL_SIZE)
		return;
	__real_free(p);
}

static struct shim_task *task_of(TaskHandle_t h)
{
	return h ? (struct shim_task *)h : cur;
}

/* ---- FreeRTOS -------------------------------------------------------------- */

void vTaskEnterCritical(void)
{
	cur->crit++;
	LOG0("vTaskEnterCritical");
}

void vTaskExitCritical(void)
{
	CHECK(cur->crit > 0);
	cur->crit--;
	LOG0("vTaskExitCritical");
}

UBaseType_t uxPortInterruptSetInterruptMaskFromISR(void)
{
	LOG0("uxPortInterruptSetInterruptMaskFromISR");
	return 0;
}

void vPortInterruptClearInterruptMaskFromISR(UBaseType_t s)
{
	LOG("vPortInterruptClearInterruptMaskFromISR", U(s));
}

void shim_yield(void)
{
	LOG0("yield");
}

BaseType_t xPortIsInISR(void)
{
	return (BaseType_t)uxInterruptNesting;
}

int shim_fail_create;

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE depth,
		       void *param, UBaseType_t prio, TaskHandle_t *handle)
{
	struct shim_task *t;

	if (shim_fail_create) {
		LOG("xTaskCreate", U(fn), U(0), U(depth), U(param), U(prio));
		return 0;
	}
	t = task_alloc(name);
	/* the name is logged as the task's own copy: callers pass stack buffers */
	LOG("xTaskCreate", U(fn), U(t->name), U(depth), U(param), U(prio));
	t->base = prio;
	t->state = T_CREATED;		/* never run: thread bodies are not modelled */
	if (handle)
		*handle = t;
	return pdPASS;
}

void vTaskDelete(TaskHandle_t t)
{
	LOG("vTaskDelete", U(t));
}

void *pvTaskGetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i)
{
	return task_of(t)->tls[i];
}

void vTaskSetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i, void *v)
{
	LOG("vTaskSetThreadLocalStoragePointer", U(t), U(i), U(v));
	task_of(t)->tls[i] = v;
}

BaseType_t xTaskResumeFromISR(TaskHandle_t t)
{
	LOG("xTaskResumeFromISR", U(t));
	return pdFALSE;
}

BaseType_t xTaskAbortDelay(TaskHandle_t t)
{
	LOG("xTaskAbortDelay", U(t));
	CHECK(t != NULL);	/* configASSERT in FreeRTOS */
	return pdPASS;
}

void vTaskResume(TaskHandle_t t)
{
	LOG("vTaskResume", U(t));
}

void vTaskSuspend(TaskHandle_t t)
{
	LOG("vTaskSuspend", U(t));
}

void vTaskSetTimeOutState(TimeOut_t *to)
{
	LOG("vTaskSetTimeOutState", U(to));
	to->entry = shim_tick;
}

void vTaskDelay(TickType_t t)
{
	LOG("vTaskDelay", U(t));
}

TickType_t shim_timeout_left;

BaseType_t xTaskCheckForTimeOut(TimeOut_t *to, TickType_t *left)
{
	LOG("xTaskCheckForTimeOut", U(to), U(*left));
	*left = shim_timeout_left;
	return shim_timeout_left ? pdFALSE : pdTRUE;
}

BaseType_t xTaskGetSchedulerState(void)
{
	return shim_sched_state;
}

UBaseType_t uxTaskBasePriorityGet(TaskHandle_t t)
{
	return t ? task_of(t)->base : shim_prio;
}

UBaseType_t uxTaskPriorityGet(TaskHandle_t t)
{
	return uxTaskBasePriorityGet(t);
}

void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio)
{
	LOG("vTaskPrioritySet", U(t), U(prio));
	if (t)
		task_of(t)->base = prio;
	else
		shim_prio = prio;
}

TickType_t xTaskGetTickCount(void)
{
	CHECK(!uxInterruptNesting);
	return shim_tick;
}

TickType_t xTaskGetTickCountFromISR(void)
{
	return shim_tick;
}

SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *buf)
{
	buf->count = 0;
	buf->deleted = 0;
	return buf;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
	int i;

	CHECK(!s->deleted);
	LOG("xSemaphoreGive", U(s));
	s->count = 1;
	for (i = 0; i < ntasks; i++)
		if (tasks[i]->state == T_BLOCKED && tasks[i]->wait == s)
			tasks[i]->state = T_READY;
	return pdTRUE;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
	struct shim_task *me = cur;

	CHECK(!s->deleted);
	LOG("xSemaphoreTake", U(s), U(wait));
	while (!s->count) {
		if (me == &main_task) {
			printf("  FAIL deadlock: the test's main task would block\n");
			fflush(stdout);
			exit(1);
		}
		CHECK_EQ(me->crit, 0);	/* never sleep inside a critical section */
		me->state = T_BLOCKED;
		me->wait = s;
		cur = me->resumer;
		pthread_cond_broadcast(&cv);
		wait_turn(me);
		me->state = T_RUNNING;
		me->wait = NULL;
	}
	s->count = 0;
	return pdTRUE;
}

void vSemaphoreDelete(SemaphoreHandle_t s)
{
	s->deleted = 1;
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits)
{
	CHECK(!uxInterruptNesting);
	LOG("xEventGroupSetBits", U(g), U(bits));
	return bits;
}

BaseType_t xEventGroupSetBitsFromISR(EventGroupHandle_t g, EventBits_t bits, BaseType_t *woken)
{
	LOG("xEventGroupSetBitsFromISR", U(g), U(bits));
	*woken = pdTRUE;
	return pdPASS;
}

/* ---- SDK kernel ------------------------------------------------------------- */

void init_completion(struct completion *c)
{
	LOG("init_completion", U(c));
	c->done = 0;
}

void complete(struct completion *c)
{
	LOG("complete", U(c));
	c->done++;
}

void wait_for_completion(struct completion *c)
{
	LOG("wait_for_completion", U(c));
}

void cache_flush(void *addr, uint32_t len)
{
	LOG("cache_flush", U(addr), U(len));
}

void cache_invalidate(void *addr, uint32_t len)
{
	LOG("cache_invalidate", U(addr), U(len));
}

void cache_flush_invalidate(void *addr, uint32_t len)
{
	LOG("cache_flush_invalidate", U(addr), U(len));
}

void __assert_func(const char *file, int line, const char *fn, const char *expr)
{
	LOG("__assert_func", U(file), U(line), U(fn), U(expr));
	CHECK(!"__assert_func reached");
}

/* Thread bodies are not modelled: shim_run_queue() plays the engine. */
void work_process(struct kwork_wqueue_s *q, int wndx, const EventBits_t waitbit)
{
	CHECK(!"work_process called");
}

int get_config_sched_lnxworkstacksize(void)
{
	return 0x1000;		/* the VF320 loader's CONFIG_SCHED_LNXWORKSTACKSIZE */
}

/* ---- work engine: list handling as the SDK work_qqueue/work_qcancel ---------- */

static dq_queue_t hp_queue;

static void dq_rem(dq_entry_t *e, dq_queue_t *q)
{
	if (e->blink)
		e->blink->flink = e->flink;
	else
		q->head = e->flink;
	if (e->flink)
		e->flink->blink = e->blink;
	else
		q->tail = e->blink;
	e->flink = e->blink = NULL;
}

static void dq_addlast(dq_entry_t *e, dq_queue_t *q)
{
	e->flink = NULL;
	e->blink = q->tail;
	if (q->tail)
		q->tail->flink = e;
	else
		q->head = e;
	q->tail = e;
}

static void qqueue(dq_queue_t *q, struct work_s *w, worker_t fn, void *arg, clock_t_sdk delay)
{
	if (w->worker && !w->doing)
		dq_rem(&w->dq, q);
	w->worker = fn;
	w->arg = arg;
	w->delay = delay;
	w->doing = false;
	w->qtime = shim_tick;
	dq_addlast(&w->dq, q);
}

static int qcancel(dq_queue_t *q, struct work_s *w)
{
	if (w->worker && !w->doing) {
		dq_rem(&w->dq, q);
		w->worker = NULL;
		return 0;
	}
	return -ENOENT;
}

void work_qqueue(struct kwork_wqueue_s *q, struct work_s *w, worker_t fn, void *arg,
		 clock_t_sdk delay)
{
	LOG("work_qqueue", U(q), U(w), U(fn), U(arg), U(delay));
	qqueue((dq_queue_t *)q, w, fn, arg, delay);
}

int work_qcancel(struct kwork_wqueue_s *q, struct work_s *w)
{
	LOG("work_qcancel", U(q), U(w));
	return qcancel((dq_queue_t *)q, w);
}

int work_queue(int qid, struct work_s *w, worker_t fn, void *arg, clock_t_sdk delay)
{
	LOG("work_queue", U(qid), U(w), U(fn), U(arg), U(delay));
	CHECK_EQ(qid, HPWORK);
	qqueue(&hp_queue, w, fn, arg, delay);
	return 0;
}

int work_cancel(int qid, struct work_s *w)
{
	LOG("work_cancel", U(qid), U(w));
	CHECK_EQ(qid, HPWORK);
	return qcancel(&hp_queue, w);
}

/* One pass of the engine over a queue at shim_tick, as the SDK's
 * work_process: due items are unlinked and marked idle before they run. */
int shim_run_queue(void *queue)
{
	dq_queue_t *q = queue ? queue : &hp_queue;
	dq_entry_t *e;
	struct work_s *w;
	worker_t fn;
	int ran = 0;

	for (e = q->head; e && ran < 1000; ) {
		w = (struct work_s *)e;
		if ((clock_t_sdk)(shim_tick - w->qtime) >= w->delay) {
			dq_rem(e, q);
			fn = w->worker;
			if (fn) {
				w->doing = true;
				w->worker = NULL;
				fn(w->arg);
				if (w->doing)
					complete(&w->done);
				w->doing = false;
				ran++;
			}
			e = q->head;
		} else {
			e = e->flink;
		}
	}
	return ran;
}

int shim_queue_len(void *queue)
{
	dq_queue_t *q = queue ? queue : &hp_queue;
	dq_entry_t *e;
	int n = 0;

	for (e = q->head; e && n < 1000; e = e->flink)
		n++;
	return n;
}
