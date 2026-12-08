/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libviddrv/ (boot-path.md, devices.md)
 *
 * Portability header for the VF320 boot path of the clean-room libviddrv.
 * Target: the SDK's public headers (declarations only).  Host acceptance
 * tests (CR_HOST_TEST): the same interface types, SDK services declared
 * here and implemented by the tests as mocks.
 */
#ifndef CR_VID_SDK_H
#define CR_VID_SDK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "cr_io.h"

#ifdef CR_HOST_TEST

#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

typedef uint32_t u32;
typedef uintptr_t cr_irqarg_t;

/* hcuapi/dis.h (the parts used here) */
enum DIS_TYPE { DIS_TYPE_SD = 0, DIS_TYPE_HD, DIS_TYPE_UHD };
enum DIS_LAYER { DIS_LAYER_MAIN = 0x1, DIS_LAYER_AUXP = 0x10 };
enum TVTYPE { TV_LINE_720_30 = 7 };
enum DIS_SCALE_ACTIVE_MODE { DIS_SCALE_ACTIVE_IMMEDIATELY,
			     DIS_SCALE_ACTIVE_NEXTFRAME };
struct dis_area { uint16_t x, y, w, h; };
struct dis_tvsys {
	enum DIS_TYPE distype;
	enum DIS_LAYER layer;
	enum TVTYPE tvtype;
	bool progressive;
};
struct dis_zoom {
	enum DIS_TYPE distype;
	enum DIS_LAYER layer;
	struct dis_area src_area;
	struct dis_area dst_area;
	enum DIS_SCALE_ACTIVE_MODE active_mode;
};
struct dis_win_onoff {
	enum DIS_TYPE distype;
	enum DIS_LAYER layer;
	bool on;
};
struct dis_screen_info {
	enum DIS_TYPE distype;
	struct dis_area area;
};
#define DIS_SET_TVSYS		0x80100e00u
#define DIS_GET_TVSYS		0xc0100e01u
#define DIS_SET_ZOOM		0x801c0e02u
#define DIS_SET_WIN_ONOFF	0x800c0e04u
#define DIS_GET_SCREEN_INFO	0xc00c0e0cu
#define DIS_BACKUP_MP		0x20000e16u
#define DIS_FREE_BACKUP_MP	0x20000e17u
#define PQ_START		0x20002500u
struct file { void *f_priv; const void *inode_priv; };
struct file_operations {
	int (*open)(struct file *filep);
	int (*close)(struct file *filep);
	ssize_t (*read)(struct file *filep, char *buf, size_t n);
	ssize_t (*write)(struct file *filep, const char *buf, size_t n);
	long (*seek)(struct file *filep, long off, int whence);
	int (*ioctl)(struct file *filep, int cmd, unsigned long arg);
	int (*poll)(struct file *filep, void *wait, bool setup);
};

/* SDK services (mocked by the tests) */
void hc_clk_enable(int clock);
void *mmz_memalign(int id, size_t alignment, size_t size);
void *memalign(size_t align, size_t size);
void vPortCacheFlush(void *addr, uint32_t len);
int xPortInterruptInstallISR(uint32_t irq, void (*isr)(cr_irqarg_t),
			     cr_irqarg_t arg);
int register_driver(const char *path, const struct file_operations *fops,
		    int mode, void *priv);
int unregister_driver(const char *path);
int open(const char *path, int flags, ...);
int close(int fd);
int usleep(unsigned int us);
void msleep(unsigned int ms);
void udelay(unsigned int us);
typedef int tvtype_e;
int sys_get_sysdata_tvtype(tvtype_e *tvtype);
int fdt_node_probe_by_path(const char *path);
int fdt_get_property_u_32_index(int np, const char *name, int index,
				u32 *out);
int fdt_get_property_string_index(int np, const char *name, int index,
				  const char **out);
void *xSemaphoreCreateMutex(void);
void vSemaphoreDelete(void *m);
int xSemaphoreTake(void *m, unsigned int timeout);
void xSemaphoreGive(void *m);
#define portMAX_DELAY UINT32_MAX
static inline const void *cr_vid_file_priv(struct file *filep)
{
	return filep->inode_priv;
}
int cr_test_printf(const char *fmt, ...);	/* host: logged by the tests */
#define printf cr_test_printf

#else /* target */

#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <freertos/portable/int_handler.h>
#include <nuttx/fs/fs.h>
#include <kernel/ld.h>
#include <kernel/delay.h>
#include <kernel/module.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/drivers/hc_clk_gate.h>
#include <hcuapi/dis.h>
#include <hcuapi/pq.h>
#include <hcuapi/viddec.h>
#include <hcuapi/mmz.h>
#include <hcuapi/sysdata.h>

typedef uint32_t cr_irqarg_t;

static inline void *cr_vid_file_priv(struct file *filep)
{
	return filep->f_inode->i_private;
}

#endif /* CR_HOST_TEST */

/* KSEG1 register addresses of the blocks of boot-path.md section 2 */
#define VID_SYS		0xb8800000u
#define VID_HD		0xb8808000u
#define VID_VC		0xb8809000u
#define VID_SD		0xb8809800u
#define VID_PQ		0xb8836000u

/* vectors use physical addresses; the CPU uses KSEG1 */
static inline uintptr_t vid_kseg1(uint32_t phys)
{
	return (uintptr_t)(phys | 0xa0000000u);
}

#endif /* CR_VID_SDK_H */
