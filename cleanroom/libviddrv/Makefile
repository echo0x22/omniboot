# SPDX-License-Identifier: GPL-2.0-only
# clean-room libviddrv.a -- VF320 boot path (display bring-up, /dev/dis,
# DE interrupt, PQ, g_sysdts, device registry, viddec packet input), chip/clock helpers and the
# exported OSAL; see SOURCES.md, ../STATUS.md.  src/vid_seq_data.c is
# generated: python3 tools/gen_vid_seq.py ../../re/specs/libviddrv/vectors;
# src/vid_tables.c: python3 tools/gen_vid_tables.py ../../re/specs/libviddrv/vectors
LIB  := viddrv
SRCS := src/chip.c src/osal.c src/vid_dev.c src/vid_seq.c src/vid_seq_data.c \
	src/vid_dis.c src/vid_pq.c src/vid_vdec.c src/vid_stream.c src/vid_plugin.c \
	src/vid_tables.c
include ../mk/sdk.mk

$(OBJDIR)/src/vid_stream.o $(OBJDIR)/src/vid_vdec.o $(OBJDIR)/src/vid_plugin.o: include/vid_stream.h include/vid_sdk.h $(CLEANROOM)/include/cr_vdec.h
