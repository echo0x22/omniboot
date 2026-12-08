/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Minimal stand-in for WebRTC's common_audio/signal_processing/include/
 * signal_processing_library.h, holding only what the vendored resampler
 * files in ../../../../webrtc/ use.  The macro, type and prototype
 * definitions are those of the WebRTC project (Copyright (c) 2011 The
 * WebRTC project authors, BSD-3-Clause, see ../../../../webrtc/LICENSE).
 */
#ifndef CR_WEBRTC_SPL_COMPAT_H
#define CR_WEBRTC_SPL_COMPAT_H

#include <stdint.h>
#include <string.h>

#define WEBRTC_SPL_SCALEDIFF32(A, B, C) \
	(C + (B >> 16) * A + (((uint32_t)(B & 0x0000FFFF) * A) >> 16))

static __inline int16_t WebRtcSpl_SatW32ToW16(int32_t value32)
{
	int16_t out16 = (int16_t)value32;

	if (value32 > 32767)
		out16 = 32767;
	else if (value32 < -32768)
		out16 = -32768;
	return out16;
}

typedef struct {
	int32_t S_48_48[16];
	int32_t S_48_32[8];
	int32_t S_32_16[8];
} WebRtcSpl_State48khzTo16khz;

typedef struct {
	int32_t S_16_32[8];
	int32_t S_32_24[8];
	int32_t S_24_48[8];
} WebRtcSpl_State16khzTo48khz;

typedef struct {
	int32_t S_48_24[8];
	int32_t S_24_24[16];
	int32_t S_24_16[8];
	int32_t S_16_8[8];
} WebRtcSpl_State48khzTo8khz;

typedef struct {
	int32_t S_8_16[8];
	int32_t S_16_12[8];
	int32_t S_12_24[8];
	int32_t S_24_48[8];
} WebRtcSpl_State8khzTo48khz;

void WebRtcSpl_Resample48khzTo32khz(const int32_t *In, int32_t *Out,
				    size_t K);
void WebRtcSpl_Resample32khzTo24khz(const int32_t *In, int32_t *Out,
				    size_t K);
void WebRtcSpl_Resample44khzTo32khz(const int32_t *In, int32_t *Out,
				    size_t K);
void WebRtcSpl_DownsampleBy2(const int16_t *in, size_t len, int16_t *out,
			     int32_t *filtState);
void WebRtcSpl_UpsampleBy2(const int16_t *in, size_t len, int16_t *out,
			   int32_t *filtState);

#endif
