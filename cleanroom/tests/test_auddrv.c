// SPDX-License-Identifier: GPL-2.0-only
/*
 * clean-room acceptance tests for libauddrv (playback output path).
 *
 * - specs/libauddrv.md section 13, vector groups 1-7, write for write
 *   (address, width, value) on a register file that is all zero before
 *   each vector;
 * - behaviour of sections 4-10 that the vectors do not pin down: rate
 *   helpers, gain table, SRC_SEL rules, HDMI-audio bit, 32-byte remainder,
 *   ring wrap, sync-mode-2 header and STC start, get_avail, interrupt
 *   events, mute/fade, drain, S/PDIF bypass, record, stubs;
 * - a chime smoke test that drives the DAIs and both platforms in the
 *   order the SDK sound core uses for the loader's showlogo chime
 *   (48 kHz S16 stereo, 256-frame periods x 4, S/PDIF in bypass) and
 *   checks that every sample reaches the ring in order.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "harness/test.h"
#include "harness/regfile.h"
#include "aud_sdk.h"

TEST_GLOBALS;

#define SNDB	0xb880a000u
#define SYSB	0xb8800000u
#define DACB	0xb880b000u

/* ===================== SDK service mocks ===================== */

static const char *dt_nodes[16];
static int dt_n;
static struct { const char *node, *prop, *val; } dt_strs[8];
static int dt_ns;
static struct { const char *node, *prop; uint32_t val; } dt_u32s[8];
static int dt_nu;
static struct pinmux_setting pm_mute = { 1, { { 0, 42 } } };
static int pm_mute_present, n_pinmux_sel;

static void dt_reset(void)
{
	dt_n = dt_ns = dt_nu = 0;
	pm_mute_present = 0;
}

static void dt_add(const char *p)
{
	dt_nodes[dt_n++] = p;
}

static const char *node_of(int np)
{
	return np >= 100 && np < 100 + dt_n ? dt_nodes[np - 100] : "";
}

int fdt_node_probe_by_path(const char *path)
{
	int i;

	for (i = 0; i < dt_n; i++)
		if (!strcmp(dt_nodes[i], path))
			return 100 + i;
	return -1;
}

int fdt_get_property_string_index(int np, const char *name, int index,
				  const char **out)
{
	int i;

	for (i = 0; i < dt_ns; i++)
		if (!strcmp(dt_strs[i].node, node_of(np)) &&
		    !strcmp(dt_strs[i].prop, name)) {
			*out = dt_strs[i].val;
			return 0;
		}
	return -1;
}

int fdt_get_property_u_32_index(int np, const char *name, int index,
				u32 *out)
{
	int i;

	for (i = 0; i < dt_nu; i++)
		if (!strcmp(dt_u32s[i].node, node_of(np)) &&
		    !strcmp(dt_u32s[i].prop, name)) {
			*out = dt_u32s[i].val;
			return 0;
		}
	return -1;
}

struct pinmux_setting *fdt_get_property_pinmux(int np, const char *name)
{
	if (pm_mute_present && !strcmp(name, "mute") &&
	    !strcmp(node_of(np), "/hcrtos/i2so"))
		return &pm_mute;
	return NULL;
}

int pinmux_select_setting(struct pinmux_setting *s)
{
	n_pinmux_sel++;
	return 0;
}

static int gpio_cfg_pad = -1, gpio_cfg_dir = -1, gpio_pad = -1, gpio_val = -1;
static int gpio_writes;

int gpio_configure(int pad, int pinset)
{
	gpio_cfg_pad = pad;
	gpio_cfg_dir = pinset;
	return 0;
}

void gpio_set_output(int pad, bool val)
{
	gpio_pad = pad;
	gpio_val = val;
	gpio_writes++;
}

static size_t flushed;
void cache_flush(void *src, uint32_t len)
{
	flushed += len;
}

static void (*isr_fn[4])(cr_irqarg_t);
static cr_irqarg_t isr_arg[4];
static int n_isr;
int xPortInterruptInstallISR(uint32_t irq, void (*isr)(cr_irqarg_t),
			     cr_irqarg_t param)
{
	CHECK_EQ(irq, 13);
	isr_fn[n_isr] = isr;
	isr_arg[n_isr++] = param;
	return 0;
}

static int in_isr_flag;
int xPortIsInISR(void)
{
	return in_isr_flag;
}

static struct work_s *pend_work;
static int n_work_queued;
int work_queue(int qid, struct work_s *work, worker_t worker, void *arg,
	       long delay)
{
	CHECK_EQ(qid, 2);
	work->worker = worker;
	work->arg = arg;
	pend_work = work;
	n_work_queued++;
	return 0;
}

static void run_work(void)
{
	struct work_s *w = pend_work;
	worker_t fn;

	if (!w || !w->worker)
		return;
	fn = w->worker;
	w->worker = NULL;
	pend_work = NULL;
	fn(w->arg);
}

static struct { unsigned int ev; void *q; unsigned long param; } sig[64];
static int n_sig;
void work_notifier_signal(unsigned int evtype, void *qualifier)
{
	if (n_sig < 64) {
		sig[n_sig].ev = evtype;
		sig[n_sig].q = qualifier;
		sig[n_sig++].param = 0;
	}
}

void work_notifier_signal2(unsigned int evtype, void *qualifier,
			   unsigned long param)
{
	if (n_sig < 64) {
		sig[n_sig].ev = evtype;
		sig[n_sig].q = qualifier;
		sig[n_sig++].param = param;
	}
}

static void (*on_wait)(void);
void init_completion(struct completion *x)
{
	x->done = 0;
}

void complete(struct completion *x)
{
	x->done++;
}

static unsigned long last_wait_timeout;
unsigned long wait_for_completion_timeout(struct completion *x,
					  unsigned long timeout)
{
	last_wait_timeout = timeout;
	if (!x->done && on_wait)
		on_wait();
	if (x->done) {
		x->done--;
		return 1;
	}
	return 0;
}

static int evg_obj, evg_live;
static uint32_t evg_bits, evg_wait_bits;
EventGroupHandle_t xEventGroupCreate(void)
{
	evg_live++;
	return &evg_obj;
}

/* runs "during" a delete: what an interrupt on the shared line would do */
static void (*on_evg_delete)(void);
static int evg_uaf;
void vEventGroupDelete(EventGroupHandle_t g)
{
	evg_live--;
	if (on_evg_delete)
		on_evg_delete();
}

uint32_t xEventGroupWaitBits(EventGroupHandle_t g, uint32_t bits, int clear,
			     int all, uint32_t ticks)
{
	evg_wait_bits = bits;
	CHECK_EQ(ticks, 5000);
	return evg_bits;
}

int xEventGroupSetBitsFromISR(EventGroupHandle_t g, uint32_t bits, void *w)
{
	if (evg_live <= 0)
		evg_uaf++;		/* group already deleted */
	evg_bits |= bits;
	return 1;
}

static int kshm_obj, kshm_live, kshm_fail;
static size_t kshm_size, kshm_used;
kshm_handle_t kshm_create(size_t size)
{
	if (kshm_fail)
		return NULL;
	kshm_live++;
	kshm_size = size;
	kshm_used = 0;
	return &kshm_obj;
}

int kshm_destroy(kshm_handle_t hdl)
{
	kshm_live--;
	return 0;
}

size_t kshm_get_free_size(kshm_handle_t hdl)
{
	return kshm_size - kshm_used;
}

int kshm_write(kshm_handle_t hdl, void *buf, size_t size)
{
	kshm_used += size;
	return (int)size;
}

static const char *reg_path[4];
static const void *reg_fops[4];
static int n_reg;
int register_driver(const char *path, const void *fops, int mode, void *p)
{
	CHECK_EQ(mode, 0666);
	reg_path[n_reg] = path;
	reg_fops[n_reg++] = fops;
	return 0;
}

int unregister_driver(const char *path)
{
	return 0;
}

static enum AVSYNC_STATUS sync_answer = AVSYNC_NORMAL;
static uint32_t last_check_tick, last_stc_update, last_stc_set;
static int n_stc_update, n_stc_set;
enum AVSYNC_STATUS avsync_audio_sync_check(enum AVSYNC_STCID id,
					   uint32_t tick)
{
	last_check_tick = tick;
	return sync_answer;
}

void avsync_audio_update_stc(enum AVSYNC_STCID id, uint32_t tick)
{
	last_stc_update = tick;
	n_stc_update++;
}

void avsync_set_stc_tick(enum AVSYNC_STCID id, uint32_t tick)
{
	last_stc_set = tick;
	n_stc_set++;
}

static struct snd_soc_dai *dais[32];
static int ndais;
int snd_soc_register_dai(struct snd_soc_dai *d)
{
	dais[ndais++] = d;
	return 0;
}

static struct snd_soc_platform *plats[8];
static int nplats;
int snd_soc_register_platform(struct snd_soc_platform *p)
{
	plats[nplats++] = p;
	return 0;
}

static struct snd_soc_dai_link *cards[4];
static int ncards;
int snd_soc_register_card(struct snd_soc_dai_link *l)
{
	cards[ncards++] = l;
	return 0;
}

static struct snd_soc_dai *dai(const char *name)
{
	int i;

	for (i = ndais - 1; i >= 0; i--)
		if (!strcmp(dais[i]->name, name))
			return dais[i];
	printf("  no dai %s\n", name);
	exit(2);
}

static struct snd_soc_platform *plat(const char *name)
{
	int i;

	for (i = 0; i < nplats; i++)
		if (!strcmp(plats[i]->name, name))
			return plats[i];
	return NULL;
}

/* library entry points not in aud_sdk.h */
int apll_dai_init(void);
int i2s_dai_init(void);
int spo_dai_init(void);
int spo_platform_init(void);
int hdmi_audio_dai_init(void);
int pwm_dai_init(void);
int htx_dai_init(void);
int htx_platform_init(void);
int pcmi_dai_init(void);
int pcmi1_dai_init(void);
int pcmi2_dai_init(void);
int hc16xx_link_init(void);
int auddec_driver_init(void);
int audsink_driver_init(void);
int aud_stub_open(const char *dev);
struct snd_soc_platform *cr_aud_spo_platform(void);
void cr_aud_i2so_isr(void);

/* the SDK's i2so platform object (drivers/aplatform/i2so_platform_reg.c) */
static const struct snd_soc_dai_link_component i2so_links[] = {
	{ "i2so-dai" }, { "cjc8990-for-i2so-dai" }, { "cs4344-dac-dai" },
	{ "8988-dac-dai" }, { "i2so-codec" }, { "pwm-dac-dai" },
	{ "cjc8988-for-i2so-dai" }, { "hdmi-audio-for-i2so-dai" },
};
static struct snd_soc_platform i2so_pl = {
	.name = "i2so-platform",
	.devname = "i2so",
	.direction = SND_STREAM_PLAYBACK,
	.driver = &i2so_platform_driver,
	.priv = &i2so_platform_dev,
	.dailinks = i2so_links,
	.num_dailinks = 8,
};

/* ===================== write-log comparison ===================== */

struct w {
	unsigned int width;
	uint32_t addr;
	uint32_t val;
	int any;		/* value not compared (buffer address) */
};

#define W32(a, v) { 4, (a), (v), 0 }
#define W16(a, v) { 2, (a), (v), 0 }
#define W8(a, v)  { 1, (a), (v), 0 }
#define WANY(a)   { 4, (a), 0, 1 }

static int expect_writes(const char *what, const struct w *e, size_t n)
{
	size_t i, k = 0;
	int bad = 0;

	for (i = 0; i < rf_log_count(); i++) {
		const struct rf_access *a = rf_log(i);

		if (!a->write)
			continue;
		if (k < n && !bad &&
		    (a->addr != e[k].addr || a->width != e[k].width ||
		     (!e[k].any && a->val != e[k].val))) {
			printf("  FAIL %s: write %zu is W%u %#lx=%#x, want W%u "
			       "%#x=%#x\n", what, k, a->width * 8,
			       (unsigned long)a->addr, (unsigned int)a->val,
			       e[k].width * 8, (unsigned int)e[k].addr,
			       (unsigned int)e[k].val);
			bad = 1;
		}
		k++;
	}
	if (!bad && k != n) {
		printf("  FAIL %s: %zu writes, want %zu\n", what, k, n);
		bad = 1;
	}
	cr_test_checks++;
	if (bad)
		cr_test_failures++;
	return !bad;
}

static const struct rf_access *nth_write(size_t k)
{
	size_t i;

	for (i = 0; i < rf_log_count(); i++)
		if (rf_log(i)->write && k-- == 0)
			return rf_log(i);
	return NULL;
}

static size_t n_writes(void)
{
	size_t i, k = 0;

	for (i = 0; i < rf_log_count(); i++)
		k += rf_log(i)->write ? 1 : 0;
	return k;
}

static struct snd_pcm_params P(unsigned int rate, int fmt, int ch, int bits)
{
	struct snd_pcm_params p;

	memset(&p, 0, sizeof(p));
	p.rate = rate;
	p.format = fmt;
	p.channels = (uint8_t)ch;
	p.bitdepth = (uint8_t)bits;
	return p;
}

/* ===================== vector group 1: apll ===================== */

static void apll_run(uint32_t chip, unsigned int rate, const struct w *e,
		     size_t n, const char *what)
{
	struct snd_soc_dai *a = dai("apll-dai");
	struct snd_pcm_params p = P(rate, SND_PCM_FORMAT_S16_LE, 2, 16);

	rf_reset();
	rf_poke32(SYSB, chip << 16);
	CHECK_EQ(a->driver->hw_params(a, &p), 0);
	expect_writes(what, e, n);
	CHECK_EQ(a->driver->hw_free(a), 0);
}

static void v1_apll(void)
{
	static const struct w e48[] = {
		W16(SYSB + 0x47a, 0x158), W16(SYSB + 0x478, 0x7),
		W32(SYSB + 0x470, 0x10000), W32(SYSB + 0x470, 0x210000),
		W32(SYSB + 0x470, 0x210000), W32(SYSB + 0x474, 0x106000) };
	static const struct w e441[] = {
		W16(SYSB + 0x47a, 0x13c), W16(SYSB + 0x478, 0x7),
		W32(SYSB + 0x470, 0x10000), W32(SYSB + 0x470, 0x210000),
		W32(SYSB + 0x470, 0x210000), W32(SYSB + 0x474, 0x1b6000) };
	static const struct w e8k[] = {
		W16(SYSB + 0x47a, 0x158), W16(SYSB + 0x478, 0x7),
		W32(SYSB + 0x470, 0x20000), W32(SYSB + 0x470, 0x220000),
		W32(SYSB + 0x470, 0x220000), W32(SYSB + 0x474, 0x106000) };
	static const struct w e1512[] = {
		W16(SYSB + 0x47a, 0x11c), W16(SYSB + 0x478, 0xd),
		W32(SYSB + 0x470, 0x10000), W32(SYSB + 0x470, 0x210000) };
	struct snd_soc_dai *a = dai("apll-dai");
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	struct snd_capability c;

	apll_run(0x1600, 48000, e48, 6, "apll 48000");
	apll_run(0x1600, 44100, e441, 6, "apll 44100");
	apll_run(0x1600, 8000, e8k, 6, "apll 8000");
	apll_run(0x1600, 384000, NULL, 0, "apll 384000");
	apll_run(0x1512, 48000, e1512, 4, "apll 1512 48000");

	/* second user: the Hz value is tested against the rate mask */
	rf_reset();
	rf_poke32(SYSB, 0x1600u << 16);
	CHECK_EQ(a->driver->hw_params(a, &p), 0);
	rf_log_clear();
	CHECK_EQ(a->driver->hw_params(a, &p), 0);	/* 0xbb80 & 0xb6da */
	p.rate = 1;
	CHECK_EQ(a->driver->hw_params(a, &p), -1);	/* 1 & 0xb6da == 0 */
	CHECK_EQ(n_writes(), 0);
	a->driver->trigger(a, SND_TRIGGER_START);
	a->driver->get_capability(a, &c);
	CHECK_EQ(c.rates, 0xb6da);
	CHECK_EQ(c.formats, AUD_FORMATS_ALL);
	a->driver->trigger(a, SND_TRIGGER_STOP);
	a->driver->get_capability(a, &c);
	CHECK_EQ(c.rates, 0xffff);
	a->driver->hw_free(a);
	a->driver->hw_free(a);
	a->driver->hw_free(a);
	a->driver->hw_free(a);		/* extra free stays at 0 */
	a->driver->trigger(a, SND_TRIGGER_START);
	a->driver->get_capability(a, &c);
	CHECK_EQ(c.rates, 0xffff);	/* mask reset at count 0 */
	a->driver->trigger(a, SND_TRIGGER_STOP);
}

/* ===================== vector group 2: i2s ===================== */

static void i2s_run(unsigned int rate, int fmt, uint32_t f, uint32_t hi,
		    uint32_t lo, const char *what)
{
	struct snd_soc_dai *d = dai("i2so-dai");
	struct snd_pcm_params p = P(rate, fmt, 2,
				    fmt == SND_PCM_FORMAT_S16_LE ? 16 : 24);
	const struct w e[] = {
		W32(SNDB + 0x050, f), W32(SNDB + 0x050, f),
		W32(SYSB + 0x148, hi), W32(SNDB + 0x050, f),
		W32(SYSB + 0x148, hi | lo), W32(SYSB + 0x154, 0x4000),
		W32(SNDB + 0x004, 0x1), W32(SNDB + 0x004, 0x101),
		W32(SNDB + 0x050, f) };

	rf_reset();
	CHECK_EQ(d->driver->hw_params(d, &p), 0);
	expect_writes(what, e, 9);
	CHECK_EQ(d->driver->hw_free(d), 0);
}

static void v2_i2s(void)
{
	struct snd_soc_dai *d = dai("i2si-dai"), *d0 = dai("i2so-dai");
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	struct snd_capability c;

	i2s_run(48000, SND_PCM_FORMAT_S16_LE, 0, 0x08000000, 0xc0,
		"i2s 48000 S16");
	i2s_run(48000, SND_PCM_FORMAT_S24_LE, 0x20, 0x08000000, 0x60,
		"i2s 48000 S24");
	i2s_run(8000, SND_PCM_FORMAT_S16_LE, 0, 0x12000000, 0x240,
		"i2s 8000 S16");
	i2s_run(128000, SND_PCM_FORMAT_S24_LE, 0x20, 0x03000000, 0x24,
		"i2s 128000 S24");
	i2s_run(5512, SND_PCM_FORMAT_S16_LE, 0, 0x06000000, 0x300,
		"i2s 5512 S16");

	/* every row of the divider table (16-bit slots) */
	{
		static const unsigned int r[] = { 5512, 8000, 11025, 12000,
			16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200,
			96000, 128000, 176400, 192000 };
		static const unsigned int m[] = { 12, 36, 21, 32, 24, 16, 16,
			24, 16, 16, 24, 8, 8, 6, 8, 8 };
		static const unsigned int b[] = { 768, 576, 768, 768, 576,
			384, 384, 288, 192, 192, 144, 96, 96, 72, 48, 48 };
		unsigned int i;

		for (i = 0; i < 16; i++) {
			rf_reset();
			p = P(r[i], SND_PCM_FORMAT_S16_LE, 2, 16);
			CHECK_EQ(d0->driver->hw_params(d0, &p), 0);
			CHECK_EQ(rf_peek32(SYSB + 0x148) >> 23, m[i]);
			CHECK_EQ(rf_peek32(SYSB + 0x148) & 0x3ff, b[i] & 0x3ff);
			d0->driver->hw_free(d0);
			p.format = SND_PCM_FORMAT_S32_LE;
			p.bitdepth = 32;
			rf_reset();
			CHECK_EQ(d0->driver->hw_params(d0, &p), 0);
			CHECK_EQ(rf_peek32(SYSB + 0x148) & 0x3ff, b[i] / 2);
			d0->driver->hw_free(d0);
		}
	}

	/* unsupported rate / format; aliases share one state */
	rf_reset();
	p = P(44000, SND_PCM_FORMAT_S16_LE, 2, 16);
	CHECK_EQ(d0->driver->hw_params(d0, &p), -1);
	CHECK_EQ(n_writes(), 0);
	p = P(48000, SND_PCM_FORMAT_S16_BE, 2, 16);
	CHECK_EQ(d0->driver->hw_params(d0, &p), -1);
	CHECK_EQ(n_writes(), 0);
	p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	CHECK_EQ(d0->driver->hw_params(d0, &p), 0);
	rf_log_clear();
	CHECK_EQ(d->driver->hw_params(d, &p), 0);	/* referenced: no-op */
	CHECK_EQ(n_writes(), 0);

	/* SRC_SEL while referenced: ignored */
	{
		uint32_t src = 1;

		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL, &src), 0);
		CHECK_EQ(n_writes(), 0);
	}
	d0->driver->hw_free(d0);
	d0->driver->hw_free(d0);	/* count 0: selection cleared */

	/* SRC_SEL rules */
	{
		uint32_t src;

		rf_reset();
		rf_poke32(SYSB + 0x06c, 0x70);
		src = 0;
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL, &src), 0);
		CHECK_EQ(n_writes(), 3);	/* bits 4, 5, 6 one at a time */
		CHECK_EQ(rf_peek32(SYSB + 0x06c), 0);
		src = 1;
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL, &src), -16);
		src = 2;
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL, &src), -14);
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL_CLEAR, NULL),
			 0);
		rf_reset();
		rf_poke32(SYSB + 0x08c, 0x1000);
		src = 1;
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL, &src), 0);
		CHECK_EQ(n_writes(), 4);
		CHECK_EQ(rf_peek32(SYSB + 0x06c), 0x70);
		CHECK_EQ(rf_peek32(SYSB + 0x08c), 0);
		src = 0;
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL, &src), -16);
		CHECK_EQ(d0->driver->ioctl(d0, SND_IOCTL_SRC_SEL_CLEAR, NULL),
			 0);
		CHECK_EQ(rf_peek32(SYSB + 0x06c), 0);
	}
	d->driver->get_capability(d, &c);
	CHECK_EQ(c.rates, 0x300);
	CHECK_EQ(c.formats, 0x1557);
}

/* ===================== vector group 3: spo DAI ===================== */

static void v3_spo(void)
{
	static const struct w pcm48[] = {
		W32(SNDB + 0x110, 0), W16(SNDB + 0x114, 0),
		W32(SNDB + 0x160, 0), W32(SNDB + 0x104, 0),
		W32(SNDB + 0x110, 0), W32(SNDB + 0x110, 0x10),
		W32(SNDB + 0x110, 0x100010), W32(SNDB + 0x110, 0x100010),
		W32(SNDB + 0x160, 0x2000000), W32(SNDB + 0x160, 0x2000000),
		W32(SNDB + 0x118, 0x10000), W8(SNDB + 0x119, 0x30),
		W8(SYSB + 0x14e, 0x30), W8(SYSB + 0x14d, 0x30),
		W32(SNDB + 0x160, 0x2000004), W32(SNDB + 0x164, 0x2000004),
		W32(SNDB + 0x104, 0), W32(SNDB + 0x168, 0xab0080b8),
		W32(SNDB + 0x16c, 0x890180b8) };
	static const struct w raw48[] = {
		W32(SNDB + 0x110, 0x10000), W16(SNDB + 0x114, 0xb),
		W32(SNDB + 0x160, 0x2), W32(SNDB + 0x104, 0),
		W32(SNDB + 0x110, 0x10000), W32(SNDB + 0x118, 0x10000),
		W32(SNDB + 0x110, 0x10000), W32(SNDB + 0x110, 0x10010),
		W32(SNDB + 0x110, 0x10014), W32(SNDB + 0x110, 0x110014),
		W32(SNDB + 0x160, 0x2000002), W32(SNDB + 0x160, 0x2000002),
		W32(SNDB + 0x118, 0x10000), W8(SNDB + 0x119, 0x30),
		W8(SYSB + 0x14e, 0x30), W8(SYSB + 0x14d, 0x30),
		W32(SYSB + 0x634, 0x10000), W32(SNDB + 0x190, 0x1000000),
		W32(SNDB + 0x160, 0x2000006), W32(SNDB + 0x164, 0x2000006),
		W32(SNDB + 0x104, 0), W32(SNDB + 0x168, 0xab0080b8),
		W32(SNDB + 0x16c, 0x890180b8) };
	struct snd_soc_dai *d = dai("spo-dai");
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	uint32_t src = 0;
	size_t i, n;

	d->driver->ioctl(d, SND_IOCTL_SRC_SEL, &src);
	rf_reset();
	CHECK_EQ(d->driver->hw_params(d, &p), 0);
	expect_writes("spo 48000 PCM", pcm48, 19);
	d->driver->hw_free(d);

	rf_reset();
	p.rate = 192000;
	CHECK_EQ(d->driver->hw_params(d, &p), 0);
	CHECK_EQ(nth_write(8)->val, 0xe000000);
	CHECK_EQ(nth_write(8)->addr, SNDB + 0x160);
	CHECK_EQ(nth_write(9)->val, 0x4e000000);
	n = rf_log_count();
	for (i = 0; i < n; i++) {
		const struct rf_access *a = rf_log(i);

		if (a->write && a->width == 1)
			CHECK_EQ(a->val, 0x0c);
	}
	CHECK_EQ(rf_peek32(SNDB + 0x168), 0xab008088);
	CHECK_EQ(rf_peek32(SNDB + 0x16c), 0x89018088);
	CHECK_EQ(rf_peek32(SNDB + 0x160) & 0xff000000u, 0x4e000000);
	d->driver->hw_free(d);

	rf_reset();
	p.rate = 8000;
	CHECK_EQ(d->driver->hw_params(d, &p), 0);
	CHECK_EQ(rf_peek32(SYSB + 0x14c) >> 8 & 0xffff, 0x2020);
	CHECK_EQ(rf_peek32(SNDB + 0x118) >> 8 & 0xff, 0x20);
	d->driver->hw_free(d);

	rf_reset();
	p = P(48000, SND_PCM_FORMAT_RAW, 2, 16);
	p.spo_iec_pc = 0x0b;
	p.no_preamble = 0;
	CHECK_EQ(d->driver->hw_params(d, &p), 0);
	expect_writes("spo 48000 RAW", raw48, 23);
	rf_log_clear();
	d->driver->hw_free(d);		/* RAW: SPO DMA route released */
	CHECK_EQ(rf_peek32(SYSB + 0x634), 0);
	CHECK_EQ(rf_peek32(SNDB + 0x190), 0);

	/* unsupported rate and format */
	rf_reset();
	p = P(44000, SND_PCM_FORMAT_S16_LE, 2, 16);
	CHECK_EQ(d->driver->hw_params(d, &p), -1);
	p = P(48000, 40, 2, 16);
	rf_reset();
	CHECK_EQ(d->driver->hw_params(d, &p), -1);
	CHECK_EQ(rf_peek32(SNDB + 0x168), 0);	/* status not written */
	d->driver->hw_free(d);
}

/* ===================== vector group 4: I2SO platform ===================== */

static void i2so_reset_dev(void)
{
	struct i2so_platform_device *d = &i2so_platform_dev;
	struct pinmux_setting *pm = d->pinmux_mute;
	bool polar = d->mute_polar;

	memset(&d->status, 0, sizeof(*d) - offsetof(struct i2so_platform_device,
						    status));
	d->basetime = -1;
	d->pinmux_mute = pm;		/* set from the DT by apll_dai_init */
	d->mute_polar = polar;
}

static void v4_i2so(void)
{
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	const struct snd_soc_platform_driver *drv = &i2so_platform_driver;
	struct w hw[] = {
		W32(SNDB + 0x090, 0), W32(SYSB + 0x06c, 0),
		W32(SNDB + 0x034, 0x10000), W32(SNDB + 0x034, 0x2010000),
		W32(SNDB + 0x034, 0x2110000), W32(SNDB + 0x034, 0xa110000),
		W32(SNDB + 0x034, 0xb110000), W32(SNDB + 0x030, 0),
		W16(SNDB + 0x034, 0xc00), W16(SNDB + 0x05c, 0x600) };
	static const struct w start[] = {
		W32(SNDB + 0x008, 1), W32(SNDB + 0x00c, 1),
		W32(SNDB + 0x050, 0x20000000) };
	static const struct w vol[] = { W8(SNDB + 0x092, 0x80) };
	static const struct w stop[] = {
		W32(SNDB + 0x050, 0), W32(SNDB + 0x004, 0),
		W32(SNDB + 0x008, 0), W32(SNDB + 0x008, 0),
		W32(SNDB + 0x00c, 0), W16(SNDB + 0x038, 0),
		W32(SNDB + 0x034, 0xb110c00) };
	uint8_t v = 50;

	i2so_reset_dev();
	p.period_size = 0x600;
	p.periods = 8;
	p.align = SND_PCM_ALIGN_LEFT;
	rf_reset();
	n_sig = 0;
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), 0);
	hw[7].val = (uint32_t)(uintptr_t)i2so_platform_dev.dma_buf &
		    0x1fffffffu;
	expect_writes("i2so hw_params 48000", hw, 10);
	CHECK_EQ(i2so_platform_dev.dma_size, 0xc000);
	CHECK_EQ(n_sig, 1);
	CHECK_EQ(sig[0].ev, SND_EVENT_AUDIO_INFO);
	CHECK(sig[0].param == (unsigned long)&i2so_platform_dev.params);
	CHECK_EQ(i2so_platform_dev.stc_check_times, 200);
	CHECK_EQ(i2so_platform_dev.ref_cnt, 1);

	rf_log_clear();
	CHECK_EQ(drv->trigger(&i2so_pl, SND_TRIGGER_START), 0);
	expect_writes("i2so START", start, 3);
	rf_log_clear();
	CHECK_EQ(drv->set_volume(&i2so_pl, &v), 0);
	expect_writes("i2so set_volume 50", vol, 1);
	rf_log_clear();
	CHECK_EQ(drv->trigger(&i2so_pl, SND_TRIGGER_STOP), 0);
	expect_writes("i2so STOP", stop, 7);
	CHECK_EQ(drv->hw_free(&i2so_pl), 0);
	CHECK(i2so_platform_dev.dma_buf == NULL);
	CHECK_EQ(i2so_platform_dev.basetime, -1);

	/* 44100 S24, 8 channels, right aligned, sync 2 */
	i2so_reset_dev();
	p = P(44100, SND_PCM_FORMAT_S24_LE, 8, 24);
	p.period_size = 0x600;
	p.periods = 8;
	p.align = SND_PCM_ALIGN_RIGHT;
	p.sync_mode = 2;
	rf_reset();
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), 0);
	{
		struct w e[] = {
			W32(SNDB + 0x090, 0), W32(SYSB + 0x06c, 0),
			W32(SNDB + 0x034, 0x30000), W32(SNDB + 0x034, 0x30000),
			W32(SNDB + 0x034, 0x230000),
			W32(SNDB + 0x034, 0x8230000),
			W32(SNDB + 0x034, 0x8230000), WANY(SNDB + 0x030),
			W16(SNDB + 0x034, 0x4800), W16(SNDB + 0x05c, 0x600) };

		expect_writes("i2so hw_params 44100 S24 8ch sync2", e, 10);
	}
	drv->hw_free(&i2so_pl);

	/* parameter errors (-1, nothing allocated) */
	i2so_reset_dev();
	p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	p.period_size = 0x601;			/* 16 x 0x601 / 8 % 32 != 0 */
	p.periods = 4;
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), -1);
	p.period_size = 256;
	p.channels = 3;
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), -1);
	p.channels = 4;
	p.access = SND_PCM_ACCESS_RW_NONINTERLEAVED;
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), -1);
	p.access = SND_PCM_ACCESS_RW_INTERLEAVED;
	p.format = SND_PCM_FORMAT_S16_BE;
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), -1);
	CHECK(i2so_platform_dev.dma_buf == NULL);
	CHECK_EQ(i2so_platform_dev.ref_cnt, 0);

	/* U8 sets the unsigned bit, S32 forces left alignment */
	p = P(48000, SND_PCM_FORMAT_U8, 1, 8);
	p.period_size = 256;
	p.periods = 4;
	p.align = SND_PCM_ALIGN_RIGHT;
	rf_reset();
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), 0);
	CHECK_EQ(rf_peek32(SNDB + 0x034) & 0xffff0000u, 0x0d000000u);
	drv->hw_free(&i2so_pl);
	p = P(48000, SND_PCM_FORMAT_S32_LE, 2, 32);
	p.period_size = 256;
	p.periods = 4;
	p.align = SND_PCM_ALIGN_RIGHT;
	rf_reset();
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), 0);
	CHECK_EQ(rf_peek32(SNDB + 0x034) & 0xffff0000u, 0x0b210000u);
	drv->hw_free(&i2so_pl);

	/* ring size cap */
	p = P(192000, SND_PCM_FORMAT_S32_LE, 8, 32);
	p.period_size = 4096;
	p.periods = 16;
	CHECK_EQ(drv->hw_params(&i2so_pl, &p), 0);
	CHECK_EQ(i2so_platform_dev.dma_size, 0xfffe0);
	drv->hw_free(&i2so_pl);
}

/* ===================== vector group 5: SPO platform ===================== */

static void v5_spo_platform(void)
{
	static const struct w e[] = {
		WANY(SNDB + 0x100), W16(SNDB + 0x104, 0xc00),
		W16(SNDB + 0x11c, 0x3000), W32(SNDB + 0x110, 0x800000),
		W32(SNDB + 0x004, 0x20000) };
	struct snd_soc_platform *pl = cr_aud_spo_platform();
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	uint8_t v = 101;

	p.pcm_source = SND_SPO_SOURCE_SPODMA;
	p.period_size = 0x600;
	p.periods = 8;
	rf_reset();
	CHECK_EQ(pl->driver->hw_params(pl, &p), 0);
	expect_writes("spo platform hw_params", e, 5);
	CHECK(rf_log(0)->val != 0);
	CHECK_EQ(evg_live, 1);
	CHECK_EQ(pl->driver->set_volume(pl, &v), -1);
	v = 100;
	CHECK_EQ(pl->driver->set_volume(pl, &v), 0);
	CHECK_EQ(pl->driver->hw_free(pl), 0);
	CHECK_EQ(evg_live, 0);

	/* errors */
	p.period_size = 0x610;
	CHECK_EQ(pl->driver->hw_params(pl, &p), -1);
	p.period_size = 0x600;
	p.channels = 1;
	CHECK_EQ(pl->driver->hw_params(pl, &p), -1);
}

/* ===================== vector group 6: PWM DAC ===================== */

static void v6_pwm(void)
{
	static const uint32_t v[] = { 0x0, 0x200, 0x300, 0x300, 0x300,
		0x800300, 0x800300, 0x840300, 0x840300, 0x840300, 0x2840300,
		0x42840300, 0x42040300, 0x42000300 };
	struct w e[14];
	struct snd_capability c;
	int i;

	for (i = 0; i < 14; i++) {
		e[i].width = 4;
		e[i].addr = DACB;
		e[i].val = v[i];
		e[i].any = 0;
	}
	rf_reset();
	CHECK_EQ(pwm_dai_init(), 0);
	expect_writes("pwm_dai_init", e, 14);
	dai("pwm-dac-dai")->driver->get_capability(dai("pwm-dac-dai"), &c);
	CHECK_EQ(c.rates, 0xffff);
	CHECK_EQ(c.formats, 0x157);
}

/* ===================== vector group 7: downmix ===================== */

typedef void (*dm16_1)(int, const int16_t *, int, int16_t *);
typedef void (*dm16_2)(int, const int16_t *, int, const int16_t *, int,
		       int16_t *);
typedef void (*dm16_3)(int, const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, int16_t *);
typedef void (*dm16_4)(int, const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int, int16_t *);
typedef void (*dm16_5)(int, const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, int16_t *);
typedef void (*dm16_6)(int, const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int, int16_t *);
typedef void (*dm16_7)(int, const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, int16_t *);
typedef void (*dm16_8)(int, const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int,
		       const int16_t *, int, const int16_t *, int, int16_t *);
typedef void (*dm24_1)(int, const int32_t *, int, int32_t *);
typedef void (*dm24_8)(int, const int32_t *, int, const int32_t *, int,
		       const int32_t *, int, const int32_t *, int,
		       const int32_t *, int, const int32_t *, int,
		       const int32_t *, int, const int32_t *, int, int32_t *);
typedef void (*dm24_2)(int, const int32_t *, int, const int32_t *, int,
		       int32_t *);
typedef void (*dm24_3)(int, const int32_t *, int, const int32_t *, int,
		       const int32_t *, int, int32_t *);

static const int dm_nch[25] = { 1, 2, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6,
				 6, 6, 6, 6, 7, 7, 7, 7, 7, 8 };

/* one call with per-channel pointers c[0..n-1] (stride s each) */
static void call16(aud_downmix_fn f, int n, int frames, int16_t *const *c,
		   int s, int16_t *out)
{
	switch (n) {
	case 1: ((dm16_1)f)(frames, c[0], s, out); break;
	case 2: ((dm16_2)f)(frames, c[0], s, c[1], s, out); break;
	case 3: ((dm16_3)f)(frames, c[0], s, c[1], s, c[2], s, out); break;
	case 4: ((dm16_4)f)(frames, c[0], s, c[1], s, c[2], s, c[3], s, out);
		break;
	case 5: ((dm16_5)f)(frames, c[0], s, c[1], s, c[2], s, c[3], s, c[4],
			    s, out);
		break;
	case 6: ((dm16_6)f)(frames, c[0], s, c[1], s, c[2], s, c[3], s, c[4],
			    s, c[5], s, out);
		break;
	case 7: ((dm16_7)f)(frames, c[0], s, c[1], s, c[2], s, c[3], s, c[4],
			    s, c[5], s, c[6], s, out);
		break;
	default: ((dm16_8)f)(frames, c[0], s, c[1], s, c[2], s, c[3], s,
			     c[4], s, c[5], s, c[6], s, c[7], s, out);
	}
}

static void v7_downmix(void)
{
	static const int16_t want[25][2] = {
		{ 708, 708 }, { 1000, 2000 }, { 1667, 2333 }, { 1746, 2373 },
		{ 1746, 2373 }, { 2156, 2669 }, { 2156, 2669 }, { 1829, 2829 },
		{ 1667, 2667 }, { 2439, 3180 }, { 2439, 3180 }, { 2285, 3001 },
		{ 2285, 3001 }, { 2915, 3557 }, { 2464, 4171 }, { 2822, 3435 },
		{ 2915, 3557 }, { 2822, 3435 }, { 2464, 4171 }, { 3075, 3863 },
		{ 3201, 4571 }, { 3075, 3863 }, { 3201, 4571 }, { 2995, 4392 },
		{ 3628, 4328 } };
	const aud_downmix_fn *t16 = get_audio_downmix_op_16bit();
	const aud_downmix_fn *t24 = get_audio_downmix_op_24bit();
	int16_t ch[8], full[8], *cp[8], *fp[8], out[4];
	int32_t c24[8], o24[2];
	int k, i;

	for (k = 0; k < 8; k++) {
		ch[k] = (int16_t)(1000 * (k + 1));
		full[k] = 32767;
		cp[k] = &ch[k];
		fp[k] = &full[k];
		c24[k] = 1000000 * (k + 1);
	}
	for (i = 0; i < 25; i++) {
		call16(t16[i], dm_nch[i], 1, cp, 1, out);
		CHECK_EQ(out[0], want[i][0]);
		CHECK_EQ(out[1], want[i][1]);
	}
	call16(t16[13], 6, 1, fp, 1, out);
	CHECK_EQ(out[0], -32762);
	CHECK_EQ(out[1], -32762);
	call16(t16[14], 6, 1, fp, 1, out);
	CHECK_EQ(out[0], 32759);
	CHECK_EQ(out[1], 32759);
	call16(t16[24], 8, 1, fp, 1, out);
	CHECK_EQ(out[0], 32767);
	CHECK_EQ(out[1], 32767);

	((dm24_1)t24[0])(1, &c24[0], 1, o24);
	CHECK_EQ(o24[0], 708007);
	CHECK_EQ(o24[1], 708007);
	((dm24_2)t24[1])(1, &c24[0], 1, &c24[1], 1, o24);
	CHECK_EQ(o24[0], 1000000);
	CHECK_EQ(o24[1], 2000000);
	((dm24_3)t24[2])(1, &c24[0], 1, &c24[1], 1, &c24[2], 1, o24);
	CHECK_EQ(o24[0], 1667480);
	CHECK_EQ(o24[1], 2333740);
	((dm24_8)t24[24])(1, &c24[0], 1, &c24[1], 1, &c24[2], 1, &c24[3], 1,
			  &c24[4], 1, &c24[5], 1, &c24[6], 1, &c24[7], 1, o24);
	CHECK_EQ(o24[0], 3628906);
	CHECK_EQ(o24[1], 4328125);

	/*
	 * impulse responses: channel c = 4096, others 0 gives exactly the
	 * weights of the spec table (typed here from section 11 as text)
	 */
	{
		static const char *const tab[16][2] = {
			{ "b54.0", "b54.0" },
			{ "", "" },
			{ "aa9.0 557.2", "aa9.1 557.2" },
			{ "a07.0 5f9.2", "a07.1 5f9.2" },
			{ "834.0 4e3.2 2e9.3", "834.1 4e3.2 2e9.3" },
			{ "95e.0 6a2.2", "95e.1 6a2.3" },
			{ "aa9.0 557.2", "aa9.1 557.3" },
			{ "6f2.0 423.2 4eb.3", "6f2.1 423.2 4eb.4" },
			{ "7a1.0 48c.2 3d3.3", "7a1.1 48c.2 3d3.4" },
			{ "605.0 396.2 443.3 223.5", "605.1 396.2 443.4 223.5" },
			{ "69f.0 4b0.1 4b0.4", "69f.2 4b0.3 4b0.5" },
			{ "687.0 3e3.2 345.3 251.5", "687.1 3e3.2 345.4 251.5" },
			{ "5b4.0 366.2 40a.3 2dc.5", "5b4.1 366.2 40a.4 2dc.6" },
			{ "550.0 3c3.1 32a.4 3c3.5", "550.2 3c3.3 32a.4 3c3.6" },
			{ "5b4.0 40a.1 366.4 2dc.5", "5b4.2 40a.3 366.4 2dc.6" },
			{ "510.0 304.2 396.3 28a.5 1cc.7",
			  "510.1 304.2 396.4 28a.6 1cc.7" } };
		/* table index -> row of tab[] */
		static const int row[25] = { 0, 1, 2, 3, 3, 4, 4, 5, 6, 7, 7, 8,
			8, 9, 10, 11, 9, 11, 10, 12, 13, 12, 13, 14, 15 };
		int16_t imp[8], *ip[8];
		int t, c, side, bad = 0;

		for (t = 0; t < 25; t++) {
			if (row[t] == 1)
				continue;		/* plain copy */
			for (c = 0; c < dm_nch[t]; c++) {
				int want2[2] = { 0, 0 };

				for (side = 0; side < 2; side++) {
					const char *q = tab[row[t]][side];
					unsigned int wgt;
					int ch, used;

					while (sscanf(q, "%x.%d%n", &wgt, &ch,
						      &used) == 2) {
						if (ch == c)
							want2[side] = (int)wgt;
						q += used;
					}
				}
				for (k = 0; k < 8; k++) {
					imp[k] = (int16_t)(k == c ? 4096 : 0);
					ip[k] = &imp[k];
				}
				call16(t16[t], dm_nch[t], 1, ip, 1, out);
				bad |= out[0] != want2[0] || out[1] != want2[1];
				if (out[0] != want2[0] || out[1] != want2[1])
					printf("  table %d ch %d: %d/%d want %d/%d\n",
					       t, c, out[0], out[1], want2[0],
					       want2[1]);
			}
		}
		CHECK(!bad);
	}

	/* strides: two frames of interleaved 3-channel input */
	{
		int16_t il[6] = { 1000, 2000, 3000, 4000, 5000, 6000 };
		int16_t *p3[3] = { &il[0], &il[1], &il[2] };

		call16(t16[2], 3, 2, p3, 3, out);
		CHECK_EQ(out[0], 1667);
		CHECK_EQ(out[1], 2333);
		CHECK_EQ(out[2], (0xaa9 * 4000 + 0x557 * 6000) >> 12);
		CHECK_EQ(out[3], (0xaa9 * 5000 + 0x557 * 6000) >> 12);
	}
}

/* ===================== behaviour: helpers and tables ===================== */

static void t_rates_gain(void)
{
	static const uint8_t gain[101] = { 0, 3, 5, 8, 10, 13, 16, 18, 21, 23,
		26, 28, 31, 33, 36, 38, 41, 44, 46, 49, 51, 54, 56, 59, 61, 64,
		66, 69, 72, 74, 77, 79, 82, 84, 87, 89, 92, 95, 97, 100, 102,
		105, 107, 110, 112, 115, 117, 120, 123, 125, 128, 130, 133, 135,
		138, 140, 143, 145, 148, 151, 153, 156, 158, 161, 163, 166, 168,
		171, 173, 176, 179, 181, 184, 186, 189, 191, 194, 196, 199, 202,
		204, 207, 209, 212, 214, 217, 219, 222, 224, 227, 230, 232, 235,
		237, 240, 242, 245, 247, 250, 252, 255 };
	unsigned int v;
	int bad = 0;

	for (v = 0; v <= 100; v++)
		bad |= aud_gain(v) != gain[v];
	CHECK(!bad);
	CHECK_EQ(aud_gain(200), 255);

	CHECK_EQ(rate_group(44100), 0);
	CHECK_EQ(rate_group(1411200), 0);
	CHECK_EQ(rate_group(36000), 1);
	CHECK_EQ(rate_group(1536000), 1);
	CHECK_EQ(rate_group(44000), 2);
	CHECK_EQ(get_closest_rate_in_group(44100, 1), 48000);
	CHECK_EQ(get_closest_rate_in_group(8000, 1), 8000);
	CHECK_EQ(get_closest_rate_in_group(130000, 1), 192000);
	CHECK_EQ(get_closest_rate_in_group(5000, 0), 5512);
	CHECK_EQ(get_closest_rate_in_group(12000, 0), 11025);
	CHECK_EQ(get_closest_rate_in_group(12001, 0), 22050);
	CHECK_EQ(get_closest_rate_in_group(48000, 2), 44100);
	CHECK_EQ(get_closest_rate_in_group(400000, 0), 705600);
	CHECK_EQ(get_closest_rate_in_group(0xffffffffu, 0), 705600);
	CHECK_EQ(rates_filter(0xffff, 0), 0x4925);
	CHECK_EQ(rates_filter(0xffff, 1), 0xb6da);
	CHECK_EQ(rates_filter(0x4925, 1), 0x4925);	/* empty: original */
	CHECK_EQ(rates_filter(0x1234, 2), 0x1234);
}

static void t_init_and_links(void)
{
	struct snd_soc_dai *h;
	struct snd_capability c;

	/* apll init: PLL reset pulse, mute pad driven unmuted */
	rf_reset();
	gpio_writes = 0;
	CHECK_EQ(apll_dai_init(), 0);
	CHECK_EQ(n_writes(), 2);
	CHECK_EQ(rf_log(1)->val, 0x20);
	CHECK_EQ(rf_peek32(SYSB + 0x080), 0);
	CHECK_EQ(gpio_cfg_pad, 42);
	CHECK_EQ(gpio_cfg_dir, GPIO_DIR_OUTPUT);
	CHECK_EQ(gpio_val, 0);			/* mute_polar 1 ^ 1 */
	CHECK(i2so_platform_dev.pinmux_mute == &pm_mute);
	CHECK_EQ(i2so_platform_dev.mute_polar, 1);

	/* card links */
	CHECK_EQ(ncards, 2);
	CHECK_EQ(cards[0]->num_dais, 1);
	CHECK(!strcmp(cards[0]->dais[0].name, "apll-dai"));
	CHECK_EQ(cards[0]->num_platforms, 14);
	CHECK(!strcmp(cards[0]->platforms[0].name, "i2so-platform"));
	CHECK(!strcmp(cards[0]->platforms[13].name, "i2si2-platform"));
	CHECK_EQ(cards[1]->num_dais, 0);
	CHECK(!strcmp(cards[1]->platforms[0].name, "spin-platform"));

	/* platforms registered by the library */
	CHECK(plat("spo-platform") != NULL);
	CHECK(plat("htx-platform") != NULL);
	CHECK(!strcmp(plat("spo-platform")->devname, "spo"));

	/* ejtag "disabled" in /hcrtos/i2s set SYS+0x094 bit 16 */
	CHECK_EQ(rf_peek32(SYSB + 0x094) & 0x10000, 0);	/* reset since */

	/* HDMI audio enable bit */
	h = dai("hdmi-audio-for-spo-dai");
	rf_reset();
	h->driver->trigger(h, SND_TRIGGER_START);
	CHECK_EQ(rf_peek32(0xb882c00cu) >> 24 & 1, 1);
	h->driver->ioctl(h, SND_IOCTL_SET_HDMI_MUTE, (void *)1);
	CHECK_EQ(rf_peek32(0xb882c00cu) >> 24 & 1, 0);
	h->driver->ioctl(h, SND_IOCTL_SET_HDMI_MUTE, (void *)0);
	CHECK_EQ(rf_peek32(0xb882c00cu) >> 24 & 1, 1);
	h->driver->trigger(h, SND_TRIGGER_PAUSE_PUSH);
	rf_log_clear();
	h->driver->ioctl(h, SND_IOCTL_SET_HDMI_MUTE, (void *)0);
	CHECK_EQ(n_writes(), 0);		/* paused: no change */
	h->driver->trigger(h, SND_TRIGGER_STOP);
	CHECK_EQ(rf_peek32(0xb882c00cu) >> 24 & 1, 0);
	h->driver->get_capability(h, &c);
	CHECK_EQ(c.rates, 0xffff);

	/* HTX DAI and platform */
	{
		struct snd_soc_dai *x = dai("htx-dai");
		struct snd_soc_platform *xp = plat("htx-platform");
		struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2,
					    16);

		rf_reset();
		rf_poke32(SYSB + 0x08c, 0x1000);
		x->driver->hw_params(x, &p);
		x->driver->hw_params(x, &p);
		CHECK_EQ(rf_peek32(SYSB + 0x08c), 0);
		CHECK_EQ(rf_peek32(SYSB + 0x448), 0x800000);
		x->driver->hw_free(x);
		CHECK_EQ(rf_peek32(SYSB + 0x448), 0x800000);
		x->driver->hw_free(x);
		CHECK_EQ(rf_peek32(SYSB + 0x448), 0);
		CHECK_EQ(rf_peek32(SYSB + 0x08c), 0x1000);
		n_sig = 0;
		CHECK_EQ(xp->driver->hw_params(xp, &p), 0);
		CHECK_EQ(n_sig, 1);
		CHECK_EQ(sig[0].ev, SND_EVENT_AUDIO_INFO);
		CHECK_EQ(((struct snd_pcm_params *)sig[0].param)->rate, 48000);
		CHECK_EQ(xp->driver->get_avail(xp), 0xffff);
		CHECK_EQ(xp->driver->ioctl(xp, 0, NULL), -1);
		xp->driver->hw_free(xp);
		CHECK_EQ(((struct snd_pcm_params *)sig[0].param)->rate, 0);
	}

	/* PCMI DAIs exist, but the capture side fails loudly */
	{
		struct snd_soc_dai *pc = dai("pcmi1-dai");
		struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2,
					    16);

		CHECK_EQ(pc->driver->hw_params(pc, &p), -1);
	}

	/* decoder / sink devices: registered, open fails loudly */
	n_reg = 0;
	CHECK_EQ(auddec_driver_init(), 0);
	CHECK_EQ(audsink_driver_init(), 0);
	CHECK_EQ(n_reg, 2);
	CHECK(!strcmp(reg_path[0], "/dev/auddec"));
	CHECK(!strcmp(reg_path[1], "/dev/audsink"));
	CHECK_EQ(aud_stub_open("/dev/auddec"), -ENOSYS);
}

/* ===================== behaviour: I2SO data path ===================== */

static uint8_t pattern(size_t i)
{
	return (uint8_t)(i * 7 + (i >> 8) * 3 + 1);
}

static void i2so_open(unsigned int rate, int ch, int bits, int fmt,
		      uint32_t period, uint32_t periods, int sync)
{
	struct snd_pcm_params p = P(rate, fmt, ch, bits);

	i2so_reset_dev();
	p.period_size = period;
	p.periods = periods;
	p.sync_mode = (uint8_t)sync;
	p.start_threshold = 2;
	rf_reset();
	CHECK_EQ(i2so_platform_driver.hw_params(&i2so_pl, &p), 0);
}

static int xfer(const uint8_t *data, size_t frames, uint32_t ts)
{
	struct snd_xfer x = { (void *)data, frames, ts };

	return i2so_platform_driver.transfer(&i2so_pl, &x);
}

static void t_i2so_ring(void)
{
	struct i2so_platform_device *d = &i2so_platform_dev;
	const struct snd_soc_platform_driver *drv = &i2so_platform_driver;
	uint8_t src[8192];
	size_t i;
	uint8_t *ring;
	snd_pcm_uframes_t q;

	for (i = 0; i < sizeof(src); i++)
		src[i] = pattern(i);

	/* chime geometry: 256 frames x 4 periods x 4 bytes = 4096 */
	i2so_open(48000, 2, 16, SND_PCM_FORMAT_S16_LE, 256, 4, 0);
	CHECK_EQ(d->dma_size, 4096);
	ring = d->dma_buf;
	CHECK_EQ(drv->get_avail(&i2so_pl), (4096 - 64) / 4);
	drv->trigger(&i2so_pl, SND_TRIGGER_START);

	rf_log_clear();
	CHECK_EQ(xfer(src, 5, 0), 0);			/* 20 bytes: kept */
	CHECK_EQ(d->remains, 20);
	CHECK_EQ(d->wr, 0);
	CHECK_EQ(n_writes(), 0);
	CHECK_EQ(xfer(src + 20, 10, 0), 0);		/* 60: 32 out, 28 kept */
	CHECK_EQ(d->wr, 32);
	CHECK_EQ(d->remains, 28);
	CHECK(!memcmp(ring, src, 32));
	CHECK(!memcmp(d->remain_buf, src + 32, 28));
	CHECK_EQ(rf_peek32(SNDB + 0x038) & 0xffff, 2);
	CHECK_EQ(rf_peek32(SNDB + 0x004) >> 16 & 1, 1);	/* 8 frames > 2 */

	/* wrap: write offset near the end, read offset in the middle */
	d->wr = 4000;
	d->rd = 2048;
	d->remains = 0;
	flushed = 0;
	CHECK_EQ(drv->get_avail(&i2so_pl), (2048 + 4096 - 4000 - 64) / 4);
	CHECK_EQ(xfer(src + 100, 64, 0), 0);		/* 256 bytes */
	CHECK(!memcmp(ring + 4000, src + 100, 96));
	CHECK(!memcmp(ring, src + 196, 160));
	CHECK_EQ(d->wr, 160);
	CHECK_EQ(flushed, 256);
	CHECK_EQ(rf_peek32(SNDB + 0x038) & 0xffff, 10);
	/* exact fit to the end wraps the offset to 0 */
	d->wr = 3840;
	d->rd = 1024;
	CHECK_EQ(xfer(src, 64, 0), 0);
	CHECK_EQ(d->wr, 0);
	/* writing up to the read offset: one copy */
	d->wr = 512;
	d->rd = 1024;
	CHECK_EQ(drv->get_avail(&i2so_pl), (512 - 64) / 4);
	CHECK_EQ(xfer(src, 112, 0), 0);
	CHECK_EQ(d->wr, 960);
	CHECK_EQ(drv->get_avail(&i2so_pl), 0);

	/* DELAY: (16 x wr idx - 16 x rd idx) with wrap / fb */
	rf_poke32(SNDB + 0x038, 0x0010u << 16 | 0x0008u);	/* w 8, r 16 */
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_DELAY, &q), 0);
	CHECK_EQ(q, (128 + 4096 - 256) / 4);

	/* flush threshold: queued beyond flush_time -> dropped */
	d->flush_time = 10;			/* 480 frames */
	{
		size_t wr0 = d->wr, rem0 = d->remains;

		CHECK_EQ(xfer(src, 64, 0), 0);
		CHECK_EQ(d->wr, wr0);
		CHECK_EQ(d->remains, rem0);
	}
	d->flush_time = 0;
	drv->trigger(&i2so_pl, SND_TRIGGER_STOP);
	CHECK_EQ(d->wr, 0);
	CHECK_EQ(d->remains, 0);
	drv->hw_free(&i2so_pl);

	/* planar stereo input is interleaved */
	i2so_open(48000, 2, 16, SND_PCM_FORMAT_S16_LE, 256, 4, 0);
	{
		struct snd_pcm_params p = d->params;
		int16_t pl[16], *r16 = d->dma_buf;
		int k, bad = 0;

		drv->hw_free(&i2so_pl);
		p.access = SND_PCM_ACCESS_RW_NONINTERLEAVED;
		i2so_reset_dev();
		CHECK_EQ(drv->hw_params(&i2so_pl, &p), 0);
		r16 = d->dma_buf;
		for (k = 0; k < 8; k++) {
			pl[k] = (int16_t)(100 + k);	/* left */
			pl[8 + k] = (int16_t)(-100 - k);	/* right */
		}
		CHECK_EQ(xfer((uint8_t *)pl, 8, 0), 0);
		for (k = 0; k < 8; k++)
			bad |= r16[2 * k] != 100 + k ||
			       r16[2 * k + 1] != -100 - k;
		CHECK(!bad);
	}
	drv->hw_free(&i2so_pl);
}

static void t_i2so_sync2(void)
{
	struct i2so_platform_device *d = &i2so_platform_dev;
	const struct snd_soc_platform_driver *drv = &i2so_platform_driver;
	uint8_t src[512], *ring;
	size_t i;

	for (i = 0; i < sizeof(src); i++)
		src[i] = pattern(i);
	/* 8 kHz mono S8: fb 1, so a leftover can reach several ms */
	i2so_open(8000, 1, 8, SND_PCM_FORMAT_S8, 1024, 4, 2);
	ring = d->dma_buf;
	CHECK_EQ(drv->get_avail(&i2so_pl), 4096 - 128);
	drv->trigger(&i2so_pl, SND_TRIGGER_START);
	CHECK_EQ(rf_peek32(SNDB + 0x008), 0x101);	/* bit 8 with sync 2 */
	CHECK_EQ(xfer(src, 31, 1000), 0);		/* leftover 31 bytes */
	n_stc_set = 0;
	CHECK_EQ(xfer(src + 31, 257, 1031), 0);		/* 288: 288 out */
	/* header: u16 288/16 + 2, u16 0xd, u32 (1031 - 31 x 1000 / 8000) x 45 */
	CHECK_EQ(ring[0] | ring[1] << 8, 288 / 16 + 2);
	CHECK_EQ(ring[2] | ring[3] << 8, 0xd);
	CHECK_EQ((uint32_t)(ring[4] | ring[5] << 8 | ring[6] << 16 |
			    (uint32_t)ring[7] << 24), (1031u - 3u) * 45u);
	for (i = 8; i < 32; i++)
		CHECK_EQ(ring[i], 0);
	CHECK(!memcmp(ring + 32, src, 288));
	CHECK_EQ(d->wr, 320);
	CHECK_EQ(d->remains, 0);
	CHECK_EQ(d->basetime, (int32_t)((1031u - 3u) * 45u));
	/* DMA start in header mode: STC block bit, then the STC */
	CHECK_EQ(rf_peek32(SNDB + 0x0b0) >> 20 & 1, 1);
	CHECK_EQ(n_stc_set, 1);
	CHECK_EQ(last_stc_set, (1031u - 3u) * 45u);
	CHECK_EQ(rf_peek32(SNDB + 0x004) >> 16 & 1, 1);

	/* interrupt: STC latch in header mode updates the STC */
	rf_poke32(SNDB + 0x044, 90000);
	rf_poke32(SNDB + 0x04c, 50);		/* 50 x 16 bytes since */
	rf_poke32(SNDB + 0x008, 0x0101u | 1u << 24);
	n_stc_update = 0;
	cr_aud_i2so_isr();
	CHECK_EQ(n_stc_update, 1);
	CHECK_EQ(last_stc_update, 90000u + 50u * 720000u / 8000u);
	run_work();
	drv->trigger(&i2so_pl, SND_TRIGGER_STOP);
	drv->hw_free(&i2so_pl);

	/* sync modes 1/3: A/V check against the queue delay */
	i2so_open(48000, 2, 16, SND_PCM_FORMAT_S16_LE, 256, 4, 3);
	drv->trigger(&i2so_pl, SND_TRIGGER_START);
	sync_answer = AVSYNC_INVALID;
	CHECK_EQ(xfer(src, 64, 500), -1);	/* first check refuses */
	CHECK_EQ(d->stc_check_times, 199);
	CHECK_EQ(last_check_tick, 500u * 45u);
	sync_answer = AVSYNC_HOLD;
	d->stc_check_times = 0;
	CHECK_EQ(xfer(src, 64, 500), -1);	/* sync 3 hold: -1, hold bit */
	CHECK_EQ(d->stc_checked, 1);
	CHECK_EQ(rf_peek32(SNDB + 0x034) >> 28 & 1, 1);
	sync_answer = AVSYNC_DROP;
	CHECK_EQ(xfer(src, 64, 500), 0);
	CHECK_EQ(d->wr, 0);
	CHECK_EQ(rf_peek32(SNDB + 0x034) >> 28 & 1, 0);
	sync_answer = AVSYNC_NORMAL;
	CHECK_EQ(xfer(src, 64, 500), 0);
	CHECK_EQ(d->wr, 256);
	sync_answer = AVSYNC_NORMAL;
	drv->trigger(&i2so_pl, SND_TRIGGER_STOP);
	drv->hw_free(&i2so_pl);
}

static void underrun_irq(void)
{
	rf_poke32(SNDB + 0x00c, 0x1u | 0x100u);
	cr_aud_i2so_isr();
}

static void t_i2so_irq_mute_drain(void)
{
	struct i2so_platform_device *d = &i2so_platform_dev;
	const struct snd_soc_platform_driver *drv = &i2so_platform_driver;
	uint8_t src[2048] = { 0 }, v;
	int i;

	i2so_open(48000, 2, 16, SND_PCM_FORMAT_S16_LE, 256, 4, 0);
	CHECK_EQ(drv->probe(&i2so_pl), 0);
	CHECK(isr_fn[n_isr - 1] != NULL);
	CHECK(isr_arg[n_isr - 1] == (cr_irqarg_t)(uintptr_t)d);

	/* period interrupt: ack, rd from hardware, deferred notifier */
	rf_poke32(SNDB + 0x008, 0x1u | 1u << 16);
	rf_poke32(SNDB + 0x038, 0x20u << 16);	/* read index 0x20 */
	n_work_queued = 0;
	n_sig = 0;
	rf_log_clear();
	isr_fn[n_isr - 1](isr_arg[n_isr - 1]);
	CHECK_EQ(d->rd, 0x200);
	CHECK_EQ(rf_log(2)->addr, SNDB + 0x008);
	CHECK_EQ(rf_log(2)->val, 0x10001);
	CHECK_EQ(n_work_queued, 1);
	cr_aud_i2so_isr();			/* work still pending */
	CHECK_EQ(n_work_queued, 1);
	run_work();
	CHECK_EQ(n_sig, 1);
	CHECK_EQ(sig[0].ev, 0);
	CHECK(sig[0].q == i2so_platform_dev.platform);

	/* underrun: completion, notifier + SND_EVENT_UNDERRUN */
	rf_poke32(SNDB + 0x008, 0);
	n_sig = 0;
	rf_log_clear();
	underrun_irq();
	CHECK_EQ(rf_log(2)->val, 0x101);	/* s2 & 0x00ff00ff | 0x100 */
	CHECK_EQ(d->completion.done, 1);
	run_work();
	CHECK_EQ(n_sig, 2);
	CHECK_EQ(sig[1].ev, SND_EVENT_UNDERRUN);

	/* DRAIN */
	d->completion.done = 0;
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_DRAIN, NULL), -14);
	drv->trigger(&i2so_pl, SND_TRIGGER_START);
	rf_poke32(SNDB + 0x004, 0);
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_DRAIN, NULL), -14);
	rf_poke32(SNDB + 0x004, 1u << 16);
	rf_poke32(SNDB + 0x038, 0);
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_DRAIN, NULL), 0);	/* empty */
	rf_poke32(SNDB + 0x038, 0x0080u);	/* 2048 bytes = 512 frames */
	on_wait = NULL;
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_DRAIN, NULL), -116);
	CHECK_EQ(last_wait_timeout, 5000);
	on_wait = underrun_irq;
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_DRAIN, NULL), 0);
	on_wait = NULL;
	run_work();

	/* SET_EOF starts a stopped DMA while STARTED */
	rf_poke32(SNDB + 0x004, 0);
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_SET_EOF, (void *)1), 0);
	CHECK_EQ(rf_peek32(SNDB + 0x004) >> 16 & 1, 1);

	/* volume and mute/fade */
	v = 50;
	drv->set_volume(&i2so_pl, &v);
	v = 0;
	CHECK_EQ(drv->get_volume(&i2so_pl, &v), 50);
	CHECK_EQ(v, 50);
	v = 150;
	drv->set_volume(&i2so_pl, &v);
	CHECK_EQ(d->volume, 100);
	v = 0;
	rf_log_clear();
	drv->set_volume(&i2so_pl, &v);
	CHECK_EQ(rf_log(0)->addr, SNDB + 0x091);
	CHECK_EQ(rf_log(0)->val, 1);
	d->volume = 50;

	/* mute with a queue of one period: fade step 256/(2x256x2)+1 = 1 */
	d->wr = 1024;
	d->rd = 0;
	rf_poke32(SNDB + 0x090, 0x80u << 24 | 0x80u << 16);	/* gain 0x80 */
	gpio_writes = 0;
	rf_log_clear();
	CHECK_EQ(drv->volume_mute(&i2so_pl, true), 0);
	CHECK_EQ(rf_log(1)->addr, SNDB + 0x091);
	CHECK_EQ(rf_log(1)->val, 1);
	CHECK_EQ(rf_log(2)->addr, SNDB + 0x092);
	CHECK_EQ(rf_log(2)->val, 0);
	{
		int polls = 0;
		size_t k;

		for (k = 0; k < rf_log_count(); k++)
			polls += !rf_log(k)->write &&
				 rf_log(k)->addr == SNDB + 0x093;
		CHECK_EQ(polls, 1 + 10);	/* first test + 10 polls */
	}
	CHECK_EQ(gpio_val, 1 ^ 1);		/* mute 1 ^ mute_polar 1 */
	CHECK_EQ(gpio_writes, 1);

	/* unmute: gain differs, no fade -> immediate apply */
	rf_poke32(SNDB + 0x090, 0);
	rf_log_clear();
	CHECK_EQ(drv->volume_mute(&i2so_pl, false), 0);
	CHECK_EQ(rf_peek32(SNDB + 0x098) & 0xff, 1);
	CHECK_EQ(rf_peek32(SNDB + 0x090) >> 16 & 0xff, 128);
	CHECK_EQ(gpio_val, 0 ^ 1);

	/* force mute (GPIO op) and auto-mute */
	CHECK_EQ(drv->mute(&i2so_pl, true), 0);
	CHECK_EQ(gpio_val, 0);			/* 1 ^ polar */
	gpio_writes = 0;
	drv->volume_mute(&i2so_pl, false);
	CHECK_EQ(gpio_writes, 0);		/* forced: GPIO untouched */
	d->target_mute = 1;
	CHECK_EQ(drv->mute(&i2so_pl, false), 0);
	CHECK_EQ(gpio_val, 1 ^ 1);		/* target mute -> muted */
	CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_SET_AUTO_MUTE_ONOFF,
			    (void *)0), 0);
	CHECK_EQ(gpio_val, 0 ^ 1);		/* auto mute off -> unmuted */
	drv->ioctl(&i2so_pl, SND_IOCTL_SET_AUTO_MUTE_ONOFF, (void *)1);
	d->target_mute = 0;

	/* effect ioctls clamp and write back */
	{
		struct snd_twotone tt = { 1, 4, 30, -30 };
		struct snd_lr_balance lr = { 1, -40 };
		struct snd_audio_eq6 eq = { 1, 9 };

		drv->ioctl(&i2so_pl, SND_IOCTL_SET_TWOTONE, &tt);
		CHECK_EQ(tt.bass_index, 10);
		CHECK_EQ(tt.treble_index, -10);
		CHECK_EQ(d->bass_idx, 10);
		tt.tt_mode = 2;
		drv->ioctl(&i2so_pl, SND_IOCTL_SET_TWOTONE, &tt);
		CHECK_EQ(d->bass_idx, 8);
		CHECK_EQ(d->treble_idx, 5);
		drv->ioctl(&i2so_pl, SND_IOCTL_SET_LR_BALANCE, &lr);
		CHECK_EQ(lr.lr_balance_index, -24);
		drv->ioctl(&i2so_pl, SND_IOCTL_SET_EQ6, &eq);
		CHECK_EQ(eq.mode, 0);
	}

	/* hw info and record */
	{
		struct snd_hw_info hi;
		uint8_t rec[24];

		CHECK_EQ(drv->ioctl(&i2so_pl, SND_IOCTL_GET_HW_INFO, &hi), 0);
		CHECK_EQ(hi.dma_size, 4096);
		CHECK_EQ(hi.i2si_rd_idx_register, SNDB + 0x208);
		CHECK_EQ(hi.i2si_wr_idx_register, SNDB + 0x20a);
		CHECK_EQ(drv->ioctl(&i2so_pl, 0x40180500u, rec), -1);
		CHECK_EQ(drv->set_record(&i2so_pl, 0), 0);
		CHECK_EQ(kshm_size, 0x4b000);
		CHECK_EQ(drv->set_record(&i2so_pl, 0x4b000), 0);	/* same */
		CHECK_EQ(kshm_live, 1);
		CHECK_EQ(drv->set_record(&i2so_pl, 0x1000), 0);
		CHECK_EQ(kshm_live, 1);
		CHECK_EQ(kshm_size, 0x1000);
		d->wr = d->rd = 0;
		d->remains = 0;
		CHECK_EQ(xfer(src, 64, 7), 0);
		CHECK_EQ(kshm_used, 16 + 256);
		CHECK_EQ(drv->free_record(&i2so_pl), 0);
		CHECK_EQ(kshm_live, 0);
		kshm_fail = 1;
		CHECK_EQ(drv->set_record(&i2so_pl, 0), -12);
		kshm_fail = 0;
	}
	for (i = 0; i < 2; i++)
		drv->trigger(&i2so_pl, SND_TRIGGER_STOP);
	drv->hw_free(&i2so_pl);
	CHECK_EQ(rf_peek32(SNDB + 0x090) >> 16 & 0xff, 0);	/* gain 0 */
}

/* ===================== behaviour: S/PDIF platform ===================== */

static void spo_isr_now(void)
{
	struct snd_soc_platform *pl = cr_aud_spo_platform();
	int k;

	for (k = 0; k < n_isr; k++)
		if (isr_fn[k] && isr_arg[k] == (cr_irqarg_t)(uintptr_t)pl->priv)
			isr_fn[k](isr_arg[k]);
}

static void t_spo_platform(void)
{
	struct snd_soc_platform *pl = cr_aud_spo_platform();
	const struct snd_soc_platform_driver *drv = pl->driver;
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	uint8_t src[1024];
	struct snd_xfer x = { src, 16, 0 };
	snd_pcm_uframes_t q;
	size_t i;

	for (i = 0; i < sizeof(src); i++)
		src[i] = pattern(i);

	/* bypass: no register access at all, avail 0x80000000 */
	p.pcm_source = SND_SPO_SOURCE_I2SODMA;
	p.period_size = 256;
	p.periods = 4;
	rf_reset();
	CHECK_EQ(drv->hw_params(pl, &p), 0);
	CHECK_EQ(drv->trigger(pl, SND_TRIGGER_START), 0);
	CHECK_EQ(drv->transfer(pl, &x), 0);
	CHECK_EQ(drv->get_avail(pl), 0x80000000ul);
	CHECK_EQ(drv->ioctl(pl, SND_IOCTL_DRAIN, NULL), 0);
	/*
	 * The S/PDIF handler shares SND_INTR with I2SO, so during the chime
	 * (S/PDIF in bypass) it runs on every I2SO period interrupt.  Section
	 * 10: its work is "not in bypass" -- no access at all, not even the
	 * status reads, and no event-group or notifier traffic.
	 */
	{
		int k, found = -1;

		for (k = 0; k < n_isr; k++)
			if (isr_fn[k] && isr_arg[k] == (cr_irqarg_t)(uintptr_t)pl->priv)
				found = k;
		CHECK(found >= 0);
		rf_poke32(SNDB + 0x008, 0x2u | 1u << 17 | 1u << 16);
		rf_poke32(SNDB + 0x00c, 0x2u | 1u << 9);
		rf_log_clear();
		evg_bits = 0;
		n_sig = 0;
		if (found >= 0)
			isr_fn[found](isr_arg[found]);
		CHECK_EQ(rf_log_count(), 0);
		CHECK_EQ(evg_bits, 0);
		CHECK_EQ(n_sig, 0);
		rf_poke32(SNDB + 0x008, 0);
		rf_poke32(SNDB + 0x00c, 0);
	}
	CHECK_EQ(drv->trigger(pl, SND_TRIGGER_STOP), 0);
	CHECK_EQ(n_writes(), 0);
	CHECK_EQ(drv->hw_free(pl), 0);
	CHECK_EQ(n_writes(), 0);

	/* PCM with own DMA: remainder, ring, STC from the queue */
	p.pcm_source = SND_SPO_SOURCE_SPODMA;
	rf_reset();
	CHECK_EQ(drv->hw_params(pl, &p), 0);
	CHECK_EQ(drv->get_avail(pl), (4096 - 64) / 4);
	drv->trigger(pl, SND_TRIGGER_START);
	CHECK_EQ(rf_peek32(SNDB + 0x00c) & 2, 2);
	CHECK_EQ(rf_peek32(SNDB + 0x008) & 2, 2);
	x.frames = 4;				/* 16 bytes: kept */
	rf_log_clear();
	CHECK_EQ(drv->transfer(pl, &x), 0);
	CHECK_EQ(n_writes(), 0);
	x.data = src + 16;
	x.frames = 100;				/* 416: 416 out */
	x.tstamp_ms = 1000;
	n_stc_update = 0;
	CHECK_EQ(drv->transfer(pl, &x), 0);
	CHECK_EQ(n_stc_update, 1);
	CHECK_EQ(last_stc_update, 1000u * 45u);	/* queue empty at start */
	CHECK_EQ(rf_peek32(SNDB + 0x108) & 0xffff, 416 / 16);
	CHECK_EQ(drv->ioctl(pl, SND_IOCTL_DELAY, &q), 0);
	CHECK_EQ(q, 416 / 4);
	/* ISR: period + empty events, event group bit 4 for DRAIN */
	evg_bits = 0;
	rf_poke32(SNDB + 0x008, 0x2u | 1u << 17);
	rf_poke32(SNDB + 0x00c, 0x2u | 1u << 9);
	rf_poke32(SNDB + 0x108, 0x10u << 16 | (416 / 16));
	n_sig = 0;
	isr_fn[n_isr - 1] = NULL;
	CHECK_EQ(drv->probe(pl), 0);
	isr_fn[n_isr - 1](isr_arg[n_isr - 1]);
	CHECK_EQ(evg_bits, 1u | 4u);
	CHECK_EQ(n_sig, 1);
	CHECK(sig[0].q == pl);
	rf_poke32(SNDB + 0x004, 1u << 17);
	evg_wait_bits = 0;
	CHECK_EQ(drv->ioctl(pl, SND_IOCTL_DRAIN, NULL), 0);	/* < period */
	CHECK_EQ(evg_wait_bits, 0);
	x.data = src;
	x.frames = 256;				/* 1024 more bytes */
	x.tstamp_ms = 0;
	CHECK_EQ(drv->transfer(pl, &x), 0);
	CHECK_EQ(drv->ioctl(pl, SND_IOCTL_DRAIN, NULL), 0);	/* waits */
	CHECK_EQ(evg_wait_bits, 4);
	drv->trigger(pl, SND_TRIGGER_STOP);
	CHECK_EQ(rf_peek32(SNDB + 0x004) >> 17 & 1, 0);
	/*
	 * An SND_INTR (shared with I2SO) that finds S/PDIF status still
	 * latched while hw_free deletes the event group must not set bits
	 * in the deleted group.
	 */
	rf_poke32(SNDB + 0x008, 1u << 17);
	rf_poke32(SNDB + 0x00c, 1u << 9);
	evg_uaf = 0;
	on_evg_delete = spo_isr_now;
	drv->hw_free(pl);
	on_evg_delete = NULL;
	CHECK_EQ(evg_uaf, 0);
	CHECK_EQ(evg_live, 0);
	rf_poke32(SNDB + 0x008, 0);
	rf_poke32(SNDB + 0x00c, 0);

	/* RAW: frames are bytes; PTS from the first and later packets */
	p = P(48000, SND_PCM_FORMAT_RAW, 2, 16);
	p.period_size = 256;
	p.periods = 4;
	CHECK_EQ(drv->hw_params(pl, &p), 0);
	drv->trigger(pl, SND_TRIGGER_START);
	x.data = src;
	x.frames = 256;
	x.tstamp_ms = 2000;
	n_stc_update = 0;
	CHECK_EQ(drv->transfer(pl, &x), 0);
	CHECK_EQ(last_stc_update, (2000u - 50u) * 45u);
	rf_poke32(SNDB + 0x108, (128u / 16) << 16 | (256 / 16));
	x.tstamp_ms = 2032;
	CHECK_EQ(drv->transfer(pl, &x), 0);	/* queued 128, sent 256 */
	CHECK_EQ(last_stc_update, (2032u - 50u - 32u * 128u / 256u) * 45u);
	CHECK_EQ(n_stc_update, 2);
	drv->trigger(pl, SND_TRIGGER_STOP);
	drv->hw_free(pl);
}

/* ===================== chime smoke test ===================== */

/*
 * The order below is the one the SDK sound core (sound/snd_core.c) uses
 * for the calls the loader's showlogo chime makes: for each platform
 * HW_PARAMS = per platform DAI {SRC_SEL ioctl, hw_params}, card DAIs,
 * platform; START = DAIs then platform; XFER = get_avail then transfer;
 * DROP = DAIs STOP then platform STOP; HW_FREE = volume_mute(1), platform
 * STOP, platform hw_free, DAIs STOP + hw_free, card DAIs hw_free.
 */
static const char *const i2so_dais[] = { "i2so-dai", "pwm-dac-dai",
					 "hdmi-audio-for-i2so-dai" };
static const char *const spo_dais[] = { "spo-dai", "hdmi-audio-for-spo-dai" };

static int core_hw_params(struct snd_soc_platform *pl, const char *const *dl,
			  int n, struct snd_pcm_params *p)
{
	uint32_t src = p->pcm_source;
	int i, r;

	for (i = 0; i < n; i++) {
		struct snd_soc_dai *d = dai(dl[i]);

		d->driver->ioctl(d, SND_IOCTL_SRC_SEL, &src);
		r = d->driver->hw_params(d, p);
		if (r)
			return r;
	}
	r = dai("apll-dai")->driver->hw_params(dai("apll-dai"), p);
	if (r)
		return r;
	return pl->driver->hw_params(pl, p);
}

static void core_trigger(struct snd_soc_platform *pl, const char *const *dl,
			 int n, unsigned int cmd)
{
	int i;

	for (i = 0; i < n; i++)
		dai(dl[i])->driver->trigger(dai(dl[i]), cmd);
	pl->driver->trigger(pl, cmd);
}

static void core_hw_free(struct snd_soc_platform *pl, const char *const *dl,
			 int n)
{
	int i;

	if (pl->driver->volume_mute)
		pl->driver->volume_mute(pl, true);
	pl->driver->trigger(pl, SND_TRIGGER_STOP);
	pl->driver->hw_free(pl);
	for (i = 0; i < n; i++) {
		dai(dl[i])->driver->trigger(dai(dl[i]), SND_TRIGGER_STOP);
		dai(dl[i])->driver->hw_free(dai(dl[i]));
	}
	dai("apll-dai")->driver->hw_free(dai("apll-dai"));
}

/* the DMA engine: consume n bytes from the ring, raise the period IRQ */
static size_t dma_rd;
static void dma_consume(uint8_t *sink, size_t *sinklen, size_t n)
{
	struct i2so_platform_device *d = &i2so_platform_dev;
	uint32_t widx = rf_peek32(SNDB + 0x038) & 0xffff;
	size_t w = 16u * widx, avail, k;

	if (!(rf_peek32(SNDB + 0x004) >> 16 & 1))
		return;				/* DMA not running */
	avail = w >= dma_rd ? w - dma_rd : w + d->dma_size - dma_rd;
	if (n > avail)
		n = avail;
	for (k = 0; k < n; k++)
		sink[(*sinklen)++] = ((uint8_t *)d->dma_buf)[(dma_rd + k) %
							     d->dma_size];
	dma_rd = (dma_rd + n) % d->dma_size;
	rf_poke32(SNDB + 0x038, (uint32_t)(dma_rd / 16) << 16 | widx);
	rf_poke32(SNDB + 0x008, rf_peek32(SNDB + 0x008) | 1u << 16);
	cr_aud_i2so_isr();
	run_work();
}

static void t_chime(void)
{
	struct snd_soc_platform *spo = cr_aud_spo_platform();
	struct snd_pcm_params p = P(48000, SND_PCM_FORMAT_S16_LE, 2, 16);
	struct snd_hw_info hi;
	enum { FRAMES = 9600 };			/* 200 ms chime */
	int16_t *pcm = malloc(FRAMES * 4);
	uint8_t *sink = malloc(FRAMES * 4 + 4096);
	size_t sinklen = 0, done = 0;
	uint8_t vol_old = 0, v100 = 100;
	int i, guard = 0, bad = 0;

	for (i = 0; i < FRAMES; i++) {
		pcm[2 * i] = (int16_t)(i * 13);
		pcm[2 * i + 1] = (int16_t)(-i * 7);
	}
	i2so_reset_dev();
	i2so_platform_dev.volume = 30;	/* DT/sysdata volume at boot */
	rf_reset();
	rf_poke32(SYSB, 0x1600u << 16);
	dma_rd = 0;

	/* open + GET_VOLUME, SET_MUTE 1, SET_VOLUME 100 */
	i2so_platform_driver.get_volume(&i2so_pl, &vol_old);
	CHECK_EQ(vol_old, 30);
	i2so_platform_driver.mute(&i2so_pl, true);
	i2so_platform_driver.set_volume(&i2so_pl, &v100);

	p.access = SND_PCM_ACCESS_RW_INTERLEAVED;
	p.sync_mode = 0;			/* FREERUN */
	p.align = SND_PCM_ALIGN_LEFT;
	p.period_size = 256;
	p.periods = 4;
	p.start_threshold = 2;
	p.pcm_source = SND_SPO_SOURCE_I2SODMA;	/* S/PDIF mirrors I2SO */
	CHECK_EQ(core_hw_params(spo, spo_dais, 2, &p), 0);
	p.pcm_source = SND_PCM_SOURCE_AUDPAD;
	CHECK_EQ(core_hw_params(&i2so_pl, i2so_dais, 3, &p), 0);
	/* PLL programmed once for the 48k family, S/PDIF at 48 kHz */
	CHECK_EQ(rf_peek32(SYSB + 0x474), 0x106000);
	CHECK_EQ(rf_peek32(SNDB + 0x168), 0xab0080b8);
	CHECK_EQ(rf_peek32(SYSB + 0x148), 0x080000c0);
	CHECK_EQ(i2so_platform_driver.get_hw_info(&i2so_pl, &hi), 0);
	CHECK_EQ(hi.dma_size, 4096);		/* the loader requires this */
	core_trigger(spo, spo_dais, 2, SND_TRIGGER_START);
	core_trigger(&i2so_pl, i2so_dais, 3, SND_TRIGGER_START);
	CHECK_EQ(rf_peek32(SNDB + 0x050) >> 29 & 1, 1);
	CHECK_EQ(rf_peek32(SNDB + 0x004) & 0x202, 0x202);	/* S/PDIF on */
	CHECK_EQ(rf_peek32(0xb882c00cu) >> 24 & 1, 1);	/* HDMI audio */
	i2so_platform_driver.mute(&i2so_pl, false);	/* SET_MUTE 0 */

	/* XFER loop: the loader retries while the core returns < 0 */
	while (done < FRAMES && guard++ < 100000) {
		snd_pcm_uframes_t av = i2so_platform_driver.get_avail(&i2so_pl);
		size_t n = FRAMES - done < 256 ? FRAMES - done : 256;

		if (av < n) {			/* core: -EAGAIN, retry */
			dma_consume(sink, &sinklen, 1024);
			continue;
		}
		CHECK_EQ(xfer((uint8_t *)pcm + done * 4, n, 0), 0);
		done += n;
	}
	CHECK_EQ(done, FRAMES);
	while (sinklen < FRAMES * 4 && guard++ < 100000) {
		size_t before = sinklen;

		dma_consume(sink, &sinklen, 1024);
		if (sinklen == before)
			break;
	}
	CHECK_EQ(sinklen, FRAMES * 4);		/* 38400 = 1200 x 32 */
	for (i = 0; i < FRAMES * 4 && (size_t)i < sinklen; i++)
		bad |= sink[i] != ((uint8_t *)pcm)[i];
	CHECK(!bad);

	/* SET_MUTE 1, DROP both, SET_VOLUME old, HW_FREE both */
	i2so_platform_driver.mute(&i2so_pl, true);
	core_trigger(&i2so_pl, i2so_dais, 3, SND_TRIGGER_STOP);
	core_trigger(spo, spo_dais, 2, SND_TRIGGER_STOP);
	i2so_platform_driver.set_volume(&i2so_pl, &vol_old);
	CHECK_EQ(i2so_platform_dev.volume, 30);
	core_hw_free(spo, spo_dais, 2);
	core_hw_free(&i2so_pl, i2so_dais, 3);
	CHECK(i2so_platform_dev.dma_buf == NULL);
	CHECK_EQ(rf_peek32(SNDB + 0x050) >> 29 & 1, 0);
	CHECK_EQ(rf_peek32(0xb882c00cu) >> 24 & 1, 0);
	free(pcm);
	free(sink);
}

int main(void)
{
	/* the VF320 loader device tree, as far as audio is concerned */
	dt_reset();
	dt_add("/hcrtos/i2so");
	dt_add("/hcrtos/i2s");
	dt_add("/hcrtos/spdif-out");
	dt_add("/hcrtos/hdmi");
	dt_add("/hcrtos/pwm-dac");
	dt_add("/hcrtos/hdmi_rx");
	dt_add("/hcrtos/pcmi1");
	dt_u32s[dt_nu].node = "/hcrtos/i2so";
	dt_u32s[dt_nu].prop = "mute-polar";
	dt_u32s[dt_nu++].val = 1;
	dt_strs[dt_ns].node = "/hcrtos/i2s";
	dt_strs[dt_ns].prop = "ejtag";
	dt_strs[dt_ns++].val = "disabled";
	pm_mute_present = 1;

	rf_reset();
	CHECK_EQ(i2s_dai_init(), 0);
	CHECK_EQ(rf_peek32(SYSB + 0x094), 0x10000);
	CHECK_EQ(ndais, 7);
	CHECK(!strcmp(dais[0]->name, "i2so-dai"));
	CHECK(!strcmp(dais[6]->name, "i2si-dai"));
	CHECK_EQ(spo_dai_init(), 0);
	CHECK_EQ(hdmi_audio_dai_init(), 0);
	CHECK_EQ(htx_dai_init(), 0);
	CHECK_EQ(htx_platform_init(), 0);
	CHECK_EQ(spo_platform_init(), 0);
	CHECK_EQ(pcmi_dai_init(), 0);		/* no node: nothing */
	CHECK_EQ(pcmi1_dai_init(), 0);
	CHECK_EQ(pcmi2_dai_init(), 0);
	CHECK_EQ(hc16xx_link_init(), 0);
	CHECK_EQ(pwm_dai_init(), 0);
	CHECK_EQ(cr_aud_spo_platform()->driver->probe(cr_aud_spo_platform()),
		 0);
	CHECK_EQ(i2so_platform_driver.probe(&i2so_pl), 0);
	i2so_pl.head.next = i2so_pl.head.prev = &i2so_pl.head;

	RUN(t_init_and_links);
	RUN(v1_apll);
	RUN(v2_i2s);
	RUN(v3_spo);
	RUN(v4_i2so);
	RUN(v5_spo_platform);
	RUN(v6_pwm);
	RUN(v7_downmix);
	RUN(t_rates_gain);
	RUN(t_i2so_ring);
	RUN(t_i2so_sync2);
	RUN(t_i2so_irq_mute_drain);
	RUN(t_spo_platform);
	RUN(t_chime);
	TEST_MAIN_END();
}
