/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * clean-room implementation from specs/libauddsp.md
 *
 * Internal header.  On the target the public types and prototypes come
 * from the SDK header kernel/drivers/resample.h; host tests
 * (CR_HOST_TEST) get identical layouts here.
 */
#ifndef CR_AUDDSP_H
#define CR_AUDDSP_H

#include <stdint.h>
#include <stddef.h>

#ifdef CR_HOST_TEST
#include <stdbool.h>
typedef int snd_pcm_format_t;
typedef int snd_pcm_access_t;
typedef unsigned long snd_pcm_uframes_t;
#define SND_PCM_FORMAT_S8	0
#define SND_PCM_FORMAT_U8	1
#define SND_PCM_FORMAT_S16_LE	2
#define SND_PCM_FORMAT_S16_BE	3
#define SND_PCM_FORMAT_U16_LE	4
#define SND_PCM_FORMAT_U16_BE	5
#define SND_PCM_FORMAT_S24_LE	6
#define SND_PCM_FORMAT_U24_LE	8
#define SND_PCM_FORMAT_S32_LE	10
#define SND_PCM_FORMAT_U32_LE	12
#define SND_PCM_ACCESS_RW_INTERLEAVED		0
#define SND_PCM_ACCESS_RW_NONINTERLEAVED	1
#define MAX_RESCALE_CHANNELS 8
struct rescale_hermite {
	unsigned int delta;
	unsigned int phase;
	int32_t history[MAX_RESCALE_CHANNELS][3];
	unsigned int frequency;
	unsigned int frequency_out;
};
typedef struct {
	int S_16_32[8];
	int S_32_24[8];
	int S_24_48[8];
} WebRtcSpl_State16khzTo48khz;
typedef struct {
	int S_48_48[16];
	int S_48_32[8];
	int S_32_16[8];
} WebRtcSpl_State48khzTo16khz;
#define RESAMPLE_REMAINS_LEN 1280
struct rescale_webrtc {
	int sample_rate_in;
	int sample_rate_out;
	int16_t *tmp_mem;
	size_t tmp_mem_size;
	void *tmp_data_planner;
	size_t tmp_data_planner_size;
	int16_t remains_buf[2][RESAMPLE_REMAINS_LEN * 2];
	size_t remains[2];
	int tmp_value[496];
	int state[10][8];
	WebRtcSpl_State16khzTo48khz state2[2];
	WebRtcSpl_State48khzTo16khz state3[2];
	int access;
	int format;
	int align;
};
void init_hermite_scale(struct rescale_hermite *r, int in_freq, int out_freq);
void resample_flush(struct rescale_hermite *r);
int resample_process(struct rescale_hermite *r, int *in, int *out,
		     snd_pcm_uframes_t frames, snd_pcm_uframes_t ipitch,
		     snd_pcm_access_t access, snd_pcm_format_t format,
		     uint8_t channels_in);
int resample_process_multi_times(struct rescale_webrtc *param, void *in,
				 void *out, int frames, int ipitch,
				 uint8_t channels_in);
#else
#include <stdbool.h>
#include <kernel/drivers/resample.h>
#endif

/* exported without a public declaration (spec section 2) */
int compute_mode(int in_freq_hz, int out_freq_hz);
int buffer_size_ensure(int16_t **buf, size_t *size, size_t new_size);
int resample_multi(struct rescale_webrtc *p, int samples, int16_t *out,
		   int16_t *in, int ch, int *out_len);
#define CR_RESAMPLE_FN(name) \
	int name(struct rescale_webrtc *p, int samples, int16_t *out, \
		 int16_t *in, int ch, int *out_len)
CR_RESAMPLE_FN(resample_1_to_2);
CR_RESAMPLE_FN(resample_1_to_3);
CR_RESAMPLE_FN(resample_1_to_4);
CR_RESAMPLE_FN(resample_1_to_6);
CR_RESAMPLE_FN(resample_1_to_8);
CR_RESAMPLE_FN(resample_2_to_1);
CR_RESAMPLE_FN(resample_2_to_3);
CR_RESAMPLE_FN(resample_3_to_4);
CR_RESAMPLE_FN(resample_4_to_1);
CR_RESAMPLE_FN(resample_8_to_1);
CR_RESAMPLE_FN(resample_8_to_3);
CR_RESAMPLE_FN(resample_16_to_1);
CR_RESAMPLE_FN(resample_32_to_1);
void WebRtcSpl_Resample16khzTo48khz_left(const int16_t *in, int16_t *out,
					 WebRtcSpl_State16khzTo48khz *st,
					 int *tmpmem, int left);

/* provided by libauddrv (audsink) */
void audsink_copy_to_s16lep(void *dst, void *src, int frames, int ipitch,
			    int channels, int format, int access, int align);

#endif /* CR_AUDDSP_H */
