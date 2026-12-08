/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libviddrv/chip.md and osal.md
 */
#ifndef CR_VID_CHIP_H
#define CR_VID_CHIP_H

#include <stdint.h>

typedef uint32_t UINT32;

uint32_t hc_sys_get_chip_id(void);
int32_t hc_sys_hd_is_enabled(void);
int hc_sys_ic_get_ddr_info(uint32_t *size_mb, uint32_t *type, uint32_t *mhz);
uint32_t hc_sys_get_cpu_clock(void);
UINT32 get_us_diff(UINT32 start, UINT32 end);

/* internal (spec: "suggested names") */
uint32_t cr_vid_package(void);
int cr_vid_adac_enabled(void);

/* platform hook: the device-tree CPU PLL clock for CPU select 7 on the
 * 1600 family (0 if the node is missing/disabled) */
uint32_t cr_vid_dt_cpu_pll_mhz(void);

#endif
