/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host shim for the RTOS-facing liblnx sources (test_lnx_rtos).
 *
 * Supplies the FreeRTOS, nuttx work-queue and Linux-compat declarations
 * that liblnx/src/{sched_kthread,softirq_rcu,workqueue,timer_dma_init,
 * rwsem_notifier}.c include on the target, with the field order of the
 * SDK headers (interface facts as specs/liblnx.md section 2-7 state them).
 * The build generates one-line forwarding headers (freertos/task.h, ...)
 * that include this file.  Must be built as a 32-bit program: liblnx
 * treats pointers as 32-bit KSEG addresses.
 *
 * The services are models: tasks are cooperative and run one at a time
 * (a uniprocessor), blocking semaphores switch to the task that resumed
 * the blocked one, everything else is recorded in a call log.
 */
#ifndef CR_LNX_RTOS_SHIM_H
#define CR_LNX_RTOS_SHIM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <errno.h>

_Static_assert(sizeof(void *) == 4, "test_lnx_rtos must be a 32-bit build");

/* ---- FreeRTOS ---------------------------------------------------------- */
typedef void *TaskHandle_t;
typedef uint32_t TickType_t;
typedef unsigned long UBaseType_t;
typedef long BaseType_t;
typedef void (*TaskFunction_t)(void *);
#define configSTACK_DEPTH_TYPE	uint32_t	/* SDK FreeRTOSConfig.h */
#define pdFALSE			0
#define pdTRUE			1
#define pdPASS			1
#define portMAX_DELAY		0xffffffffu
#define taskSCHEDULER_SUSPENDED		0
#define taskSCHEDULER_NOT_STARTED	1
#define taskSCHEDULER_RUNNING		2

typedef struct { BaseType_t overflow; TickType_t entry; } TimeOut_t;

extern volatile UBaseType_t uxInterruptNesting;
void vTaskEnterCritical(void);
void vTaskExitCritical(void);
#define taskENTER_CRITICAL()	do { if (!uxInterruptNesting) vTaskEnterCritical(); } while (0)
#define taskEXIT_CRITICAL()	do { if (!uxInterruptNesting) vTaskExitCritical(); } while (0)
UBaseType_t uxPortInterruptSetInterruptMaskFromISR(void);
void vPortInterruptClearInterruptMaskFromISR(UBaseType_t s);
#define taskENTER_CRITICAL_FROM_ISR()	uxPortInterruptSetInterruptMaskFromISR()
#define taskEXIT_CRITICAL_FROM_ISR(s)	vPortInterruptClearInterruptMaskFromISR(s)
void shim_yield(void);
#define portYIELD()		shim_yield()
BaseType_t xPortIsInISR(void);

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE depth,
		       void *param, UBaseType_t prio, TaskHandle_t *handle);
void vTaskDelete(TaskHandle_t t);
void *pvTaskGetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i);
void vTaskSetThreadLocalStoragePointer(TaskHandle_t t, BaseType_t i, void *v);
BaseType_t xTaskResumeFromISR(TaskHandle_t t);
BaseType_t xTaskAbortDelay(TaskHandle_t t);
void vTaskResume(TaskHandle_t t);
void vTaskSuspend(TaskHandle_t t);
void vTaskSetTimeOutState(TimeOut_t *to);
void vTaskDelay(TickType_t t);
BaseType_t xTaskCheckForTimeOut(TimeOut_t *to, TickType_t *left);
BaseType_t xTaskGetSchedulerState(void);
UBaseType_t uxTaskBasePriorityGet(TaskHandle_t t);
UBaseType_t uxTaskPriorityGet(TaskHandle_t t);
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t prio);
TickType_t xTaskGetTickCount(void);
TickType_t xTaskGetTickCountFromISR(void);

struct shim_sem { int count; int deleted; };
typedef struct shim_sem StaticSemaphore_t;
typedef struct shim_sem *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *buf);
BaseType_t xSemaphoreGive(SemaphoreHandle_t s);
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait);
void vSemaphoreDelete(SemaphoreHandle_t s);

typedef void *EventGroupHandle_t;
typedef uint32_t EventBits_t;
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t bits);
BaseType_t xEventGroupSetBitsFromISR(EventGroupHandle_t g, EventBits_t bits, BaseType_t *woken);

/* ---- SDK kernel ------------------------------------------------------- */
struct completion { volatile int done; int pad[2]; };
void init_completion(struct completion *c);
void complete(struct completion *c);
void wait_for_completion(struct completion *c);
void cache_flush(void *addr, uint32_t len);
void cache_invalidate(void *addr, uint32_t len);
void cache_flush_invalidate(void *addr, uint32_t len);
void __assert_func(const char *file, int line, const char *fn, const char *expr);

/* ---- nuttx work queues (field order of nuttx/wqueue.h) ----------------- */
#ifndef FAR
#define FAR
#endif
typedef struct dq_entry_s { struct dq_entry_s *flink, *blink; } dq_entry_t;
typedef struct dq_queue_s { dq_entry_t *head, *tail; } dq_queue_t;
typedef void (*worker_t)(void *arg);
typedef unsigned long clock_t_sdk;
struct work_s {
	struct dq_entry_s dq;
	worker_t worker;
	void *arg;
	clock_t_sdk qtime;
	clock_t_sdk delay;
	bool doing;
	struct completion done;
};
struct kworker_s {
	TaskHandle_t pid;
	volatile bool busy;
	struct completion completion;
};
struct kwork_wqueue_s;
#define HPWORK	2
void work_qqueue(struct kwork_wqueue_s *q, struct work_s *w, worker_t fn, void *arg,
		 clock_t_sdk delay);
int work_qcancel(struct kwork_wqueue_s *q, struct work_s *w);
int work_queue(int qid, struct work_s *w, worker_t fn, void *arg, clock_t_sdk delay);
int work_cancel(int qid, struct work_s *w);
#define clock_t clock_t_sdk

/* ---- Linux compatibility --------------------------------------------- */
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD_INIT(n) { &(n), &(n) }
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l; l->prev = l; }
static inline int list_empty(const struct list_head *h) { return h->next == h; }
static inline void list_add_tail(struct list_head *n, struct list_head *h)
{
	n->prev = h->prev; n->next = h; h->prev->next = n; h->prev = n;
}
static inline void list_del(struct list_head *e)
{
	e->prev->next = e->next; e->next->prev = e->prev;
	e->next = (void *)0xDEAD0100; e->prev = (void *)0xDEAD0200;
}
#define container_of(p, t, m)	((t *)((char *)(p) - offsetof(t, m)))
#define list_first_entry(h, t, m)	container_of((h)->next, t, m)

typedef struct { volatile int counter; } atomic_t;
#define atomic_read(v)	((v)->counter)

struct task_struct;
#define TASK_RUNNING		0
#define TASK_INTERRUPTIBLE	1
#define TASK_UNINTERRUPTIBLE	2
#define MAX_SCHEDULE_TIMEOUT	portMAX_DELAY
void schedule(void);
int cond_resched(void);
void set_current_state(long state_value);
signed long schedule_timeout(signed long timeout);
int wake_up_process(struct task_struct *tsk);
struct task_struct *__kthread_create_on_node(int (*threadfn)(void *data), int stacksz,
					     unsigned long prio, const char *const name,
					     void *data);
struct task_struct *kthread_create_on_node(int (*threadfn)(void *data), void *data,
					   const char namefmt[], ...);
int kthread_stop(struct task_struct *k);
bool kthread_should_stop(void);

struct rw_semaphore { signed int activity; struct list_head wait_list; };
void down_read(struct rw_semaphore *s);
int down_read_trylock(struct rw_semaphore *s);
void down_write(struct rw_semaphore *s);
int down_write_trylock(struct rw_semaphore *s);
void up_read(struct rw_semaphore *s);
void up_write(struct rw_semaphore *s);
void downgrade_write(struct rw_semaphore *s);

struct notifier_block;
typedef int (*notifier_fn_t)(struct notifier_block *nb, unsigned long action, void *data);
struct notifier_block { notifier_fn_t notifier_call; struct notifier_block *next; int priority; };
struct atomic_notifier_head { struct notifier_block *head; };
struct blocking_notifier_head { struct rw_semaphore rwsem; struct notifier_block *head; };
#define NOTIFY_DONE		0x0000
#define NOTIFY_OK		0x0001
#define NOTIFY_STOP_MASK	0x8000
int atomic_notifier_chain_register(struct atomic_notifier_head *nh, struct notifier_block *nb);
int blocking_notifier_chain_register(struct blocking_notifier_head *nh, struct notifier_block *nb);
int atomic_notifier_chain_unregister(struct atomic_notifier_head *nh, struct notifier_block *nb);
int blocking_notifier_chain_unregister(struct blocking_notifier_head *nh, struct notifier_block *nb);
int atomic_notifier_call_chain(struct atomic_notifier_head *nh, unsigned long val, void *v);
int blocking_notifier_call_chain(struct blocking_notifier_head *nh, unsigned long val, void *v);

struct work_struct;
typedef void (*work_func_t)(struct work_struct *work);
struct work_struct { struct work_s work; work_func_t func; struct workqueue_struct *wq; };
struct delayed_work { struct work_struct work; };
struct workqueue_struct;
extern struct workqueue_struct *system_wq, *system_highpri_wq, *system_long_wq,
	*system_unbound_wq, *system_freezable_wq, *system_power_efficient_wq,
	*system_freezable_power_efficient_wq;
struct workqueue_struct *alloc_workqueue(const char *fmt, unsigned int flags, int max_active, ...);
void destroy_workqueue(struct workqueue_struct *wq);
bool queue_work_on(int cpu, struct workqueue_struct *wq, struct work_struct *work);
bool queue_work_node(int node, struct workqueue_struct *wq, struct work_struct *work);
bool queue_delayed_work_on(int cpu, struct workqueue_struct *wq, struct delayed_work *dwork,
			   unsigned long delay);
bool mod_delayed_work_on(int cpu, struct workqueue_struct *wq, struct delayed_work *dwork,
			 unsigned long delay);
void flush_workqueue(struct workqueue_struct *wq);
void drain_workqueue(struct workqueue_struct *wq);
bool flush_work(struct work_struct *work);
bool cancel_work_sync(struct work_struct *work);
bool cancel_delayed_work(struct delayed_work *dwork);
bool cancel_delayed_work_sync(struct delayed_work *dwork);
struct work_struct *current_work(void);
unsigned int work_busy(struct work_struct *work);

struct timer_list {
	struct work_s work;
	unsigned long expires;
	void (*function2)(struct timer_list *);
	void (*function)(unsigned long);
	unsigned long data;
};
int del_timer(struct timer_list *timer);
int mod_timer(struct timer_list *timer, unsigned long expires);

struct device;
typedef uint32_t dma_addr_t;
enum dma_data_direction { DMA_BIDIRECTIONAL = 0, DMA_TO_DEVICE = 1, DMA_FROM_DEVICE = 2,
			  DMA_NONE = 3 };
dma_addr_t dma_map_single(struct device *dev, void *vaddr, size_t len,
			  enum dma_data_direction dir);
void dma_unmap_single(struct device *dev, dma_addr_t addr, size_t len,
		      enum dma_data_direction dir);

#define NR_SOFTIRQS		11
#define TASKLET_STATE_SCHED	0
struct softirq_action { void (*action)(struct softirq_action *); };
struct tasklet_struct {
	struct tasklet_struct *next;
	unsigned long state;
	atomic_t count;
	bool use_callback;
	union {
		void (*func)(unsigned long data);
		void (*callback)(struct tasklet_struct *t);
	};
	unsigned long data;
};
void open_softirq(int nr, void (*action)(struct softirq_action *));
void raise_softirq_irqoff(unsigned int nr);
void raise_softirq(unsigned int nr);
int softirqd_set_priority(int priority, bool is_softirq_hi);
int softirqd_set_resched_priority(int priority, bool is_softirq_hi);
void tasklet_schedule(struct tasklet_struct *t);
void tasklet_schedule2(struct tasklet_struct *t);
void tasklet_hi_schedule(struct tasklet_struct *t);
void tasklet_setup(struct tasklet_struct *t, void (*callback)(struct tasklet_struct *));
void tasklet_kill(struct tasklet_struct *t);
void tasklet_init(struct tasklet_struct *t, void (*func)(unsigned long), unsigned long data);

#define rcu_head callback_head
struct callback_head { struct callback_head *next; void (*func)(struct callback_head *head); };
void call_rcu(struct rcu_head *head, void (*func)(struct rcu_head *head));

/* ---- test-side model controls (lnx_rtos_shim.c) ---------------------- */
#define SHIM_MAX_CALLS	256
struct shim_call { const char *fn; uintptr_t a[6]; };
extern struct shim_call shim_calls[SHIM_MAX_CALLS];
extern int shim_ncalls;
extern TickType_t shim_tick;
extern int shim_sched_state, shim_work_cancel_ret, shim_qcancel_ret;
extern UBaseType_t shim_prio;		/* base priority of the current task */
extern EventGroupHandle_t g_work_event;

struct shim_task;
void shim_reset(void);
int shim_find(const char *fn, int from);	/* index of the next call to fn, or -1 */
int shim_count(const char *fn);
struct shim_task *shim_task_new(const char *name, void (*fn)(void *), void *arg);
void shim_switch_to(struct shim_task *t);	/* run t until it blocks or ends */
int shim_run_ready(void);			/* run every ready task; returns how many ran */
int shim_blocked(void);				/* tasks still blocked */
int shim_crit_depth(void);			/* current task's critical nesting */
TaskHandle_t shim_handle(struct shim_task *t);
void shim_set_isr(int on);
int shim_run_queue(void *queue);		/* NULL: the HPWORK queue */
int shim_queue_len(void *queue);
extern int shim_fail_create;
extern TickType_t shim_timeout_left;

#endif /* CR_LNX_RTOS_SHIM_H */
