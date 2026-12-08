/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libauddrv.md
 *
 * Portability header of the clean-room libauddrv.  On the target it pulls
 * the SDK's public headers (interface only).  For host acceptance tests
 * (CR_HOST_TEST) it provides the same structure layouts and constants and
 * declares the SDK services, which the tests implement as mocks.
 */
#ifndef CR_AUD_SDK_H
#define CR_AUD_SDK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "cr_io.h"

#ifdef CR_HOST_TEST

/* ---- hcuapi/snd.h ---- */
typedef unsigned long snd_pcm_uframes_t;
typedef int snd_pcm_access_t;
typedef int snd_pcm_format_t;
typedef uint32_t snd_pcm_source_t;
typedef uint32_t snd_pcm_dest_t;

#define SND_PCM_ACCESS_RW_INTERLEAVED		0
#define SND_PCM_ACCESS_RW_NONINTERLEAVED	1
#define SND_PCM_FORMAT_S8	0
#define SND_PCM_FORMAT_U8	1
#define SND_PCM_FORMAT_S16_LE	2
#define SND_PCM_FORMAT_S16_BE	3
#define SND_PCM_FORMAT_U16_LE	4
#define SND_PCM_FORMAT_U16_BE	5
#define SND_PCM_FORMAT_S24_LE	6
#define SND_PCM_FORMAT_S24_BE	7
#define SND_PCM_FORMAT_U24_LE	8
#define SND_PCM_FORMAT_U24_BE	9
#define SND_PCM_FORMAT_S32_LE	10
#define SND_PCM_FORMAT_S32_BE	11
#define SND_PCM_FORMAT_U32_LE	12
#define SND_PCM_FORMAT_U32_BE	13
#define SND_PCM_FORMAT_RAW	50
#define SND_PCM_ALIGN_LEFT	0
#define SND_PCM_ALIGN_RIGHT	1
#define SND_PCM_SOURCE_AUDPAD	0
#define SND_PCM_SOURCE_HDMIRX	1
#define SND_SPO_SOURCE_I2SODMA	0
#define SND_SPO_SOURCE_SPODMA	1
#define SND_SPO_SOURCE_HDMI_RX	2
#define SND_PCM_DEST_DMA	0
#define SND_PCM_DEST_BYPASS	1

#define SND_IOCTL_DELAY			0x40040805u
#define SND_IOCTL_DRAIN			0x20000806u
#define SND_IOCTL_SRC_SEL		0x8004080du
#define SND_IOCTL_SRC_SEL_CLEAR		0x8004080eu
#define SND_IOCTL_GET_HW_INFO		0x40480810u
#define SND_IOCTL_SET_TWOTONE		0x80100813u
#define SND_IOCTL_SET_LR_BALANCE	0x80080814u
#define SND_IOCTL_SET_EQ6		0x80080815u
#define SND_IOCTL_SET_FLUSH_TIME	0x20000816u
#define SND_IOCTL_SET_EQ_ONOFF		0x20000818u
#define SND_IOCTL_SET_EQ_BAND		0x80100819u
#define SND_IOCTL_SET_PBE		0x2000081au
#define SND_IOCTL_SET_PBE_PRECUT	0x2000081bu
#define SND_IOCTL_SET_AUTO_MUTE_ONOFF	0x2000081cu
#define SND_IOCTL_SET_DRC_PARAM		0x8008081fu
#define SND_IOCTL_GET_DRC_PARAM		0x4008081fu
#define SND_IOCTL_SET_EOF		0x20000821u
#define SND_IOCTL_SET_HDMI_MUTE		0x20000822u
#define SND_EVENT_AUDIO_INFO		0x80380832u
#define SND_EVENT_UNDERRUN		0x20000833u

struct snd_capability {
	uint32_t rates;
	uint64_t formats;
};

struct snd_pcm_params {
	snd_pcm_access_t access;
	snd_pcm_format_t format;
	int codec_id;
	unsigned int rate;
	uint8_t align;
	uint8_t sync_mode;
	uint8_t channels;
	uint8_t bitdepth;
	uint16_t start_threshold;
	snd_pcm_source_t pcm_source;
	snd_pcm_dest_t pcm_dest;
	uint32_t period_size;
	uint32_t periods;
	uint32_t audio_flush_thres;
	uint16_t spo_iec_pc;
	uint16_t no_preamble;
	uint32_t use_spo_dma;
	int slave_mode;
};

struct snd_xfer {
	void *data;
	snd_pcm_uframes_t frames;
	uint32_t tstamp_ms;
};

struct snd_hw_info {
	uint32_t dma_addr;
	uint32_t dma_size;
	struct snd_pcm_params pcm_params;
	uint32_t i2si_wr_idx_register;
	uint32_t i2si_rd_idx_register;
};

struct snd_twotone {
	int onoff;
	int tt_mode;
	int bass_index;
	int treble_index;
};

struct snd_lr_balance {
	int onoff;
	int lr_balance_index;
};

struct snd_audio_eq6 {
	int onoff;
	int mode;
};

struct snd_eq_band_setting {
	int band;
	int cutoff;
	int q;
	int gain;
};

struct snd_drc_setting {
	float peak_dBFS;
	float gain_dBFS;
};

/* ---- kernel/drivers/snd.h ---- */
#define SND_TRIGGER_START		0
#define SND_TRIGGER_STOP		1
#define SND_TRIGGER_PAUSE_PUSH		2
#define SND_TRIGGER_PAUSE_RELEASE	3
enum { SND_STATUS_STOPPED = 0, SND_STATUS_STARTED = 1, SND_STATUS_PAUSED = 2 };
enum { SND_STREAM_PLAYBACK = 0, SND_STREAM_CAPTURE };

struct list_head {
	struct list_head *next, *prev;
};
#define LIST_HEAD_INIT(name) { &(name), &(name) }

struct snd_soc_platform;
struct snd_soc_dai;
struct snd_soc_card;

struct snd_soc_platform_driver {
	int (*probe)(struct snd_soc_platform *platform);
	int (*remove)(struct snd_soc_platform *platform);
	int (*trigger)(struct snd_soc_platform *platform, unsigned int cmd);
	int (*ioctl)(struct snd_soc_platform *platform, unsigned int cmd,
		     void *arg);
	int (*hw_params)(struct snd_soc_platform *platform,
			 struct snd_pcm_params *params);
	int (*hw_free)(struct snd_soc_platform *platform);
	int (*transfer)(struct snd_soc_platform *platform,
			struct snd_xfer *xfer);
	int (*set_volume)(struct snd_soc_platform *platform, uint8_t *pvol);
	int (*get_volume)(struct snd_soc_platform *platform, uint8_t *pvol);
	int (*volume_mute)(struct snd_soc_platform *platform, bool mute);
	int (*mute)(struct snd_soc_platform *platform, bool mute);
	int (*get_hw_info)(struct snd_soc_platform *platform,
			   struct snd_hw_info *hw_info);
	int (*set_record)(struct snd_soc_platform *platform,
			  int kshm_buf_size);
	int (*free_record)(struct snd_soc_platform *platform);
	snd_pcm_uframes_t (*get_avail)(struct snd_soc_platform *platform);
};

struct snd_soc_dai_link_component {
	const char *name;
};

struct snd_soc_platform {
	const char *name;
	const char *devname;
	struct list_head head;
	struct list_head dais;
	uint8_t direction;
	const struct snd_soc_platform_driver *driver;
	struct snd_soc_card *card;
	void *priv;
	const struct snd_soc_dai_link_component *dailinks;
	unsigned int num_dailinks;
};

struct snd_soc_dai_driver {
	int (*probe)(struct snd_soc_dai *dai);
	int (*remove)(struct snd_soc_dai *dai);
	int (*hw_params)(struct snd_soc_dai *dai,
			 struct snd_pcm_params *params);
	int (*hw_free)(struct snd_soc_dai *dai);
	int (*trigger)(struct snd_soc_dai *dai, unsigned int cmd);
	int (*ioctl)(struct snd_soc_dai *dai, unsigned int cmd, void *arg);
	int (*get_capability)(struct snd_soc_dai *dai,
			      struct snd_capability *cap);
};

struct snd_soc_dai {
	const char *name;
	struct list_head head;
	const struct snd_soc_dai_driver *driver;
	void *priv;
};

struct snd_soc_dai_link {
	const struct snd_soc_dai_link_component *dais;
	unsigned int num_dais;
	const struct snd_soc_dai_link_component *platforms;
	unsigned int num_platforms;
};

int snd_soc_register_dai(struct snd_soc_dai *dai);
int snd_soc_register_platform(struct snd_soc_platform *platform);
int snd_soc_register_card(struct snd_soc_dai_link *links);

/* ---- OS services (mocked by the tests) ---- */
struct completion {
	unsigned int done;
};
typedef void (*worker_t)(void *arg);
struct work_s {
	void *dq[2];
	worker_t worker;
	void *arg;
};
#define HPWORK 2
struct pinmux_setting {
	int num_pins;
	struct { int func; int pin; } settings[1];
};
typedef void *kshm_handle_t;
typedef void *EventGroupHandle_t;

void init_completion(struct completion *x);
void complete(struct completion *x);
unsigned long wait_for_completion_timeout(struct completion *x,
					  unsigned long timeout);
int work_queue(int qid, struct work_s *work, worker_t worker, void *arg,
	       long delay);
void work_notifier_signal(unsigned int evtype, void *qualifier);
void work_notifier_signal2(unsigned int evtype, void *qualifier,
			   unsigned long param);
int pinmux_select_setting(struct pinmux_setting *setting);
struct pinmux_setting *fdt_get_property_pinmux(int np, const char *name);
int fdt_node_probe_by_path(const char *path);
typedef uint32_t u32;
int fdt_get_property_u_32_index(int np, const char *name, int index,
				u32 *out);
int fdt_get_property_string_index(int np, const char *name, int index,
				  const char **out);
int gpio_configure(int pad, int pinset);
void gpio_set_output(int pad, bool val);
#define GPIO_DIR_OUTPUT 1
void *memalign(size_t align, size_t size);
void cache_flush(void *src, uint32_t len);
typedef uintptr_t cr_irqarg_t;	/* uint32_t on the 32-bit target */
int xPortInterruptInstallISR(uint32_t irq, void (*isr)(cr_irqarg_t),
			     cr_irqarg_t param);
int xPortIsInISR(void);
#define taskENTER_CRITICAL()	do { } while (0)
#define taskEXIT_CRITICAL()	do { } while (0)
EventGroupHandle_t xEventGroupCreate(void);
void vEventGroupDelete(EventGroupHandle_t g);
uint32_t xEventGroupWaitBits(EventGroupHandle_t g, uint32_t bits, int clear,
			     int all, uint32_t ticks);
int xEventGroupSetBitsFromISR(EventGroupHandle_t g, uint32_t bits, void *w);
kshm_handle_t kshm_create(size_t size);
int kshm_destroy(kshm_handle_t hdl);
size_t kshm_get_free_size(kshm_handle_t hdl);
int kshm_write(kshm_handle_t hdl, void *buf, size_t size);
int register_driver(const char *path, const void *fops, int mode, void *p);
int unregister_driver(const char *path);
enum AVSYNC_STCID { AVSYNC_STCID_0, AVSYNC_STCID_1 };
enum AVSYNC_STATUS { AVSYNC_NORMAL, AVSYNC_DROP, AVSYNC_HOLD,
		     AVSYNC_INVALID };
enum AVSYNC_STATUS avsync_audio_sync_check(enum AVSYNC_STCID id,
					   uint32_t tick);
void avsync_audio_update_stc(enum AVSYNC_STCID id, uint32_t tick);
void avsync_set_stc_tick(enum AVSYNC_STCID id, uint32_t tick);

/* ---- kernel/drivers/platform_register.h ---- */
struct i2so_platform_device {
	const uint32_t irq;
	int status;
	uint8_t remain_buf[32];
	size_t remains;
	void *dma_buf;
	size_t dma_size;
	size_t wr;
	size_t rd;
	size_t avail;
	int32_t basetime;
	struct snd_pcm_params params;
	struct completion completion;
	struct snd_soc_platform *platform;
	struct work_s work;
	int ref_cnt;
	struct pinmux_setting *pinmux_data;
	struct pinmux_setting *pinmux_mute;
	bool mute_polar;
	int force_mute;
	int target_mute;
	uint8_t volume;
	uint8_t fade_en;
	uint8_t fade_step;
	uint8_t stc_checked;
	int stc_check_times;
	int dump_enable;
	uint32_t i2so_rec_size;
	void *record_kshm_hdl;
	void *drc_hdl;
	void *drc_outbuf;
	void *twotone_hdl;
	void *twotone_outbuf;
	int bass_idx;
	int treble_idx;
	int twotone_on_off;
	void *lrbalance_hdl;
	void *lrbalance_outbuf;
	int lrbalance_index;
	int lrbalance_onoff;
	void *eq6_hdl;
	void *eq6_outbuf;
	int eq6_onoff;
	int eq6_mode;
	int mute;
	int flush_time;
	int auto_mute_off;
	int eof;
};

extern struct i2so_platform_device i2so_platform_dev;
extern struct snd_soc_platform_driver i2so_platform_driver;

/* register blocks and IRQ: fixed addresses in the tests */
#define CR_SND_BASE	0xb880a000u
#define CR_DAC_BASE	0xb880b000u
#define CR_SYS_BASE	0xb8800000u
#define CR_SND_IRQ	13u

#else /* target */

#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/event_groups.h>
#include <freertos/portable/int_handler.h>
#include <nuttx/wqueue.h>
#include <nuttx/fs/fs.h>
#include <kernel/ld.h>
#include <kernel/completion.h>
#include <kernel/delay.h>
#include <kernel/module.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/drivers/snd.h>
#include <kernel/drivers/platform_register.h>
#include <kernel/drivers/avinit.h>
#include <hcuapi/snd.h>
#include <hcuapi/gpio.h>
#include <hcuapi/pinmux.h>
#include <hcuapi/kshm.h>
#include <hcuapi/avsync.h>
#include <cpu_func.h>

typedef uint32_t cr_irqarg_t;	/* xPortInterruptInstallISR argument */

#define CR_SND_BASE	((uintptr_t)&SND0)
#define CR_DAC_BASE	((uintptr_t)&SND0_DAC)
#define CR_SYS_BASE	((uintptr_t)&MSYSIO0)
#define CR_SND_IRQ	((uint32_t)(uintptr_t)&SND_INTR)

#endif /* CR_HOST_TEST */

/* register access (spec 2.2: 32-bit read-modify-write of one field) */
#define SND(off)	(CR_SND_BASE + (off))
#define SYS(off)	(CR_SYS_BASE + (off))
#define DAC(off)	(CR_DAC_BASE + (off))

void aud_fld(uintptr_t addr, unsigned int hi, unsigned int lo, uint32_t v);
uint32_t aud_get(uintptr_t addr, unsigned int hi, unsigned int lo);
void aud_sleep_ms(unsigned int ms);

/* library-internal (aud_*.c) */
int rate_group(unsigned int hz);
uint32_t get_closest_rate_in_group(uint32_t hz, int group);
uint32_t rates_filter(uint32_t mask, int group);
int aud_family(unsigned int rate);	/* 0: 44.1k, 1: 48k, -1: neither */

#define AUD_FORMATS_ALL	0x0004000000001557ull

/* downmix tables (section 11): entry k has its own arity, see aud_downmix.c */
typedef void (*aud_downmix_fn)(void);
#define AUD_DOWNMIX_LAYOUTS	25
const aud_downmix_fn *get_audio_downmix_op_16bit(void);
const aud_downmix_fn *get_audio_downmix_op_24bit(void);

uint8_t aud_gain(unsigned int volume);	/* section 9.1 gain table */

#endif /* CR_AUD_SDK_H */
