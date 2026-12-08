// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room implementation from specs/libauddrv.md
 *
 * DAIs of the output path: audio PLL (section 4), I2SO and its six
 * aliases (5), S/PDIF out (6), HDMI audio, PWM DAC, HTX DAI and platform
 * (7), PCMI DAI registration and the card links (8).
 */
#include <stdio.h>
#include "aud_sdk.h"

#define LOG(...) printf(__VA_ARGS__)

static int node(const char *path)
{
	return fdt_node_probe_by_path(path);
}

static int dt_str_is(int np, const char *prop, const char *val)
{
	const char *s = NULL;

	return fdt_get_property_string_index(np, prop, 0, &s) == 0 && s &&
	       !strcmp(s, val);
}

static int dt_u32(int np, const char *prop, uint32_t *out)
{
	u32 v;

	if (fdt_get_property_u_32_index(np, prop, 0, &v))
		return -1;
	*out = v;
	return 0;
}

static void ejtag_check(int np)
{
	if (dt_str_is(np, "ejtag", "disabled"))
		cr_wr32(SYS(0x094), cr_rd32(SYS(0x094)) | 0x10000);
}

static int cap_current(int status, uint32_t cur_rates, uint64_t formats,
		       struct snd_capability *cap)
{
	cap->rates = status != SND_STATUS_STOPPED ? cur_rates : 0xffff;
	cap->formats = formats;
	return 0;
}

static int status_of(int status, unsigned int cmd)
{
	switch (cmd) {
	case SND_TRIGGER_START:
	case SND_TRIGGER_PAUSE_RELEASE:
		return SND_STATUS_STARTED;
	case SND_TRIGGER_STOP:
		return SND_STATUS_STOPPED;
	case SND_TRIGGER_PAUSE_PUSH:
		return SND_STATUS_PAUSED;
	default:
		return status;
	}
}

/* ==== 4. audio PLL DAI ================================================ */

static struct {
	uint32_t cur_mask;
	int refcnt;
	int status;
} apll = { 0xffff, 0, SND_STATUS_STOPPED };

static int apll_hw_params(struct snd_soc_dai *dai,
			  struct snd_pcm_params *p)
{
	int fam;
	uint16_t chip;

	if (++apll.refcnt > 1)
		return (p->rate & apll.cur_mask) ? 0 : -1;
	fam = aud_family(p->rate);
	if (fam < 0)
		return 0;		/* outside both families: nothing */
	LOG(fam ? "CFG 48K\n" : "CFG 441K\n");
	apll.cur_mask = fam ? 0xb6da : 0x4925;
	chip = cr_rd16(SYS(0x002));
	if (chip == 0x1512) {
		cr_wr16(SYS(0x47a), fam ? 0x11c : 0x119);
		cr_wr16(SYS(0x478), fam ? 0x0d : 0x0e);
		aud_fld(SYS(0x470), 19, 16,
			(p->rate == 5512 || p->rate == 8000) ? 2 : 1);
		aud_fld(SYS(0x470), 23, 20, 2);
		return 0;
	}
	cr_wr16(SYS(0x47a), fam ? 0x158 : 0x13c);
	cr_wr16(SYS(0x478), 7);
	aud_fld(SYS(0x470), 19, 16,
		(p->rate == 5512 || p->rate == 8000) ? 2 : 1);
	aud_fld(SYS(0x470), 23, 20, 2);
	aud_fld(SYS(0x470), 3, 3, 0);
	aud_fld(SYS(0x474), 23, 0, fam ? 0x106000 : 0x1b6000);
	return 0;
}

static int apll_hw_free(struct snd_soc_dai *dai)
{
	if (apll.refcnt > 0)
		apll.refcnt--;
	if (apll.refcnt == 0)
		apll.cur_mask = 0xffff;
	return 0;
}

static int apll_trigger(struct snd_soc_dai *dai, unsigned int cmd)
{
	apll.status = status_of(apll.status, cmd);
	return 0;
}

static int dai_ioctl_nop(struct snd_soc_dai *dai, unsigned int cmd,
			 void *arg)
{
	return 0;
}

static int apll_get_cap(struct snd_soc_dai *dai, struct snd_capability *c)
{
	return cap_current(apll.status, apll.cur_mask, AUD_FORMATS_ALL, c);
}

static const struct snd_soc_dai_driver apll_driver = {
	.hw_params = apll_hw_params,
	.hw_free = apll_hw_free,
	.trigger = apll_trigger,
	.ioctl = dai_ioctl_nop,
	.get_capability = apll_get_cap,
};

static struct snd_soc_dai apll_dai = {
	.name = "apll-dai",
	.head = LIST_HEAD_INIT(apll_dai.head),
	.driver = &apll_driver,
};

int apll_dai_init(void)
{
	int np, pad;
	uint32_t polar = 0;

	aud_fld(SYS(0x080), 5, 5, 1);
	aud_sleep_ms(1);
	aud_fld(SYS(0x080), 5, 5, 0);

	np = node("/hcrtos/i2so");
	if (np >= 0) {
		i2so_platform_dev.pinmux_mute =
			fdt_get_property_pinmux(np, "mute");
		i2so_platform_dev.mute_polar =
			dt_u32(np, "mute-polar", &polar) == 0 && polar != 0;
		if (i2so_platform_dev.pinmux_mute) {
			pad = (int)i2so_platform_dev.pinmux_mute->settings[0].pin;
			gpio_configure(pad, GPIO_DIR_OUTPUT);
			gpio_set_output(pad, i2so_platform_dev.mute_polar ^ 1);
		}
	}
	return snd_soc_register_dai(&apll_dai);
}

/* ==== 5. I2SO DAI ===================================================== */

static struct {
	struct snd_capability cap;
	uint32_t cur_formats;
	uint32_t rate_bit;
	int refcnt;
	uint32_t srcsel;
	uint32_t dt_format;
	struct pinmux_setting *pin_clock;
} i2s = { { 0x300, 0x1557 }, 0, 0, 0, 0, 0, NULL };

struct i2s_rate {
	unsigned int rate;
	uint32_t bit;		/* 0: leave the stored bit unchanged */
	int32_t pll;
	int32_t mclk;
};

static const struct i2s_rate i2s_rates[] = {
	{ 5512, 0, 135475200, 11289600 },
	{ 8000, 0x2, 147456000, 4096000 },
	{ 11025, 0x4, 270950400, 12701824 },
	{ 12000, 0x8, 294912000, 9216000 },
	{ 16000, 0x10, 294912000, 12288000 },
	{ 32000, 0x80, 294912000, 12288000 },
	{ 64000, 0x400, 294912000, 12288000 },
	{ 22050, 0x20, 270950400, 16934400 },
	{ 44100, 0x100, 270950400, 16934400 },
	{ 24000, 0x40, 294912000, 18432000 },
	{ 48000, 0x200, 294912000, 18432000 },
	{ 88200, 0x800, 270950400, 33868800 },
	{ 176400, 0x4000, 270950400, 33868800 },
	{ 96000, 0x1000, 294912000, 36864000 },
	{ 192000, 0x8000, 294912000, 36864000 },
	{ 128000, 0x2000, 294912000, 49152000 },
};

static int i2s_hw_params(struct snd_soc_dai *dai, struct snd_pcm_params *p)
{
	const struct i2s_rate *r = NULL;
	int32_t slot;
	unsigned int i;

	if (i2s.refcnt) {
		i2s.refcnt++;
		return 0;
	}
	LOG("i2so dai: rate %u format %d\n", p->rate, (int)p->format);
	if (i2s.pin_clock)
		pinmux_select_setting(i2s.pin_clock);
	for (i = 0; i < sizeof(i2s_rates) / sizeof(i2s_rates[0]); i++)
		if (i2s_rates[i].rate == p->rate)
			r = &i2s_rates[i];
	if (!r)
		return -1;
	if (r->bit)
		i2s.rate_bit = r->bit;

	switch (p->format) {
	case SND_PCM_FORMAT_S8:
	case SND_PCM_FORMAT_U8:
	case SND_PCM_FORMAT_S16_LE:
	case SND_PCM_FORMAT_U16_LE:
		i2s.cur_formats = 7;
		aud_fld(SND(0x050), 5, 4, 0);
		slot = 32;
		break;
	case SND_PCM_FORMAT_S24_LE:
	case SND_PCM_FORMAT_U24_LE:
	case SND_PCM_FORMAT_S32_LE:
	case SND_PCM_FORMAT_U32_LE:
		i2s.cur_formats = 0x14e;
		aud_fld(SND(0x050), 5, 4, 2);
		slot = 64;
		break;
	default:
		return -1;
	}
	aud_fld(SND(0x050), 10, 10, 0);
	aud_fld(SYS(0x148), 31, 23, (uint32_t)(r->pll / r->mclk));
	aud_fld(SND(0x050), 11, 11, p->slave_mode ? 1 : 0);
	aud_fld(SYS(0x148), 9, 0,
		(uint32_t)(r->pll / ((int32_t)p->rate * slot)) & 0x3ff);
	aud_fld(SYS(0x154), 14, 14, 1);
	aud_fld(SND(0x004), 0, 0, 1);
	aud_fld(SND(0x004), 8, 8, 1);
	aud_fld(SND(0x050), 1, 0, i2s.dt_format);
	i2s.refcnt++;
	return 0;
}

static int i2s_hw_free(struct snd_soc_dai *dai)
{
	if (i2s.refcnt > 0)
		i2s.refcnt--;
	if (!i2s.refcnt)
		i2s.srcsel = 0;
	return 0;
}

static int i2s_trigger(struct snd_soc_dai *dai, unsigned int cmd)
{
	return 0;
}

static void sys06c_bits456(int set)
{
	unsigned int b;

	for (b = 4; b <= 6; b++)
		aud_fld(SYS(0x06c), b, b, set ? 1 : 0);
}

static int i2s_ioctl(struct snd_soc_dai *dai, unsigned int cmd, void *arg)
{
	uint32_t src, bit;

	if (cmd == SND_IOCTL_SRC_SEL) {
		if (i2s.refcnt)
			return 0;
		src = *(uint32_t *)arg;
		bit = 1u << (src & 31);	/* shift semantics of the target */
		if (((i2s.srcsel & 1) && bit == 2) ||
		    ((i2s.srcsel & 2) && bit == 1))
			return -16;
		if (bit != 1 && bit != 2)
			return -14;
		if (bit == 1) {
			sys06c_bits456(0);
		} else {
			sys06c_bits456(1);
			aud_fld(SYS(0x08c), 12, 12, 0);
		}
		i2s.srcsel |= bit;
		return 0;
	}
	if (cmd == SND_IOCTL_SRC_SEL_CLEAR) {
		i2s.srcsel = 0;
		sys06c_bits456(0);
		return 0;
	}
	return 0;
}

static int i2s_get_cap(struct snd_soc_dai *dai, struct snd_capability *c)
{
	*c = i2s.cap;		/* status is never set: always the full one */
	return 0;
}

static const struct snd_soc_dai_driver i2s_driver = {
	.hw_params = i2s_hw_params,
	.hw_free = i2s_hw_free,
	.trigger = i2s_trigger,
	.ioctl = i2s_ioctl,
	.get_capability = i2s_get_cap,
};

#define I2S_DAI(var, nm) \
	static struct snd_soc_dai var = { .name = nm, \
		.head = LIST_HEAD_INIT(var.head), .driver = &i2s_driver }
I2S_DAI(i2s_dai0, "i2so-dai");
I2S_DAI(i2s_dai1, "i2so-for-pcmo-dai");
I2S_DAI(i2s_dai2, "i2so-for-pcmi-dai");
I2S_DAI(i2s_dai3, "i2so-for-pcmi0-dai");
I2S_DAI(i2s_dai4, "i2so-for-pcmi1-dai");
I2S_DAI(i2s_dai5, "i2so-for-pcmi2-dai");
I2S_DAI(i2s_dai6, "i2si-dai");

int i2s_dai_init(void)
{
	struct snd_soc_dai *d[7] = { &i2s_dai0, &i2s_dai1, &i2s_dai2,
		&i2s_dai3, &i2s_dai4, &i2s_dai5, &i2s_dai6 };
	uint32_t rates;
	int np, i;

	np = node("/hcrtos/i2s");
	if (np < 0)
		return 0;
	ejtag_check(np);
	if (dt_str_is(np, "format", "lj"))
		i2s.dt_format = 1;
	else if (dt_str_is(np, "format", "rj16"))
		i2s.dt_format = 2;
	else if (dt_str_is(np, "format", "rj24"))
		i2s.dt_format = 3;
	else
		i2s.dt_format = 0;
	if (!dt_u32(np, "rates", &rates))
		i2s.cap.rates = rates;
	i2s.pin_clock = fdt_get_property_pinmux(np, "clock");
	for (i = 0; i < 7; i++)
		snd_soc_register_dai(d[i]);
	return 0;
}

/* ==== 6. S/PDIF-out DAI =============================================== */

static struct {
	int status;
	int last_format;
	struct pinmux_setting *pin_data;
	uint32_t source;
	uint32_t cur_mask;
} spo = { SND_STATUS_STOPPED, -1, NULL, 0, 0xff00 };

struct spo_rate {
	unsigned int rate;
	uint8_t code, ext, fs;
	int fam;
};

static const struct spo_rate spo_rates[] = {
	{ 8000, 1, 0, 6, 1 }, { 11025, 1, 0, 5, 0 }, { 12000, 1, 0, 4, 1 },
	{ 16000, 1, 0, 1, 1 }, { 22050, 4, 0, 0xd, 0 }, { 24000, 6, 0, 9, 1 },
	{ 32000, 3, 0, 3, 1 }, { 44100, 0, 0, 0xf, 0 }, { 48000, 2, 0, 0xb, 1 },
	{ 64000, 0xb, 0, 0, 1 }, { 88200, 8, 0, 0xe, 0 },
	{ 96000, 0xa, 0, 0xa, 1 }, { 128000, 0xb, 2, 0, 1 },
	{ 176400, 0xc, 0, 0xc, 0 }, { 192000, 0xe, 1, 8, 1 },
};

static int spo_dai_hw_params(struct snd_soc_dai *dai,
			     struct snd_pcm_params *p)
{
	const struct spo_rate *r = NULL;
	uint32_t a = 0xab008078, b = 0x89018045, q;
	int raw = p->format == SND_PCM_FORMAT_RAW;
	unsigned int i;

	spo.last_format = p->format;
	LOG("spo dai: rate %u format %d source %u\n", p->rate, (int)p->format,
	    (unsigned int)spo.source);
	if (raw) {
		aud_fld(SND(0x110), 16, 16, p->no_preamble == 0);
		cr_wr16(SND(0x114), p->spo_iec_pc);
		aud_fld(SND(0x160), 1, 1, 1);
		aud_fld(SND(0x104), 17, 17, 0);
		aud_fld(SND(0x110), 6, 6, 0);
		aud_fld(SND(0x118), 16, 16, 1);
		aud_fld(SND(0x110), 5, 5, 0);
		aud_fld(SND(0x110), 4, 4, 1);
		aud_fld(SND(0x110), 3, 0, 4);
		aud_fld(SND(0x110), 20, 20, 1);
	} else {
		aud_fld(SND(0x110), 16, 16, 0);
		cr_wr16(SND(0x114), 0);
		aud_fld(SND(0x160), 1, 1, 0);
		aud_fld(SND(0x104), 17, 17, spo.source != 0);
		aud_fld(SND(0x110), 5, 5, 0);
		aud_fld(SND(0x110), 4, 4, 1);
		aud_fld(SND(0x110), 20, 20, 1);
		aud_fld(SND(0x110), 3, 0, spo.source != 0 ? 4 : 0);
		if (spo.source == SND_SPO_SOURCE_HDMI_RX)
			aud_fld(SYS(0x06c), 13, 11, 1);
	}
	for (i = 0; i < sizeof(spo_rates) / sizeof(spo_rates[0]); i++)
		if (spo_rates[i].rate == p->rate)
			r = &spo_rates[i];
	if (!r)
		return -1;
	aud_fld(SND(0x160), 27, 24, r->code);
	aud_fld(SND(0x160), 31, 30, r->ext);
	a = (a & ~0xf0u) | ((uint32_t)r->fs << 4);
	b = (b & ~0xf0u) | ((uint32_t)r->fs << 4);
	spo.cur_mask = r->fam ? 0xb600 : 0x4900;
	q = (uint32_t)((int32_t)(r->fam ? 294912000 : 270950400) /
		       (int32_t)(p->rate * 128));
	aud_fld(SND(0x118), 16, 16, 1);
	cr_wr8(SND(0x119), (uint8_t)q);
	cr_wr8(SYS(0x14e), (uint8_t)q);
	cr_wr8(SYS(0x14d), (uint8_t)q);
	if (p->pcm_source == SND_SPO_SOURCE_SPODMA || raw) {
		cr_wr32(SYS(0x634), cr_rd32(SYS(0x634)) | 0x10000);
		aud_fld(SND(0x190), 24, 24, 1);
	}
	aud_fld(SND(0x160), 2, 2, 1);
	cr_wr32(SND(0x164), cr_rd32(SND(0x160)));
	if ((p->format >= 2 && p->format <= 5) || p->format == 18 || raw) {
		aud_fld(SND(0x104), 16, 16, 0);
		a = (a & ~0xfu) | 8;
		b = (b & ~0xfu) | 8;
	} else if (p->format >= 6 && p->format <= 13) {
		aud_fld(SND(0x104), 16, 16, 1);
		a = (a & ~0xfu) | 0xb;
		b = (b & ~0xfu) | 0xb;
	} else {
		return -1;
	}
	cr_wr32(SND(0x168), a);
	cr_wr32(SND(0x16c), b);
	LOG("spo dai: status %08x %08x\n", (unsigned int)a, (unsigned int)b);
	return 0;
}

static int spo_dai_hw_free(struct snd_soc_dai *dai)
{
	if (spo.last_format == SND_PCM_FORMAT_RAW ||
	    spo.source == SND_SPO_SOURCE_SPODMA) {
		cr_wr32(SYS(0x634), cr_rd32(SYS(0x634)) & ~0x10000u);
		aud_fld(SND(0x190), 24, 24, 0);
	}
	aud_fld(SND(0x110), 16, 16, 0);
	aud_fld(SND(0x110), 3, 0, 0);
	aud_fld(SYS(0x06c), 13, 11, 0);
	return 0;
}

static int spo_dai_trigger(struct snd_soc_dai *dai, unsigned int cmd)
{
	if (cmd == SND_TRIGGER_START) {
		if (spo.pin_data)
			pinmux_select_setting(spo.pin_data);
		aud_fld(SND(0x004), 1, 1, 1);
		aud_fld(SND(0x004), 9, 9, 1);
	}
	spo.status = status_of(spo.status, cmd);
	return 0;
}

static int spo_dai_ioctl(struct snd_soc_dai *dai, unsigned int cmd,
			 void *arg)
{
	if (cmd == SND_IOCTL_SRC_SEL)
		spo.source = *(uint32_t *)arg;
	else if (cmd == SND_IOCTL_SRC_SEL_CLEAR)
		spo.source = 0;
	return 0;
}

static int spo_dai_get_cap(struct snd_soc_dai *dai, struct snd_capability *c)
{
	return cap_current(spo.status, spo.cur_mask, AUD_FORMATS_ALL, c);
}

static const struct snd_soc_dai_driver spo_dai_driver = {
	.hw_params = spo_dai_hw_params,
	.hw_free = spo_dai_hw_free,
	.trigger = spo_dai_trigger,
	.ioctl = spo_dai_ioctl,
	.get_capability = spo_dai_get_cap,
};

static struct snd_soc_dai spo_dai = {
	.name = "spo-dai",
	.head = LIST_HEAD_INIT(spo_dai.head),
	.driver = &spo_dai_driver,
};

int spo_dai_init(void)
{
	int np = node("/hcrtos/spdif-out");

	if (np < 0)
		return 0;
	spo.pin_data = fdt_get_property_pinmux(np, "data");
	ejtag_check(np);
	return snd_soc_register_dai(&spo_dai);
}

/* ==== 7. HDMI audio DAI =============================================== */

#define HDMI_TX_AUDIO_EN	0xb882c00fu

static struct {
	int status;
	int mute;
} hda;

static void hda_bit(int on)
{
	uint8_t v = cr_rd8(HDMI_TX_AUDIO_EN);

	cr_wr8(HDMI_TX_AUDIO_EN, on ? (v | 1) : (v & ~1));
}

/* critical section unless called from an interrupt (section 7) */
static int hda_enter(void)
{
	int isr = xPortIsInISR() ? 1 : 0;

	if (!isr)
		taskENTER_CRITICAL();
	return isr;
}

static void hda_exit(int isr)
{
	if (!isr)
		taskEXIT_CRITICAL();
}

static int hda_trigger(struct snd_soc_dai *dai, unsigned int cmd)
{
	int isr;

	switch (cmd) {
	case SND_TRIGGER_START:
		isr = hda_enter();
		hda.status = 1;
		if (!hda.mute)
			hda_bit(1);
		hda_exit(isr);
		break;
	case SND_TRIGGER_STOP:
		isr = hda_enter();
		hda.status = 0;
		if (!hda.mute)
			hda_bit(0);
		hda_exit(isr);
		break;
	case SND_TRIGGER_PAUSE_PUSH:
		hda.status = 2;
		break;
	case SND_TRIGGER_PAUSE_RELEASE:
		hda.status = 1;
		break;
	}
	return 0;
}

static int hda_ioctl(struct snd_soc_dai *dai, unsigned int cmd, void *arg)
{
	if (cmd != SND_IOCTL_SET_HDMI_MUTE)
		return 0;
	int isr;

	hda.mute = (int)(uintptr_t)arg;
	isr = hda_enter();
	if (hda.mute || hda.status == 0)
		hda_bit(0);
	else if (hda.status == 1)
		hda_bit(1);
	hda_exit(isr);
	return 0;
}

static int dai_zero(struct snd_soc_dai *dai)
{
	return 0;
}

static int dai_params_zero(struct snd_soc_dai *dai, struct snd_pcm_params *p)
{
	return 0;
}

static int hda_get_cap(struct snd_soc_dai *dai, struct snd_capability *c)
{
	c->rates = 0xffff;
	c->formats = AUD_FORMATS_ALL;
	return 0;
}

static const struct snd_soc_dai_driver hda_driver = {
	.hw_params = dai_params_zero,
	.hw_free = dai_zero,
	.trigger = hda_trigger,
	.ioctl = hda_ioctl,
	.get_capability = hda_get_cap,
};

#define HDA_DAI(var, nm) \
	static struct snd_soc_dai var = { .name = nm, \
		.head = LIST_HEAD_INIT(var.head), .driver = &hda_driver }
HDA_DAI(hda_dai0, "hdmi-audio-for-i2so-dai");
HDA_DAI(hda_dai1, "hdmi-audio-for-spo-dai");
HDA_DAI(hda_dai2, "hdmi-audio-for-hdmitx-dai");

int hdmi_audio_dai_init(void)
{
	if (node("/hcrtos/hdmi") < 0)
		return 0;
	snd_soc_register_dai(&hda_dai0);
	snd_soc_register_dai(&hda_dai1);
	snd_soc_register_dai(&hda_dai2);
	return 0;
}

/* ==== 7. PWM DAC DAI ================================================== */

static int pwm_trigger(struct snd_soc_dai *dai, unsigned int cmd)
{
	return 0;
}

static int pwm_ioctl(struct snd_soc_dai *dai, unsigned int cmd, void *arg)
{
	return 0;
}

static int pwm_get_cap(struct snd_soc_dai *dai, struct snd_capability *c)
{
	c->rates = 0xffff;
	c->formats = 0x157;
	return 0;
}

static const struct snd_soc_dai_driver pwm_driver = {
	.hw_params = dai_params_zero,
	.hw_free = dai_zero,
	.trigger = pwm_trigger,
	.ioctl = pwm_ioctl,
	.get_capability = pwm_get_cap,
};

static struct snd_soc_dai pwm_dai = {
	.name = "pwm-dac-dai",
	.head = LIST_HEAD_INIT(pwm_dai.head),
	.driver = &pwm_driver,
};

int pwm_dai_init(void)
{
	if (node("/hcrtos/pwm-dac") < 0)
		return 0;
	aud_fld(DAC(0x000), 10, 10, 0);
	aud_fld(DAC(0x000), 9, 9, 1);
	aud_fld(DAC(0x000), 8, 8, 1);
	aud_fld(DAC(0x000), 15, 14, 0);
	aud_fld(DAC(0x000), 22, 22, 0);
	aud_fld(DAC(0x000), 23, 23, 1);
	aud_fld(DAC(0x000), 17, 17, 0);
	aud_fld(DAC(0x000), 18, 18, 1);
	aud_fld(DAC(0x000), 20, 20, 0);
	aud_fld(DAC(0x000), 27, 24, 0);
	aud_fld(DAC(0x000), 27, 24, 2);
	aud_fld(DAC(0x000), 30, 28, 4);
	aud_fld(DAC(0x000), 23, 23, 0);
	aud_fld(DAC(0x000), 18, 18, 0);
	return snd_soc_register_dai(&pwm_dai);
}

/* ==== 7. HTX (HDMI-RX audio) DAI and platform ========================= */

static struct {
	int refcnt;
	int status;
} htx;

static int htx_hw_params(struct snd_soc_dai *dai, struct snd_pcm_params *p)
{
	aud_fld(SYS(0x08c), 12, 12, 0);
	aud_fld(SYS(0x448), 23, 23, 1);
	htx.refcnt++;
	return 0;
}

static int htx_hw_free(struct snd_soc_dai *dai)
{
	htx.refcnt--;
	if (htx.refcnt == 0) {
		aud_fld(SYS(0x448), 23, 23, 0);
		aud_fld(SYS(0x08c), 12, 12, 1);
	}
	return 0;
}

static int htx_trigger(struct snd_soc_dai *dai, unsigned int cmd)
{
	htx.status = status_of(htx.status, cmd);
	return 0;
}

static int htx_get_cap(struct snd_soc_dai *dai, struct snd_capability *c)
{
	return cap_current(htx.status, 0xffff, AUD_FORMATS_ALL, c);
}

static const struct snd_soc_dai_driver htx_dai_driver = {
	.hw_params = htx_hw_params,
	.hw_free = htx_hw_free,
	.trigger = htx_trigger,
	.ioctl = dai_ioctl_nop,
	.get_capability = htx_get_cap,
};

static struct snd_soc_dai htx_dai = {
	.name = "htx-dai",
	.head = LIST_HEAD_INIT(htx_dai.head),
	.driver = &htx_dai_driver,
};

int htx_dai_init(void)
{
	if (node("/hcrtos/hdmi_rx") < 0)
		return 0;
	return snd_soc_register_dai(&htx_dai);
}

static struct {
	struct snd_pcm_params params;
	int refcnt;
} htxp;

static int htxp_hw_params(struct snd_soc_platform *pl,
			  struct snd_pcm_params *p)
{
	htxp.params = *p;
	work_notifier_signal2(SND_EVENT_AUDIO_INFO, NULL,
			      (unsigned long)&htxp.params);
	htxp.refcnt++;
	return 0;
}

static int htxp_hw_free(struct snd_soc_platform *pl)
{
	htxp.refcnt--;
	if (htxp.refcnt == 0)
		memset(&htxp.params, 0, sizeof(htxp.params));
	return 0;
}

static int htxp_trigger(struct snd_soc_platform *pl, unsigned int cmd)
{
	return 0;
}

static int htxp_ioctl(struct snd_soc_platform *pl, unsigned int cmd,
		      void *arg)
{
	return -1;
}

static int htxp_transfer(struct snd_soc_platform *pl, struct snd_xfer *x)
{
	return 0;
}

static snd_pcm_uframes_t htxp_avail(struct snd_soc_platform *pl)
{
	return 0xffff;
}

static const struct snd_soc_platform_driver htxp_driver = {
	.hw_params = htxp_hw_params,
	.hw_free = htxp_hw_free,
	.trigger = htxp_trigger,
	.ioctl = htxp_ioctl,
	.transfer = htxp_transfer,
	.get_avail = htxp_avail,
};

static const struct snd_soc_dai_link_component htx_links[] = {
	{ "htx" }, { "htx-dai" },
};

static struct snd_soc_platform htx_platform = {
	.name = "htx-platform",
	.devname = "htx",
	.head = LIST_HEAD_INIT(htx_platform.head),
	.dais = LIST_HEAD_INIT(htx_platform.dais),
	.direction = SND_STREAM_PLAYBACK,
	.driver = &htxp_driver,
	.dailinks = htx_links,
	.num_dailinks = 2,
};

int htx_platform_init(void)
{
	if (node("/hcrtos/hdmi_rx") < 0)
		return 0;
	return snd_soc_register_platform(&htx_platform);
}

/* ==== 8. PCMI DAI registration and card links ======================== */

static struct pinmux_setting *pcmi_clock[3];

/* The PCMI DAIs are registered as specified (section 8); their clocking
 * belongs to the capture side, which is not specified yet: hw_params fails
 * loudly instead of pretending to configure anything. */
static int pcmi_hw_params(struct snd_soc_dai *dai, struct snd_pcm_params *p)
{
	LOG("%s: capture path not implemented (clean-room libauddrv)\n",
	    dai->name);
	return -1;
}

static const struct snd_soc_dai_driver pcmi_driver = {
	.hw_params = pcmi_hw_params,
	.hw_free = dai_zero,
	.trigger = pwm_trigger,
	.ioctl = pwm_ioctl,
	.get_capability = pwm_get_cap,
};

#define PCMI_DAI(var, nm) \
	static struct snd_soc_dai var = { .name = nm, \
		.head = LIST_HEAD_INIT(var.head), .driver = &pcmi_driver }
PCMI_DAI(pcmi_dai_s, "pcmi-dai");
PCMI_DAI(pcmi1_dai_s, "pcmi1-dai");
PCMI_DAI(pcmi2_dai_s, "pcmi2-dai");

static int pcmi_reg(const char *path, int i, struct snd_soc_dai *d)
{
	int np = node(path);

	if (np < 0)
		return 0;
	pcmi_clock[i] = fdt_get_property_pinmux(np, "clock");
	return snd_soc_register_dai(d);
}

int pcmi_dai_init(void)
{
	return pcmi_reg("/hcrtos/pcmi", 0, &pcmi_dai_s);
}

int pcmi1_dai_init(void)
{
	return pcmi_reg("/hcrtos/pcmi1", 1, &pcmi1_dai_s);
}

int pcmi2_dai_init(void)
{
	return pcmi_reg("/hcrtos/pcmi2", 2, &pcmi2_dai_s);
}

static const struct snd_soc_dai_link_component link1_dais[] = {
	{ "apll-dai" },
};

static const struct snd_soc_dai_link_component link1_platforms[] = {
	{ "i2so-platform" }, { "spo-platform" }, { "tdmi-platform" },
	{ "pdmi0-platform" }, { "i2si-platform" }, { "pcmo-platform" },
	{ "htx-platform" }, { "pcmi-platform" }, { "pcmi0-platform" },
	{ "pcmi1-platform" }, { "pcmi2-platform" }, { "i2si0-platform" },
	{ "i2si1-platform" }, { "i2si2-platform" },
};

static const struct snd_soc_dai_link_component link2_platforms[] = {
	{ "spin-platform" },
};

static struct snd_soc_dai_link link1 = {
	.dais = link1_dais,
	.num_dais = 1,
	.platforms = link1_platforms,
	.num_platforms = 14,
};

static struct snd_soc_dai_link link2 = {
	.dais = NULL,
	.num_dais = 0,
	.platforms = link2_platforms,
	.num_platforms = 1,
};

int hc16xx_link_init(void)
{
	int ret = snd_soc_register_card(&link1);

	if (ret)
		return ret;
	return snd_soc_register_card(&link2);
}
