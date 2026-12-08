# SPDX-License-Identifier: GPL-2.0-only
# clean-room libviddrv_h264dec.a -- bitstream/register side of the H.264
# decoder: parser, VE queues, frame stores, decoder instance and worker.
# See SOURCES.md, ../STATUS.md
LIB  := viddrv_h264dec
SRCS := src/h264_parse.c src/h264_hw.c src/h264_picture.c src/h264_plugin.c src/h264_status.c \
	src/h264_dpb.c src/h264_ve.c src/h264_player.c
include ../mk/sdk.mk

$(OBJS): include/h264dec.h include/h264_os.h $(CLEANROOM)/include/cr_vdec.h
$(OBJDIR)/src/h264_picture.o: $(CLEANROOM)/include/cr_io.h
