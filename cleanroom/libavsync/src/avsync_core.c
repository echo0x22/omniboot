// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libavsync.md
 *
 * System time clock (STC) service: two 45 kHz counters in the audio
 * controller block (SND0 + 0xb0..0xbc), conversions, audio/video clock
 * updates, audio timestamp classification and the per-STC ioctl handler.
 */
#include <string.h>
#include "cr_io.h"
#include "avsync_core.h"

#define TICKS_PER_MS		45u
#define NO_TIMESTAMP		0xffffffffu

#define STC_CTRL		0xb0	/* STC0 divisor (15:0), pause bits */
#define STC0_COUNT		0xb4
#define STC1_DIV		0xb8
#define STC1_COUNT		0xbc
#define STC0_PAUSE_BIT		(1u << 16)
#define STC1_PAUSE_BIT		(1u << 17)

#ifdef CR_HOST_TEST
uintptr_t cr_avsync_test_base;
#define SND_BASE()		cr_avsync_test_base
#else
#include <kernel/ld.h>
#define SND_BASE()		((uintptr_t)&SND0)
#endif

struct stc_state {
	uint32_t aud_update_thresh;
	uint32_t aud_update_delay;
	uint32_t vid_update_thresh;
	uint32_t aud_sync_thresh;
	uint32_t aud_sync_valid_thresh;
	uint32_t aud_sync_delay;
	uint32_t aud_hold;
	uint32_t video_delay_ms;	/* milliseconds, not ticks */
};

#define STC_DEFAULTS {						\
	.aud_update_thresh = 2 * TICKS_PER_MS,			\
	.aud_update_delay = 0,					\
	.vid_update_thresh = 100 * TICKS_PER_MS,		\
	.aud_sync_thresh = 180 * TICKS_PER_MS,			\
	.aud_sync_valid_thresh = 120000u * TICKS_PER_MS,	\
	.aud_sync_delay = 0,					\
	.aud_hold = 1,						\
	.video_delay_ms = 0,					\
}

static struct stc_state stc[2] = { STC_DEFAULTS, STC_DEFAULTS };

static int valid_id(enum AVSYNC_STCID id)
{
	return (unsigned int)id <= 1;
}

static uintptr_t count_reg(enum AVSYNC_STCID id)
{
	return SND_BASE() + (id == AVSYNC_STCID_0 ? STC0_COUNT : STC1_COUNT);
}

/* rate/pause helpers: every non-zero id selects STC1 (spec section 5) */
static uintptr_t div_reg_any(enum AVSYNC_STCID id)
{
	return SND_BASE() + (id == AVSYNC_STCID_0 ? STC_CTRL : STC1_DIV);
}

uint32_t avsync_get_stc_tick(enum AVSYNC_STCID id)
{
	if (!valid_id(id))
		return 0;
	return cr_rd32(count_reg(id));
}

uint32_t avsync_get_stc_ms(enum AVSYNC_STCID id)
{
	if (!valid_id(id))
		return 0;
	return cr_rd32(count_reg(id)) / TICKS_PER_MS;
}

void avsync_set_stc_tick(enum AVSYNC_STCID id, uint32_t tick)
{
	if (valid_id(id))
		cr_wr32(count_reg(id), tick);
}

void avsync_set_stc_ms(enum AVSYNC_STCID id, uint32_t ms)
{
	avsync_set_stc_tick(id, ms * TICKS_PER_MS);
}

void avsync_set_stc_divisor(enum AVSYNC_STCID id, uint16_t div)
{
	if (valid_id(id))
		cr_wr16(div_reg_any(id), div);
}

uint32_t avsync_ms_to_stc_tick(enum AVSYNC_STCID id, uint32_t ms)
{
	(void)id;
	return ms * TICKS_PER_MS;
}

uint32_t avsync_stc_tick_to_ms(enum AVSYNC_STCID id, uint32_t tick)
{
	(void)id;
	if (tick == NO_TIMESTAMP)
		return 0;
	return tick / TICKS_PER_MS;
}

static void update_stc(enum AVSYNC_STCID id, uint32_t target,
		       uint32_t thresh)
{
	uint32_t now = cr_rd32(count_reg(id));
	uint32_t diff = now > target ? now - target : target - now;

	if (diff >= thresh)
		cr_wr32(count_reg(id), target);
}

void avsync_audio_update_stc(enum AVSYNC_STCID id, uint32_t audio_tick)
{
	struct stc_state *s;
	uint32_t eff;

	if (!valid_id(id))
		return;
	s = &stc[id];
	eff = audio_tick > s->aud_update_delay ?
	      audio_tick - s->aud_update_delay : 0;
	update_stc(id, eff, s->aud_update_thresh);
}

void avsync_video_update_stc(enum AVSYNC_STCID id, uint32_t tick)
{
	if (!valid_id(id))
		return;
	update_stc(id, tick, stc[id].vid_update_thresh);
}

enum AVSYNC_STATUS avsync_audio_sync_check(enum AVSYNC_STCID id,
					   uint32_t tick)
{
	const struct stc_state *s;
	int32_t now, v_hi, v_lo, t_hi, t_lo;

	if (!valid_id(id))
		return AVSYNC_INVALID;
	s = &stc[id];
	now = (int32_t)(cr_rd32(count_reg(id)) + s->aud_sync_delay);
	v_hi = (int32_t)(tick + s->aud_sync_valid_thresh);
	v_lo = (int32_t)(tick - s->aud_sync_valid_thresh);
	t_hi = (int32_t)(tick + s->aud_sync_thresh);
	t_lo = (int32_t)(tick - s->aud_sync_thresh);

	if (v_hi < now || now < v_lo)
		return AVSYNC_INVALID;
	if (t_hi < now)
		return AVSYNC_DROP;		/* audio late */
	if (now < t_lo)
		return s->aud_hold ? AVSYNC_HOLD : AVSYNC_NORMAL;
	return AVSYNC_NORMAL;
}

void avsync_pause_stc(enum AVSYNC_STCID id, int pause)
{
	uintptr_t a = SND_BASE() + STC_CTRL;
	uint32_t bit = id == AVSYNC_STCID_0 ? STC0_PAUSE_BIT : STC1_PAUSE_BIT;
	uint32_t v = cr_rd32(a);

	/* the caller's low bit is written unchanged (polarity open) */
	v = (pause & 1) ? (v | bit) : (v & ~bit);
	cr_wr32(a, v);
}

int avsync_set_stc_rate(enum AVSYNC_STCID id, float rate)
{
	int32_t q;

	if (rate > 3.0f || rate <= 0.0f)
		return -1;
	q = (int32_t)(300.0f / rate);	/* truncation toward zero */
	cr_wr16(div_reg_any(id), (uint16_t)(q - 1));
	return 0;
}

int avsync_get_stc_rate(enum AVSYNC_STCID id, float *rate)
{
	uint16_t div;

	if (!rate)
		return 0;
	div = cr_rd16(div_reg_any(id));
	/* integer quotient, as the spec requires for compatibility */
	*rate = (float)(300u / ((uint32_t)div + 1u));
	return 0;
}

uint32_t avsync_get_video_delay_ms(enum AVSYNC_STCID id)
{
	return valid_id(id) ? stc[id].video_delay_ms : 0;
}

void avsync_set_video_delay_ms(enum AVSYNC_STCID id, uint32_t delay)
{
	if (valid_id(id))
		stc[id].video_delay_ms = delay;
}

static void put_bytes(unsigned long arg, uint32_t v)
{
	memcpy((void *)arg, &v, sizeof(v));	/* arg may be unaligned */
}

int cr_avsync_ioctl(enum AVSYNC_STCID id, unsigned int cmd,
		    unsigned long arg)
{
	struct stc_state *s = &stc[id ? 1 : 0];
	uint32_t ms = (uint32_t)arg;
	float rate;

	switch (cmd) {
	case CR_AVSYNC_GET_STC:
		put_bytes(arg, avsync_get_stc_tick(id));
		return 0;
	case CR_AVSYNC_GET_STC_MS:
		put_bytes(arg, avsync_get_stc_ms(id));
		return 0;
	case CR_AVSYNC_SET_STC:
		avsync_set_stc_tick(id, (uint32_t)arg);
		return 0;
	case CR_AVSYNC_SET_STC_MS:
		avsync_set_stc_ms(id, (uint32_t)arg);
		return 0;
	case CR_AVSYNC_SET_AUD_UPDATE_THRESH:
		s->aud_update_thresh = ms * TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_SET_AUD_UPDATE_DELAY_THRESH:
		s->aud_update_delay = ms * TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_SET_AUD_SYNC_THRESH:
		s->aud_sync_thresh = ms * TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_SET_AUD_SYNC_STC_VALID_THRESH:
		s->aud_sync_valid_thresh = ms * TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_SET_AUD_SYNC_DELAY_THRESH:
		s->aud_sync_delay = ms * TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_ENABLE_AUD_HOLD:
		s->aud_hold = (uint32_t)arg;
		return 0;
	case CR_AVSYNC_SET_VID_UPDATE_THRESH:
		s->vid_update_thresh = ms * TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_GET_AUD_SYNC_THRESH:
		*(uint32_t *)arg = s->aud_sync_thresh / TICKS_PER_MS;
		return 0;
	case CR_AVSYNC_PAUSE_STC:
		avsync_pause_stc(id, (int)arg);
		return 0;
	case CR_AVSYNC_SET_STC_RATE:
		if (!arg)
			return -1;
		memcpy(&rate, (const void *)arg, sizeof(rate));
		return avsync_set_stc_rate(id, rate) ? -1 : 0;
	case CR_AVSYNC_GET_STC_RATE:
		avsync_get_stc_rate(id, (float *)arg);
		return 0;
	case CR_AVSYNC_SET_VIDEO_DELAY_MS:
		s->video_delay_ms = (uint32_t)arg;
		return 0;
	case CR_AVSYNC_GET_VIDEO_DELAY_MS:
		put_bytes(arg, s->video_delay_ms);
		return 0;
	default:
		return -1;
	}
}
