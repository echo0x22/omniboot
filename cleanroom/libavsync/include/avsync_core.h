/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libavsync.md
 *
 * Internal header.  On the target the public interface comes from the
 * SDK header hcuapi/avsync.h; host tests (CR_HOST_TEST) get the same
 * enumerations here.  The ioctl numbers are the values listed in the spec
 * (section 6); the target build checks them against the SDK macros.
 */
#ifndef CR_AVSYNC_CORE_H
#define CR_AVSYNC_CORE_H

#include <stdint.h>

#ifdef CR_HOST_TEST
enum AVSYNC_STCID { AVSYNC_STCID_0, AVSYNC_STCID_1 };
enum AVSYNC_STATUS { AVSYNC_NORMAL, AVSYNC_DROP, AVSYNC_HOLD,
		     AVSYNC_INVALID };

uint32_t avsync_get_stc_tick(enum AVSYNC_STCID id);
uint32_t avsync_get_stc_ms(enum AVSYNC_STCID id);
void avsync_set_stc_tick(enum AVSYNC_STCID id, uint32_t tick);
void avsync_set_stc_ms(enum AVSYNC_STCID id, uint32_t ms);
void avsync_set_stc_divisor(enum AVSYNC_STCID id, uint16_t div);
uint32_t avsync_ms_to_stc_tick(enum AVSYNC_STCID id, uint32_t ms);
uint32_t avsync_stc_tick_to_ms(enum AVSYNC_STCID id, uint32_t tick);
void avsync_audio_update_stc(enum AVSYNC_STCID id, uint32_t audio_tick);
void avsync_video_update_stc(enum AVSYNC_STCID id, uint32_t tick);
enum AVSYNC_STATUS avsync_audio_sync_check(enum AVSYNC_STCID id,
					   uint32_t tick);
uint32_t avsync_get_video_delay_ms(enum AVSYNC_STCID id);
void avsync_set_video_delay_ms(enum AVSYNC_STCID id, uint32_t delay);
void avsync_pause_stc(enum AVSYNC_STCID id, int pause);
#else
#include <hcuapi/avsync.h>
#endif

/* exported but not declared by the SDK header (spec section 2) */
int avsync_set_stc_rate(enum AVSYNC_STCID id, float rate);
int avsync_get_stc_rate(enum AVSYNC_STCID id, float *rate);
int avsync_driver_init(void);
int avsync_driver_exit(void);

/* shared by the device nodes (avsync_dev.c) */
int cr_avsync_ioctl(enum AVSYNC_STCID id, unsigned int cmd,
		    unsigned long arg);

/* spec section 6 */
#define CR_AVSYNC_GET_STC			0x40040200u
#define CR_AVSYNC_GET_STC_MS			0x40040201u
#define CR_AVSYNC_SET_STC			0x20000202u
#define CR_AVSYNC_SET_STC_MS			0x20000203u
#define CR_AVSYNC_SET_AUD_UPDATE_THRESH		0x20000204u
#define CR_AVSYNC_SET_AUD_UPDATE_DELAY_THRESH	0x20000205u
#define CR_AVSYNC_SET_AUD_SYNC_THRESH		0x20000206u
#define CR_AVSYNC_SET_AUD_SYNC_STC_VALID_THRESH	0x20000207u
#define CR_AVSYNC_SET_AUD_SYNC_DELAY_THRESH	0x20000208u
#define CR_AVSYNC_ENABLE_AUD_HOLD		0x20000209u
#define CR_AVSYNC_SET_VID_UPDATE_THRESH		0x2000020au
#define CR_AVSYNC_GET_AUD_SYNC_THRESH		0x4004020bu
#define CR_AVSYNC_PAUSE_STC			0x2000020cu
#define CR_AVSYNC_SET_STC_RATE			0x8004020du
#define CR_AVSYNC_GET_STC_RATE			0x4004020eu
#define CR_AVSYNC_SET_VIDEO_DELAY_MS		0x2000020fu
#define CR_AVSYNC_GET_VIDEO_DELAY_MS		0x40040210u

#ifdef CR_HOST_TEST
extern uintptr_t cr_avsync_test_base;	/* stands in for &SND0 */
#endif

#endif /* CR_AVSYNC_CORE_H */
