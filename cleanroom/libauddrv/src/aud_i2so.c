// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddrv.md (section 9)
 *
 * I2SO PCM platform (/dev/sndC0i2so): DMA ring with 32-byte units and a
 * 32-byte leftover buffer, optional in-band PTS headers (sync mode 2),
 * A/V sync checks, mute/unmute with hardware fade, volume, the interrupt
 * and the platform ioctls.  The device state is the SDK's
 * struct i2so_platform_device (i2so_platform_dev), whose layout is the
 * SDK's (kernel/drivers/platform_register.h).
 *
 * Effect libraries (DRC, two-tone, LR balance, EQ6): their *_init hooks
 * are called as specified; this implementation does not run the effect
 * chain itself (the handle/deinit interfaces are not specified), so a
 * handle returned by an effect library is reported and dropped.
 */
#include <stdio.h>
#include <stdlib.h>
#include "aud_sdk.h"

#define LOG(...) printf(__VA_ARGS__)

struct i2so_platform_device i2so_platform_dev = {
	.irq = CR_SND_IRQ,
	.basetime = -1,
};

/* settings that survive hw_free (section 9.2 step 5) */
static struct {
	int eq6_mode, eq6_onoff;
	int bass, treble, twotone_onoff;
	int lrb_index, lrb_onoff;
	int rec_size;
} saved;

extern int dsp_pbe_deinit(void);
extern int dsp_pbe_init(int rate, int ch, int bits);
extern void dsp_eq_init(int rate, int ch, int bits);
extern void dsp_eq_process(void *buf, uint32_t bytes);
extern void dsp_pbe_process(void *buf, uint32_t bytes);
extern void dsp_eq_enable(int on);
extern void dsp_set_eq_coefs(int band, int cutoff, int q, int gain);
extern void dsp_pbe_enable(int strength);
extern void dsp_pbe_precut(int db);
extern void audio_drc_get_param(float *gain, float *peak);
extern void audio_drc_set_param(float gain, float peak);
extern void *audio_drc_init(int rate, int ch, int bits);
extern void *audio_eq6_init(int rate, int ch, int bits, int mode);
extern void *audio_lrbalance_init(int rate, int ch, int bits);
extern void *audio_twotone_init(int rate, int ch, int bits, int bass,
				int treble);

/*
 * volume 0..100 -> 8-bit gain.  The spec calls this round(v x 2.55); its
 * verified table differs from that formula at v = 6, 8, 17, 19, 28, 37,
 * 39, 48, 59 and 79 (one step higher), so the table itself is used.
 */
static const uint8_t gain_tab[101] = {
	0, 3, 5, 8, 10, 13, 16, 18, 21, 23, 26, 28, 31, 33, 36, 38, 41, 44,
	46, 49, 51, 54, 56, 59, 61, 64, 66, 69, 72, 74, 77, 79, 82, 84, 87,
	89, 92, 95, 97, 100, 102, 105, 107, 110, 112, 115, 117, 120, 123,
	125, 128, 130, 133, 135, 138, 140, 143, 145, 148, 151, 153, 156,
	158, 161, 163, 166, 168, 171, 173, 176, 179, 181, 184, 186, 189,
	191, 194, 196, 199, 202, 204, 207, 209, 212, 214, 217, 219, 222,
	224, 227, 230, 232, 235, 237, 240, 242, 245, 247, 250, 252, 255,
};

uint8_t aud_gain(unsigned int v)
{
	return gain_tab[v > 100 ? 100 : v];
}

static void aud_fatal(const char *what)
{
	LOG("i2so: fatal: %s\n", what);
#ifdef CR_HOST_TEST
	abort();
#else
	configASSERT(0);
#endif
}

static unsigned int fb_of(const struct i2so_platform_device *d)
{
	return (unsigned int)d->params.channels * d->params.bitdepth / 8;
}

static int in_isr(void)
{
	return xPortIsInISR() ? 1 : 0;
}

/* queued frames ("delay"): hardware write and read indices */
static uint32_t queued_frames(struct i2so_platform_device *d)
{
	uint32_t w = 16u * cr_rd16(SND(0x038));
	uint32_t r = 16u * cr_rd16(SND(0x03a));
	unsigned int fb = fb_of(d);

	if (!fb)
		return 0;
	if (w < r)
		w += (uint32_t)d->dma_size;
	return (w - r) / fb;
}

/* ---- 9.3 mute, unmute, fade ---- */

static void gpio_mute(struct i2so_platform_device *d, int m)
{
	if (d->pinmux_mute)
		gpio_set_output((int)d->pinmux_mute->settings[0].pin,
				(m ^ d->mute_polar) ? 1 : 0);
}

static void i2so_unmute(struct i2so_platform_device *d)
{
	uint8_t g = aud_gain(d->volume);

	if (g != cr_rd8(SND(0x093))) {
		if (d->fade_en == 0 && aud_get(SND(0x090), 0, 0) == 0) {
			aud_fld(SND(0x090), 0, 0, 0);
			cr_wr8(SND(0x098), 1);
		}
		cr_wr8(SND(0x092), g);
	}
	if (!d->force_mute && !d->auto_mute_off)
		gpio_mute(d, 0);
}

static void i2so_mute(struct i2so_platform_device *d)
{
	size_t q;
	uint8_t step, cur = 0;
	int i;

	if (cr_rd8(SND(0x093)) != 0) {
		q = d->wr >= d->rd ? d->wr - d->rd : d->wr + d->dma_size - d->rd;
		step = 0;
		if (q >= d->params.period_size && d->params.channels &&
		    d->params.bitdepth)
			step = (uint8_t)(d->params.period_size /
					 (d->params.channels * 256u *
					  d->params.bitdepth / 8) + 1);
		cr_wr8(SND(0x091), step);
		cr_wr8(SND(0x092), 0);
		for (i = 0; i < 10 && (cur = cr_rd8(SND(0x093))) != 0; i++)
			aud_sleep_ms(2);
		cr_wr8(SND(0x091), 0);
		LOG("i2so mute: queued %u step %u gain %u\n", (unsigned int)q,
		    step, cur);
	}
	if (!d->force_mute && !d->auto_mute_off)
		gpio_mute(d, 1);
}

/* ---- 9.4 ring copy ---- */

static void ring_copy(struct i2so_platform_device *d, const uint8_t *src,
		      size_t n)
{
	uint8_t *buf = d->dma_buf;
	size_t first;

	if (!n)
		return;
	if (d->wr < d->rd || d->wr + n <= d->dma_size) {
		memcpy(buf + d->wr, src, n);
		cache_flush(buf + d->wr, (uint32_t)n);
		d->wr += n;
	} else {
		first = d->dma_size - d->wr;
		memcpy(buf + d->wr, src, first);
		cache_flush(buf + d->wr, (uint32_t)first);
		memcpy(buf, src + first, n - first);
		cache_flush(buf, (uint32_t)(n - first));
		d->wr = n - first;
	}
	if (d->wr == d->dma_size)
		d->wr = 0;
	else if (d->wr > d->dma_size)
		aud_fatal("write offset past the ring");
}

/* planar (two halves) -> interleaved, 8/16/32-bit samples */
static uint8_t *interleave2(const uint8_t *src, size_t bytes,
			    unsigned int ss)
{
	uint8_t *out = malloc(bytes);
	size_t half = bytes / 2, n = half / ss, i;

	if (!out)
		return NULL;
	for (i = 0; i < n; i++) {
		memcpy(out + (2 * i) * ss, src + i * ss, ss);
		memcpy(out + (2 * i + 1) * ss, src + half + i * ss, ss);
	}
	return out;
}

/* ---- 9.2 operations ---- */

static void i2so_isr(cr_irqarg_t arg);
static int i2so_get_hw_info(struct snd_soc_platform *pl,
			    struct snd_hw_info *h);

static int i2so_probe(struct snd_soc_platform *pl)
{
	struct i2so_platform_device *d = pl->priv;

	init_completion(&d->completion);
	return xPortInterruptInstallISR(d->irq, i2so_isr, (cr_irqarg_t)(uintptr_t)d);
}

static int fmt_width(snd_pcm_format_t f)
{
	switch (f) {
	case SND_PCM_FORMAT_S8:
	case SND_PCM_FORMAT_U8:
		return 0;
	case SND_PCM_FORMAT_S16_LE:
	case SND_PCM_FORMAT_U16_LE:
		return 1;
	case SND_PCM_FORMAT_S24_LE:
	case SND_PCM_FORMAT_U24_LE:
	case SND_PCM_FORMAT_S32_LE:
	case SND_PCM_FORMAT_U32_LE:
		return 2;
	default:
		return -1;
	}
}

static void effects_init(struct i2so_platform_device *d,
			 const struct snd_pcm_params *p)
{
	int bits = p->bitdepth == 16 ? 16 : 24;

	d->drc_hdl = audio_drc_init((int)p->rate, p->channels, bits);
	dsp_eq_init((int)p->rate, p->channels, bits);
	dsp_pbe_init((int)p->rate, p->channels, bits);
	d->twotone_hdl = audio_twotone_init((int)p->rate, p->channels, bits,
					    0, 0);
	d->lrbalance_hdl = audio_lrbalance_init((int)p->rate, p->channels,
						bits);
	d->eq6_hdl = audio_eq6_init((int)p->rate, p->channels, bits,
				    saved.eq6_mode);
	d->bass_idx = saved.bass;
	d->treble_idx = saved.treble;
	d->twotone_on_off = saved.twotone_onoff;
	d->lrbalance_index = saved.lrb_index;
	d->lrbalance_onoff = saved.lrb_onoff;
	d->eq6_mode = saved.eq6_mode;
	d->eq6_onoff = saved.eq6_onoff;
	if (d->drc_hdl || d->twotone_hdl || d->lrbalance_hdl || d->eq6_hdl) {
		LOG("i2so: effect libraries are not supported by this "
		    "driver; effects disabled\n");
		d->drc_hdl = d->twotone_hdl = NULL;
		d->lrbalance_hdl = d->eq6_hdl = NULL;
	}
}

static int i2so_hw_params(struct snd_soc_platform *pl,
			  struct snd_pcm_params *p)
{
	struct i2so_platform_device *d = pl->priv;
	unsigned int chc, align;
	int w;
	size_t size;
	void *buf;

	if (d->ref_cnt > 0) {
		d->ref_cnt++;
		return 0;
	}
	if (aud_get(SND(0x090), 0, 0) == 0)
		aud_fld(SND(0x090), 0, 0, d->fade_en & 1);
	d->flush_time = (int)p->audio_flush_thres;
	if (d->pinmux_data)
		pinmux_select_setting(d->pinmux_data);

	if (p->pcm_source == SND_PCM_SOURCE_HDMIRX) {
		if (p->pcm_dest != SND_PCM_DEST_BYPASS)
			aud_fld(SYS(0x06c), 7, 7, 1);
		goto done;
	}
	aud_fld(SYS(0x06c), 7, 7, 0);

	if ((p->bitdepth * p->period_size / 8) % 32) {
		LOG("i2so: period of %u frames is not 32-byte aligned\n",
		    (unsigned int)p->period_size);
		return -1;
	}
	if (p->access == SND_PCM_ACCESS_RW_NONINTERLEAVED &&
	    p->channels > 2) {
		LOG("i2so: planar access with %u channels\n", p->channels);
		return -1;
	}
	switch (p->channels) {
	case 1: chc = 0; break;
	case 2: chc = 1; break;
	case 4: chc = 2; break;
	case 8: chc = 3; break;
	default:
		LOG("i2so: %u channels not supported\n", p->channels);
		return -1;
	}
	w = fmt_width(p->format);
	if (w < 0) {
		LOG("i2so: format %d not supported\n", (int)p->format);
		return -1;
	}
	align = p->align == SND_PCM_ALIGN_RIGHT ? 0 : 1;
	if (p->format == SND_PCM_FORMAT_S32_LE ||
	    p->format == SND_PCM_FORMAT_U32_LE)
		align = 1;
	aud_fld(SND(0x034), 17, 16, chc);
	aud_fld(SND(0x034), 25, 25, align);
	aud_fld(SND(0x034), 21, 20, (uint32_t)w);
	if (w == 0)
		aud_fld(SND(0x034), 26, 26,
			p->format == SND_PCM_FORMAT_U8 ? 1 : 0);
	aud_fld(SND(0x034), 27, 27, 1);
	aud_fld(SND(0x034), 24, 24, p->sync_mode == 2 ? 0 : 1);

	size = ((size_t)p->period_size * p->periods * p->bitdepth *
		p->channels / 8 + 31) & ~(size_t)31;
	if (size > 0xfffe0)
		size = 0xfffe0;
	buf = memalign(32, size);
	if (!buf) {
		LOG("i2so: no memory for a %u-byte ring\n", (unsigned int)size);
		return -1;
	}
	memset(buf, 0, size);
	cache_flush(buf, (uint32_t)size);
	d->dma_buf = buf;
	d->dma_size = size;
	cr_wr32(SND(0x030), (uint32_t)(uintptr_t)buf & 0x1fffffffu);
	cr_wr16(SND(0x034), (uint16_t)(size / 16));
	cr_wr16(SND(0x05c), (uint16_t)p->period_size);
	effects_init(d, p);
done:
	d->params = *p;
	d->basetime = -1;
	d->stc_check_times = 200;
	d->wr = d->rd = d->remains = 0;
	d->stc_checked = 0;
	d->i2so_rec_size = 0;
	d->platform = pl;
	work_notifier_signal2(SND_EVENT_AUDIO_INFO, NULL,
			      (unsigned long)&d->params);
	d->eof = 0;
	d->ref_cnt++;
	return 0;
}

static int i2so_hw_free(struct snd_soc_platform *pl)
{
	struct i2so_platform_device *d = pl->priv;

	if (d->ref_cnt > 0)
		d->ref_cnt--;
	if (d->ref_cnt)
		return 0;
	d->target_mute = 1;
	i2so_mute(d);
	cr_wr8(SND(0x092), 0);
	aud_fld(SYS(0x06c), 7, 7, 0);
	dsp_pbe_deinit();
	free(d->dma_buf);
	d->dma_buf = NULL;
	free(d->drc_outbuf);
	free(d->twotone_outbuf);
	free(d->eq6_outbuf);
	free(d->lrbalance_outbuf);
	d->drc_outbuf = d->twotone_outbuf = NULL;
	d->eq6_outbuf = d->lrbalance_outbuf = NULL;
	d->drc_hdl = d->twotone_hdl = d->eq6_hdl = d->lrbalance_hdl = NULL;
	d->dma_size = d->rd = d->wr = d->remains = 0;
	memset(&d->params, 0, sizeof(d->params));
	d->basetime = -1;
	return 0;
}

static int i2so_trigger(struct snd_soc_platform *pl, unsigned int cmd)
{
	struct i2so_platform_device *d = pl->priv;

	switch (cmd) {
	case SND_TRIGGER_START:
		d->target_mute = 0;
		i2so_unmute(d);
		if (!in_isr())
			taskENTER_CRITICAL();
		aud_fld(SND(0x008), 0, 0, 1);
		aud_fld(SND(0x00c), 0, 0, 1);
		aud_fld(SND(0x050), 29, 29, 1);
		if (d->params.sync_mode == 2)
			aud_fld(SND(0x008), 8, 8, 1);
		d->status = SND_STATUS_STARTED;
		if (d->eof)
			aud_fld(SND(0x004), 16, 16, 1);
		if (!in_isr())
			taskEXIT_CRITICAL();
		break;
	case SND_TRIGGER_STOP:
		taskENTER_CRITICAL();
		aud_fld(SND(0x050), 29, 29, 0);
		aud_fld(SND(0x004), 16, 16, 0);
		aud_fld(SND(0x008), 0, 0, 0);
		aud_fld(SND(0x008), 8, 8, 0);
		aud_fld(SND(0x00c), 0, 0, 0);
		cr_wr16(SND(0x038), 0);
		aud_fld(SND(0x034), 28, 28, 0);
		d->rd = d->wr = d->remains = 0;
		d->basetime = -1;
		d->status = SND_STATUS_STOPPED;
		taskEXIT_CRITICAL();
		break;
	case SND_TRIGGER_PAUSE_PUSH:
		d->target_mute = 1;
		i2so_mute(d);
		aud_fld(SND(0x034), 28, 28, 1);
		d->status = SND_STATUS_PAUSED;
		break;
	case SND_TRIGGER_PAUSE_RELEASE:
		d->target_mute = 0;
		i2so_unmute(d);
		aud_fld(SND(0x034), 28, 28, 0);
		d->status = SND_STATUS_STARTED;
		break;
	}
	return 0;
}

static void hold(struct i2so_platform_device *d, int on)
{
	if (d->status == SND_STATUS_STARTED)
		aud_fld(SND(0x034), 28, 28, on ? 1 : 0);
}

static void put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
	put_u16(p, (uint16_t)v);
	put_u16(p + 2, (uint16_t)(v >> 16));
}

static int i2so_transfer(struct snd_soc_platform *pl, struct snd_xfer *x)
{
	struct i2so_platform_device *d = pl->priv;
	const struct snd_pcm_params *p = &d->params;
	unsigned int fb = fb_of(d);
	size_t bytes = (size_t)fb * x->frames, total, whole, tail;
	uint8_t *data = x->data, *tmp = NULL, hdr[32];
	uint32_t delay_ms, remains_ms, stc;
	enum AVSYNC_STATUS r;
	int prev;

	if (!fb || !d->dma_buf)
		return -1;
	if (d->flush_time > 0 &&
	    (uint32_t)d->flush_time * p->rate / 1000 < queued_frames(d))
		return 0;			/* dropped */

	if (p->sync_mode == 1 || p->sync_mode == 3) {
		delay_ms = queued_frames(d) * 1000u / p->rate;
		r = avsync_audio_sync_check(AVSYNC_STCID_0,
					    (x->tstamp_ms - delay_ms) * 45u);
		if (!d->stc_checked) {
			prev = d->stc_check_times--;
			if (prev > 0 && r == AVSYNC_INVALID)
				return -1;
			d->stc_checked = 1;
		}
		if (r == AVSYNC_DROP) {
			hold(d, 0);
			return 0;
		}
		if (r == AVSYNC_HOLD && p->sync_mode == 3) {
			hold(d, 1);
			return -1;
		}
		hold(d, 0);
	}

	if (p->access == SND_PCM_ACCESS_RW_NONINTERLEAVED &&
	    p->channels > 1) {
		tmp = interleave2(data, bytes, p->bitdepth / 8u);
		if (!tmp)
			return -1;
		data = tmp;
	}
	dsp_eq_process(data, (uint32_t)bytes);
	dsp_pbe_process(data, (uint32_t)bytes);

	if (d->remains + bytes < 32) {
		memcpy(d->remain_buf + d->remains, data, bytes);
		d->remains += bytes;
		free(tmp);
		return 0;
	}
	total = d->remains + bytes;
	whole = total & ~(size_t)31;
	tail = total - whole;

	if (p->sync_mode == 2) {
		remains_ms = (uint32_t)(d->remains / fb) * 1000u / p->rate;
		stc = (x->tstamp_ms - remains_ms) * 45u;
		memset(hdr, 0, sizeof(hdr));
		put_u16(hdr, (uint16_t)(whole / 16 + 2));
		put_u16(hdr + 2, 0x000d);
		put_u32(hdr + 4, stc);
		if (d->basetime == -1)
			d->basetime = (int32_t)stc;
		ring_copy(d, hdr, sizeof(hdr));
	}
	ring_copy(d, d->remain_buf, d->remains);
	ring_copy(d, data, whole - d->remains);

	if (d->record_kshm_hdl) {
		size_t need = (((size_t)fb * x->frames + 31) & ~(size_t)31) + 32;
		uint32_t rec[4] = { x->tstamp_ms, 0,
				    (uint32_t)(fb * x->frames) & 0x3fffffff, 0 };

		if (kshm_get_free_size(d->record_kshm_hdl) >= need) {
			kshm_write(d->record_kshm_hdl, rec, sizeof(rec));
			kshm_write(d->record_kshm_hdl, data, bytes);
		}
	}

	memcpy(d->remain_buf, data + (bytes - tail), tail);
	d->remains = tail;
	cr_wr16(SND(0x038), (uint16_t)(d->wr / 16));
	free(tmp);

	if (!aud_get(SND(0x004), 16, 16) &&
	    d->status == SND_STATUS_STARTED &&
	    queued_frames(d) > p->start_threshold) {
		if (p->sync_mode == 2) {
			aud_fld(SND(0x0b0), 20, 20, 1);
			aud_sleep_ms(1);
			avsync_set_stc_tick(AVSYNC_STCID_0,
					    (uint32_t)d->basetime);
		}
		aud_fld(SND(0x004), 16, 16, 1);
		LOG("i2so: dma started\n");
	}
	return 0;
}

static snd_pcm_uframes_t i2so_get_avail(struct snd_soc_platform *pl)
{
	struct i2so_platform_device *d = pl->priv;
	unsigned int fb = fb_of(d);
	size_t space;

	if (!fb)
		return 0;
	space = d->wr < d->rd ? d->rd - d->wr : d->rd + d->dma_size - d->wr;
	if (space < 64)
		return 0;
	space -= 64;
	if (d->params.sync_mode == 2) {
		if (space < 64)
			return 0;
		space -= 64;
	}
	return space / fb;
}

static int clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static int i2so_ioctl(struct snd_soc_platform *pl, unsigned int cmd,
		      void *arg)
{
	struct i2so_platform_device *d = pl->priv;
	long a = (long)(intptr_t)arg;

	switch (cmd) {
	case SND_IOCTL_DELAY:
		*(snd_pcm_uframes_t *)arg = queued_frames(d);
		return 0;
	case SND_IOCTL_SET_PBE:
		dsp_pbe_enable(clamp((int)a, 0, 100));
		return 0;
	case SND_IOCTL_SET_PBE_PRECUT:
		dsp_pbe_precut(clamp((int)a, -45, 0));
		return 0;
	case SND_IOCTL_SET_FLUSH_TIME:
		d->flush_time = (int)a;
		return 0;
	case SND_IOCTL_SET_EQ_ONOFF:
		dsp_eq_enable(a != 0);
		return 0;
	case SND_IOCTL_DRAIN:
		if (d->status != SND_STATUS_STARTED || !fb_of(d) ||
		    !aud_get(SND(0x004), 16, 16))
			return -14;
		init_completion(&d->completion);
		if (queued_frames(d) < d->params.period_size)
			return 0;
		return wait_for_completion_timeout(&d->completion, 5000) ?
		       0 : -116;
	case SND_IOCTL_SET_AUTO_MUTE_ONOFF:
		d->auto_mute_off = a == 0;
		taskENTER_CRITICAL();
		gpio_mute(d, (d->force_mute == 0 &&
			      (d->auto_mute_off || d->target_mute == 0)) ?
			     0 : 1);
		taskEXIT_CRITICAL();
		return 0;
	case SND_IOCTL_SET_EOF:
		d->eof = (int)a;
		if (d->status == SND_STATUS_STARTED && a &&
		    !aud_get(SND(0x004), 16, 16))
			aud_fld(SND(0x004), 16, 16, 1);
		return 0;
	case SND_IOCTL_SET_LR_BALANCE: {
		struct snd_lr_balance *b = arg;

		b->lr_balance_index = clamp(b->lr_balance_index, -24, 24);
		d->lrbalance_index = saved.lrb_index = b->lr_balance_index;
		d->lrbalance_onoff = saved.lrb_onoff = b->onoff;
		LOG("i2so: lr balance %d on %d\n", b->lr_balance_index,
		    b->onoff);
		return 0;
	}
	case SND_IOCTL_SET_EQ6: {
		struct snd_audio_eq6 *e = arg;

		if (e->mode > 5)
			e->mode = 0;
		d->eq6_mode = saved.eq6_mode = e->mode;
		d->eq6_onoff = saved.eq6_onoff = e->onoff;
		LOG("i2so: eq6 mode %d on %d\n", e->mode, e->onoff);
		return 0;
	}
	case SND_IOCTL_SET_TWOTONE: {
		struct snd_twotone *t = arg;
		int bass, treble;

		t->bass_index = clamp(t->bass_index, -10, 10);
		t->treble_index = clamp(t->treble_index, -10, 10);
		switch (t->tt_mode) {
		case 0: bass = 0; treble = 0; break;
		case 1: bass = 5; treble = 5; break;
		case 2: bass = 8; treble = 5; break;
		case 3: bass = -3; treble = -3; break;
		default: bass = t->bass_index; treble = t->treble_index;
		}
		d->bass_idx = saved.bass = bass;
		d->treble_idx = saved.treble = treble;
		d->twotone_on_off = saved.twotone_onoff = t->onoff;
		LOG("i2so: twotone %d/%d on %d\n", bass, treble, t->onoff);
		return 0;
	}
	case SND_IOCTL_SET_EQ_BAND: {
		struct snd_eq_band_setting *s = arg;

		dsp_set_eq_coefs(s->band, s->cutoff, s->q, s->gain);
		return 0;
	}
	case SND_IOCTL_GET_DRC_PARAM: {
		struct snd_drc_setting *s = arg;

		audio_drc_get_param(&s->gain_dBFS, &s->peak_dBFS);
		return 0;
	}
	case SND_IOCTL_SET_DRC_PARAM: {
		struct snd_drc_setting *s = arg;

		audio_drc_set_param(s->gain_dBFS, s->peak_dBFS);
		return 0;
	}
	case SND_IOCTL_GET_HW_INFO:
		return i2so_get_hw_info(pl, arg);
	case 0x40180500u:			/* record kshm handle */
		if (!d->record_kshm_hdl)
			return -1;
		memcpy(arg, d->record_kshm_hdl, 24);
		return 0;
	default:
		return 0;
	}
}

static int i2so_set_volume(struct snd_soc_platform *pl, uint8_t *pv)
{
	struct i2so_platform_device *d = pl->priv;
	unsigned int v = *pv;

	if (v > 100) {
		LOG("i2so: volume %u clamped to 100\n", v);
		v = 100;
	}
	d->volume = (uint8_t)v;
	if (v == 0)
		cr_wr8(SND(0x091), 1);
	cr_wr8(SND(0x092), aud_gain(v));
	LOG("i2so: volume %u\n", v);
	return 0;
}

static int i2so_get_volume(struct snd_soc_platform *pl, uint8_t *pv)
{
	struct i2so_platform_device *d = pl->priv;

	*pv = d->volume;
	return d->volume;
}

static int i2so_volume_mute(struct snd_soc_platform *pl, bool m)
{
	struct i2so_platform_device *d = pl->priv;

	if (m)
		i2so_mute(d);
	else
		i2so_unmute(d);
	return 0;
}

static int i2so_mute_op(struct snd_soc_platform *pl, bool m)
{
	struct i2so_platform_device *d = pl->priv;

	d->force_mute = m;
	if (m) {
		gpio_mute(d, 1);
		return 0;
	}
	taskENTER_CRITICAL();
	gpio_mute(d, (d->auto_mute_off == 0 && d->target_mute) ? 1 : 0);
	taskEXIT_CRITICAL();
	return 0;
}

static int i2so_get_hw_info(struct snd_soc_platform *pl,
			    struct snd_hw_info *h)
{
	struct i2so_platform_device *d = pl->priv;

	h->dma_addr = (uint32_t)(uintptr_t)d->dma_buf;
	h->dma_size = (uint32_t)d->dma_size;
	h->pcm_params = d->params;
	h->i2si_rd_idx_register = (uint32_t)SND(0x208);
	h->i2si_wr_idx_register = (uint32_t)SND(0x20a);
	return 0;
}

static int i2so_set_record(struct snd_soc_platform *pl, int size)
{
	struct i2so_platform_device *d = pl->priv;
	int enabled = d->record_kshm_hdl != NULL;

	if (!enabled) {
		if (size == 0)
			size = 0x4b000;
	} else {
		if (size == 0 || size == saved.rec_size)
			return 0;
		kshm_destroy(d->record_kshm_hdl);
		d->record_kshm_hdl = NULL;
	}
	d->record_kshm_hdl = kshm_create((size_t)size);
	if (!d->record_kshm_hdl) {
		saved.rec_size = 0;
		LOG("i2so: record buffer of %d bytes failed\n", size);
		return -12;
	}
	saved.rec_size = size;
	LOG("i2so: record %d bytes\n", size);
	return 0;
}

static int i2so_free_record(struct snd_soc_platform *pl)
{
	struct i2so_platform_device *d = pl->priv;

	if (d->record_kshm_hdl) {
		kshm_destroy(d->record_kshm_hdl);
		d->record_kshm_hdl = NULL;
		saved.rec_size = 0;
	}
	LOG("i2so: record off\n");
	return 0;
}

/* ---- 9.5 interrupt ---- */

static void i2so_deferred(void *arg)
{
	uint32_t ev = (uint32_t)(uintptr_t)arg;

	if (ev & (1 | 2 | 4))
		work_notifier_signal(0, i2so_platform_dev.platform);
	if (ev & 4) {
		LOG("audio under run\n");
		work_notifier_signal(SND_EVENT_UNDERRUN, NULL);
	}
}

static void i2so_isr(cr_irqarg_t arg)
{
	struct i2so_platform_device *d = (void *)(uintptr_t)arg;
	uint32_t s = cr_rd32(SND(0x008)), s2 = cr_rd32(SND(0x00c));
	uint32_t ev = 0, unit, bps;

	if (s & (1u << 16)) {
		cr_wr32(SND(0x008), (s & 0xffff) | (1u << 16));
		if (s & 1) {
			d->rd = 16u * cr_rd16(SND(0x03a));
			ev |= 1;
		}
	}
	if (s & (1u << 24)) {
		cr_wr32(SND(0x008), (s & 0xffff) | (1u << 24));
		if ((s & (1u << 8)) && d->params.sync_mode == 2) {
			bps = (uint32_t)d->params.channels *
			      d->params.bitdepth * d->params.rate / 8;
			unit = cr_rd16(SND(0x04c));
			if (bps)
				avsync_audio_update_stc(AVSYNC_STCID_0,
					cr_rd32(SND(0x044)) +
					(uint32_t)((uint64_t)unit * 720000u /
						   bps));
		}
		ev |= 2;
	}
	if (s & (1u << 27)) {
		cr_wr32(SND(0x008), (s & 0xffff) | (1u << 27));
		if (s & (1u << 11))
			ev |= 0x10;
	}
	if (s & (1u << 28))
		cr_wr32(SND(0x008), (s & 0xffff) | (1u << 28));
	if (s2 & (1u << 8)) {
		cr_wr32(SND(0x00c), (s2 & 0x00ff00ffu) | 0x100u);
		if (s2 & 1) {
			ev |= 4;
			d->rd = 16u * cr_rd16(SND(0x03a));
			complete(&d->completion);
		}
	}
	if (s2 & (1u << 24)) {
		cr_wr32(SND(0x00c), (s2 & 0x00ff00ffu) | (1u << 24));
		if (s2 & (1u << 16))
			ev |= 8;
	}
	if (ev && !d->work.worker)
		work_queue(HPWORK, &d->work, i2so_deferred,
			   (void *)(uintptr_t)ev, 0);
}

struct snd_soc_platform_driver i2so_platform_driver = {
	.probe = i2so_probe,
	.trigger = i2so_trigger,
	.ioctl = i2so_ioctl,
	.hw_params = i2so_hw_params,
	.hw_free = i2so_hw_free,
	.transfer = i2so_transfer,
	.set_volume = i2so_set_volume,
	.get_volume = i2so_get_volume,
	.volume_mute = i2so_volume_mute,
	.mute = i2so_mute_op,
	.get_hw_info = i2so_get_hw_info,
	.set_record = i2so_set_record,
	.free_record = i2so_free_record,
	.get_avail = i2so_get_avail,
};

#ifdef CR_HOST_TEST
void cr_aud_i2so_isr(void)
{
	i2so_isr((cr_irqarg_t)(uintptr_t)&i2so_platform_dev);
}
#endif
