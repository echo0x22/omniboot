/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/liblnx.md
 *
 * Internal header of the clean-room liblnx.  On the target it pulls the
 * SDK's Linux-compat declarations (interface only).  For host acceptance
 * tests (CR_HOST_TEST) it supplies the few type definitions the portable
 * parts (kfifo, sort) need, with the identical layout of the SDK headers.
 */
#ifndef CR_LNX_COMPAT_H
#define CR_LNX_COMPAT_H

#ifdef CR_HOST_TEST
#include <stddef.h>
#include <stdint.h>

typedef unsigned int gfp_t;
typedef int (*cmp_func_t)(const void *a, const void *b);
typedef int (*cmp_r_func_t)(const void *a, const void *b, const void *priv);
typedef void (*swap_func_t)(void *a, void *b, int size);

struct __kfifo {
	unsigned int	in;
	unsigned int	out;
	unsigned int	mask;
	unsigned int	esize;
	void		*data;
};

int __kfifo_alloc(struct __kfifo *fifo, unsigned int size, size_t esize,
		  gfp_t gfp_mask);
void __kfifo_free(struct __kfifo *fifo);
int __kfifo_init(struct __kfifo *fifo, void *buffer, unsigned int size,
		 size_t esize);
unsigned int __kfifo_in(struct __kfifo *fifo, const void *buf,
			unsigned int len);
unsigned int __kfifo_out(struct __kfifo *fifo, void *buf, unsigned int len);
unsigned int __kfifo_out_peek(struct __kfifo *fifo, void *buf,
			      unsigned int len);
unsigned int __kfifo_in_r(struct __kfifo *fifo, const void *buf,
			  unsigned int len, size_t recsize);
unsigned int __kfifo_out_r(struct __kfifo *fifo, void *buf,
			   unsigned int len, size_t recsize);
unsigned int __kfifo_len_r(struct __kfifo *fifo, size_t recsize);
void __kfifo_skip_r(struct __kfifo *fifo, size_t recsize);
unsigned int __kfifo_out_peek_r(struct __kfifo *fifo, void *buf,
				unsigned int len, size_t recsize);
unsigned int __kfifo_max_r(unsigned int len, size_t recsize);

void sort(void *base, size_t num, size_t size, cmp_func_t cmp_func,
	  swap_func_t swap_func);
void sort_r(void *base, size_t num, size_t size, cmp_r_func_t cmp_func,
	    swap_func_t swap_func, const void *priv);

#else /* target */
#include <stdbool.h>
#include <linux/kfifo.h>
#include <linux/sort.h>
#include <linux/interrupt.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#endif

/* Compiler barrier: the kfifo producer/consumer may be an ISR on this UP
 * system, so index updates must not be reordered around the data copy. */
#define lnx_barrier() __asm__ __volatile__("" ::: "memory")

#ifndef CR_HOST_TEST
/* FreeRTOS thread-local slots shared with the SDK work engine (spec 2) */
#define LNX_TLS_STATE	0	/* kthread descriptor or raw task state */
#define LNX_TLS_WORK	1	/* work item being run (SDK work_process) */
#define LNX_TLS_WQMARK	2	/* LNX_NO_STATE on work-queue threads */
#define LNX_NO_STATE	0xFFFFF001u

struct task_struct;
struct completion;

/*
 * Entry points referenced by the SDK kernel (initcall tables, the FreeRTOS
 * port's interrupt exit, drivers/base style init) or exported by the
 * original without a public declaration.  Signatures follow struct
 * mod_init (int (*)(void)) and spec sections 3-7.
 */
int devices_init(void);
int buses_init(void);
int platform_bus_init(void);
int rcu_init(void);
int softirq_init(void);
int spawn_ksoftirqd(void);
int workqueue_init(void);
void __do_softirq(void);
void rcu_bh_qs(int cpu);
void open_softirq_hi(int nr, void (*action)(struct softirq_action *));
void set_task_state(struct task_struct *tsk, long state);
void complete_and_exit(struct completion *comp, long code);
void add_timer(struct timer_list *timer);
bool flush_delayed_work(struct delayed_work *dwork);
int get_config_softirqd_priority(void);
int get_config_softirqd_hi_priority(void);
int get_config_softirqd_resched_priority(void);
int get_config_softirqd_hi_resched_priority(void);
int get_config_softirqd_resched(void);
int get_config_softirqd_hi_resched(void);
int get_config_net_rx_softirq_in_task_only(void);
int get_config_net_tx_softirq_in_task_only(void);
int get_config_tasklet_softirq2_in_task_only(void);
#endif

#endif /* CR_LNX_COMPAT_H */
