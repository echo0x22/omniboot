// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddrv.md (section 10)
 *
 * S/PDIF-out platform (/dev/sndC0spo).  Three modes: bypass (the S/PDIF
 * block mirrors the I2SO stream; every operation but hw_free is a no-op),
 * PCM with its own DMA ring, and RAW (IEC 61937, frames count bytes).
 */
#include <stdio.h>
#include <stdlib.h>
#include "aud_sdk.h"

#define LOG(...) printf(__VA_ARGS__)

#define SPO_EV_DRAIN	4u	/* event 4 (FIFO empty) wakes DRAIN */

static struct spo_dev {
	int status;
	int bypass;
	int raw;
	uint8_t remain_buf[32];
	size_t remains;
	uint8_t *dma_buf;
	size_t dma_size;
	size_t wr, rd;
	uint32_t frames;
	int32_t last_pts;
	int32_t basetime;
	uint32_t sent;
	struct snd_pcm_params params;
	EventGroupHandle_t ev;
	struct pinmux_setting *pin_data;
	void *record;
	struct snd_soc_platform *platform;
} spo_dev = { .last_pts = -1, .basetime = -1 };

static unsigned int fb_of(const struct spo_dev *s)
{
	return s->raw ? 1u : (unsigned int)s->params.channels *
				 s->params.bitdepth / 8;
}

static uint32_t queued_bytes(const struct spo_dev *s)
{
	return (uint32_t)(s->wr >= s->rd ? s->wr - s->rd
					 : s->wr + s->dma_size - s->rd);
}

static void ring_copy(struct spo_dev *s, const uint8_t *src, size_t n)
{
	size_t first;

	if (!n)
		return;
	if ((long)s->wr < (long)s->rd || (long)(s->wr + n) <= (long)s->dma_size) {
		memcpy(s->dma_buf + s->wr, src, n);
		cache_flush(s->dma_buf + s->wr, (uint32_t)n);
		s->wr += n;
	} else {
		first = s->dma_size - s->wr;
		memcpy(s->dma_buf + s->wr, src, first);
		cache_flush(s->dma_buf + s->wr, (uint32_t)first);
		memcpy(s->dma_buf, src + first, n - first);
		cache_flush(s->dma_buf, (uint32_t)(n - first));
		s->wr = n - first;
	}
	if (s->wr == s->dma_size)
		s->wr = 0;
}

static void spo_isr(cr_irqarg_t arg);

static int spo_probe(struct snd_soc_platform *pl)
{
	return xPortInterruptInstallISR(CR_SND_IRQ, spo_isr,
					(cr_irqarg_t)(uintptr_t)pl->priv);
}

static int spo_hw_params(struct snd_soc_platform *pl,
			 struct snd_pcm_params *p)
{
	struct spo_dev *s = pl->priv;
	size_t size;

	LOG("spo: rate %u format %d source %u\n", p->rate, (int)p->format,
	    (unsigned int)p->pcm_source);
	if (p->period_size % 32) {
		LOG("spo: period size %u not a multiple of 32\n",
		    (unsigned int)p->period_size);
		return -1;
	}
	if (p->channels != 2 && p->format != SND_PCM_FORMAT_RAW) {
		LOG("spo: %u channels\n", p->channels);
		return -1;
	}
	if (s->pin_data)
		pinmux_select_setting(s->pin_data);
	if (p->format == SND_PCM_FORMAT_RAW) {
		s->raw = 1;
	} else if (p->pcm_source == SND_SPO_SOURCE_I2SODMA) {
		s->bypass = 1;
		return 0;
	}
	s->params = *p;
	size = ((size_t)p->period_size * p->periods * p->bitdepth *
		p->channels / 8 + 31) & ~(size_t)31;
	if (size > 0xfffe0)
		size = 0xfffe0;
	s->dma_buf = memalign(32, size);
	if (!s->dma_buf) {
		LOG("spo: no memory for the ring\n");
		return -1;
	}
	memset(s->dma_buf, 0, size);
	cache_flush(s->dma_buf, (uint32_t)size);
	s->dma_size = size;
	cr_wr32(SND(0x100), (uint32_t)(uintptr_t)s->dma_buf & 0x1fffffffu);
	cr_wr16(SND(0x104), (uint16_t)(size / 16));
	cr_wr16(SND(0x11c), (uint16_t)(p->period_size * 8));
	s->rd = s->wr = s->remains = 0;
	s->frames = 0;
	s->sent = 0;
	s->last_pts = -1;
	s->basetime = -1;
	s->ev = xEventGroupCreate();
	s->platform = pl;
	work_notifier_signal2(SND_EVENT_AUDIO_INFO, NULL,
			      (unsigned long)&s->params);
	aud_fld(SND(0x110), 23, 23, 1);
	aud_fld(SND(0x004), 17, 17, 1);
	return 0;
}

static int spo_hw_free(struct snd_soc_platform *pl)
{
	struct spo_dev *s = pl->priv;
	EventGroupHandle_t ev;

	if (s->bypass) {
		s->bypass = 0;
		return 0;
	}
	free(s->dma_buf);
	s->dma_buf = NULL;
	s->dma_size = s->rd = s->wr = s->remains = 0;
	memset(&s->params, 0, sizeof(s->params));
	s->raw = 0;
	/*
	 * SND_INTR is shared with I2SO and the handler acts on latched status
	 * bits: unpublish the group before deleting it, so that an interrupt
	 * during the delete cannot set bits in freed memory.
	 */
	ev = s->ev;
	s->ev = NULL;
	if (ev)
		vEventGroupDelete(ev);
	return 0;
}

static int spo_trigger(struct snd_soc_platform *pl, unsigned int cmd)
{
	struct spo_dev *s = pl->priv;

	if (s->bypass)
		return 0;
	switch (cmd) {
	case SND_TRIGGER_STOP:
		aud_fld(SND(0x00c), 1, 1, 0);
		aud_fld(SND(0x00c), 17, 17, 0);
		aud_fld(SND(0x008), 9, 9, 0);
		aud_fld(SND(0x008), 1, 1, 0);
		aud_fld(SND(0x110), 23, 23, 0);
		aud_fld(SND(0x004), 17, 17, 0);
		cr_wr16(SND(0x108), 0);
		aud_fld(SND(0x110), 17, 17, 0);
		s->rd = s->wr = 0;
		s->basetime = -1;
		s->status = SND_STATUS_STOPPED;
		break;
	case SND_TRIGGER_START:
		aud_fld(SND(0x00c), 1, 1, 1);
		aud_fld(SND(0x008), 1, 1, 1);
		s->status = SND_STATUS_STARTED;
		break;
	case SND_TRIGGER_PAUSE_PUSH:
		aud_fld(SND(0x110), 17, 17, 1);
		break;
	case SND_TRIGGER_PAUSE_RELEASE:
		aud_fld(SND(0x110), 17, 17, 0);
		break;
	}
	return 0;
}

static int spo_transfer(struct snd_soc_platform *pl, struct snd_xfer *x)
{
	struct spo_dev *s = pl->priv;
	unsigned int fb = fb_of(s);
	size_t bytes = (size_t)fb * x->frames, total, whole, tail;
	uint32_t q, bps;
	int32_t v;

	if (s->bypass)
		return 0;
	if (!s->dma_buf)
		return -1;
	if (s->remains + bytes < 32) {
		memcpy(s->remain_buf + s->remains, x->data, bytes);
		s->remains += bytes;
		return 0;
	}
	LOG("spo: xfer %u bytes\n", (unsigned int)bytes);
	s->rd = 16u * cr_rd16(SND(0x10a));
	q = queued_bytes(s);
	if (!s->raw && x->tstamp_ms) {
		bps = (uint32_t)s->params.channels * s->params.bitdepth *
		      s->params.rate / 8;
		v = (int32_t)x->tstamp_ms - (int32_t)(bps ? q * 1000u / bps : 0);
		if (v > 0)
			avsync_audio_update_stc(AVSYNC_STCID_0,
						(uint32_t)v * 45u);
	} else if (s->raw && x->tstamp_ms) {
		if (s->last_pts == -1) {
			s->last_pts = (int32_t)x->tstamp_ms;
			v = (int32_t)x->tstamp_ms - 50;
			s->sent = 0;
			if (v > 0)
				avsync_audio_update_stc(AVSYNC_STCID_0,
							(uint32_t)v * 45u);
		} else if (s->sent) {
			v = (int32_t)x->tstamp_ms - 50 -
			    (int32_t)(((int64_t)((int32_t)x->tstamp_ms -
						 s->last_pts) * q) /
				      (int64_t)s->sent);
			s->last_pts = (int32_t)x->tstamp_ms;
			s->sent = 0;
			if (v > 0)
				avsync_audio_update_stc(AVSYNC_STCID_0,
							(uint32_t)v * 45u);
		}
	}
	if (s->raw)
		s->sent += (uint32_t)bytes;
	total = s->remains + bytes;
	whole = total & ~(size_t)31;
	tail = total - whole;
	ring_copy(s, s->remain_buf, s->remains);
	ring_copy(s, x->data, whole - s->remains);
	if (s->record) {
		uint32_t rec[4] = { x->tstamp_ms, 0,
				    (uint32_t)bytes & 0x3fffffff, 0 };
		size_t need = ((bytes + 31) & ~(size_t)31) + 32;

		if (kshm_get_free_size(s->record) >= need) {
			kshm_write(s->record, rec, sizeof(rec));
			kshm_write(s->record, x->data, bytes);
		}
	}
	memcpy(s->remain_buf, (uint8_t *)x->data + (bytes - tail), tail);
	s->remains = tail;
	cr_wr16(SND(0x108), (uint16_t)(s->wr / 16));
	if (!aud_get(SND(0x004), 17, 17) && s->status == SND_STATUS_STARTED)
		aud_fld(SND(0x004), 17, 17, 1);
	LOG("spo: queued %u\n", (unsigned int)queued_bytes(s));
	return 0;
}

static snd_pcm_uframes_t spo_get_avail(struct snd_soc_platform *pl)
{
	struct spo_dev *s = pl->priv;
	unsigned int fb = fb_of(s);
	long space;

	if (s->bypass)
		return 0x80000000ul;
	if (!fb)
		return 0;
	if (s->wr == s->rd)
		space = (long)s->dma_size - 64;
	else
		space = (long)(s->wr < s->rd ? s->rd - s->wr
					    : s->rd + s->dma_size - s->wr) - 64;
	if (space < 0)
		space = 0;
	return (snd_pcm_uframes_t)(space / (long)fb);
}

static int spo_ioctl(struct snd_soc_platform *pl, unsigned int cmd,
		     void *arg)
{
	struct spo_dev *s = pl->priv;
	unsigned int fb = fb_of(s);

	if (s->bypass)
		return 0;
	if (cmd == SND_IOCTL_DELAY) {
		*(snd_pcm_uframes_t *)arg = fb ? queued_bytes(s) / fb : 0;
		return 0;
	}
	if (cmd == SND_IOCTL_DRAIN) {
		if (s->status != SND_STATUS_STARTED || !fb ||
		    !aud_get(SND(0x004), 17, 17))
			return -14;
		if (queued_bytes(s) / fb < s->params.period_size)
			return 0;
		xEventGroupWaitBits(s->ev, SPO_EV_DRAIN, 1, 0, 5000);
		return 0;
	}
	return 0;
}

static int spo_set_volume(struct snd_soc_platform *pl, uint8_t *pv)
{
	struct spo_dev *s = pl->priv;

	if (!s->bypass && *pv > 100) {
		printf("spo: volume %u out of range\n", *pv);
		return -1;
	}
	return 0;
}

static int spo_get_volume(struct snd_soc_platform *pl, uint8_t *pv)
{
	return 0;
}

static int spo_set_record(struct snd_soc_platform *pl, int size)
{
	struct spo_dev *s = pl->priv;

	if (size == 0)
		size = 0x4b000;
	s->record = kshm_create((size_t)size);
	if (!s->record) {
		LOG("spo: record buffer failed\n");
		return -12;
	}
	LOG("spo: record %d bytes\n", size);
	return 0;
}

static int spo_free_record(struct snd_soc_platform *pl)
{
	struct spo_dev *s = pl->priv;

	if (s->record) {
		kshm_destroy(s->record);
		s->record = NULL;
	}
	LOG("spo: record off\n");
	return 0;
}

static void spo_isr(cr_irqarg_t arg)
{
	struct spo_dev *s = (struct spo_dev *)(uintptr_t)arg;
	uint32_t st, s2, ev = 0;

	/* shared SND_INTR: in bypass the I2SO handler owns every status bit */
	if (s->bypass)
		return;
	st = cr_rd32(SND(0x008));
	s2 = cr_rd32(SND(0x00c));
	if (st & (1u << 17)) {
		cr_wr32(SND(0x008), (st & 0xffff) | (1u << 17));
		ev |= 1;
	}
	if (st & (1u << 25)) {
		cr_wr32(SND(0x008), (st & 0xffff) | (1u << 25));
		ev |= 2;
	}
	if (st & (1u << 28)) {
		cr_wr32(SND(0x008), (st & 0xffff) | (1u << 28));
		ev |= 0x10;
	}
	if (s2 & (1u << 9)) {
		ev |= 4;
		cr_wr32(SND(0x00c), (s2 & 0x00ff00ffu) | (1u << 9));
	}
	if (s2 & (1u << 25)) {
		cr_wr32(SND(0x00c), (s2 & 0x00ff00ffu) | (1u << 25));
		ev |= 8;
	}
	if (ev & 7) {
		s->rd = 16u * cr_rd16(SND(0x10a));
		if (s->ev)
			xEventGroupSetBitsFromISR(s->ev, ev, NULL);
		work_notifier_signal(0, s->platform);
	}
}

static const struct snd_soc_platform_driver spo_platform_driver = {
	.probe = spo_probe,
	.trigger = spo_trigger,
	.ioctl = spo_ioctl,
	.hw_params = spo_hw_params,
	.hw_free = spo_hw_free,
	.transfer = spo_transfer,
	.set_volume = spo_set_volume,
	.get_volume = spo_get_volume,
	.set_record = spo_set_record,
	.free_record = spo_free_record,
	.get_avail = spo_get_avail,
};

static const struct snd_soc_dai_link_component spo_links[] = {
	{ "spo-dai" }, { "hdmi-audio-for-spo-dai" },
};

static struct snd_soc_platform spo_platform = {
	.name = "spo-platform",
	.devname = "spo",
	.head = LIST_HEAD_INIT(spo_platform.head),
	.dais = LIST_HEAD_INIT(spo_platform.dais),
	.direction = SND_STREAM_PLAYBACK,
	.driver = &spo_platform_driver,
	.priv = &spo_dev,
	.dailinks = spo_links,
	.num_dailinks = 2,
};

int spo_platform_init(void)
{
	int np = fdt_node_probe_by_path("/hcrtos/spdif-out");

	if (np < 0)
		return 0;
	spo_dev.pin_data = fdt_get_property_pinmux(np, "data");
	return snd_soc_register_platform(&spo_platform);
}

#ifdef CR_HOST_TEST
struct snd_soc_platform *cr_aud_spo_platform(void)
{
	return &spo_platform;
}
#endif
