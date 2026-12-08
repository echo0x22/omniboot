# SPDX-License-Identifier: GPL-2.0-only
# clean-room aplugin/libauddsp.a (resampler part) -- see SOURCES.md, ../STATUS.md
# third_party/webrtc: unmodified WebRTC files, BSD-3-Clause (LICENSE there)
LIB  := auddsp
SRCS := src/hermite.c src/webrtc_resample.c \
	third_party/webrtc/resample_by_2.c \
	third_party/webrtc/resample_by_2_internal.c \
	third_party/webrtc/resample_fractional.c \
	third_party/webrtc/resample_48khz.c
CFLAGS += -I$(CURDIR)/third_party/compat
include ../mk/sdk.mk
