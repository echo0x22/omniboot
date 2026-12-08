# SPDX-License-Identifier: GPL-2.0-only
#
# Host acceptance tests for the clean-room libraries.  Only the portable
# cores are compiled here (CR_HOST_TEST); MMIO goes to harness/musb_sim.c.
#   make -C tests        build and run everything

CR	:= ..
HOSTCC	?= cc
CFLAGS	:= -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter \
	   -fsanitize=address,undefined -DCR_HOST_TEST \
	   -I$(CR)/include -I$(CR)/tests
OUT	:= build

all: run

$(OUT)/test_usb_msc: test_usb_msc.c harness/musb_sim.c \
		$(CR)/libusbdrv/src/musb_host.c $(CR)/libusbdrv/src/usb_core.c \
		$(CR)/libusbdrv/src/usb_hub.c \
		$(CR)/libusbdrv_msc/src/bot_scsi.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(CR)/libusbdrv/include \
		-I$(CR)/libusbdrv_msc/include -o $@ $^

$(OUT)/test_lnx: test_lnx.c $(CR)/liblnx/src/kfifo.c $(CR)/liblnx/src/sort.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(CR)/liblnx/include -o $@ $^

# The RTOS-facing liblnx sources on host models (harness/lnx_rtos_shim.c).
# A 32-bit build (liblnx relies on 32-bit KSEG pointers), so it needs a
# host compiler with -m32; without one the program is replaced by a stub
# that prints SKIP.  Not part of the O32 qemu set (user space there cannot
# map the KSEG-like pool).
M32		?= -m32
LNX_RTOS_SRC	:= $(addprefix $(CR)/liblnx/src/,sched_kthread.c softirq_rcu.c \
		   workqueue.c timer_dma_init.c rwsem_notifier.c)
LNX_RTOS_HDRS	:= freertos/FreeRTOS.h freertos/task.h freertos/semphr.h \
		   freertos/event_groups.h nuttx/wqueue.h kernel/completion.h \
		   linux/kthread.h linux/sched.h linux/list.h linux/rwsem.h \
		   linux/notifier.h linux/workqueue.h linux/timer.h linux/dma-mapping.h \
		   linux/interrupt.h linux/rcupdate.h linux/kfifo.h linux/sort.h cpu_func.h
$(OUT)/lnx_rtos_inc/.stamp: harness/lnx_rtos_shim.h Makefile
	@for h in $(LNX_RTOS_HDRS); do mkdir -p $(OUT)/lnx_rtos_inc/$$(dirname $$h); \
		echo '#include "lnx_rtos_shim.h"' > $(OUT)/lnx_rtos_inc/$$h; done
	@echo '#include_next <linux/errno.h>' > $(OUT)/lnx_rtos_inc/linux/errno.h
	@touch $@

$(OUT)/test_lnx_rtos: test_lnx_rtos.c harness/lnx_rtos_shim.c $(LNX_RTOS_SRC) \
		harness/lnx_rtos_shim.h $(CR)/liblnx/include/lnx_compat.h \
		$(OUT)/lnx_rtos_inc/.stamp
	@if echo 'int main(void){return 0;}' | $(HOSTCC) $(M32) \
		-fsanitize=address,undefined -pthread -x c - -o $@.probe 2>/dev/null; then \
		rm -f $@.probe; set -x; \
		$(HOSTCC) $(CFLAGS) $(M32) -UCR_HOST_TEST -pthread -Wno-cast-function-type \
		-I$(OUT)/lnx_rtos_inc -I$(CR)/tests/harness -I$(CR)/liblnx/include \
		-Wl,--wrap=calloc,--wrap=malloc,--wrap=free -o $@ $(filter %.c,$^); \
	else \
		echo 'int main(void){puts("SKIP test_lnx_rtos: no $(M32) host compiler"); puts("0 checks, 0 failures"); return 0;}' | \
		$(HOSTCC) -include stdio.h -x c - -o $@; \
	fi

$(OUT)/test_avsync: test_avsync.c harness/regfile.c \
		$(CR)/libavsync/src/avsync_core.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(CR)/libavsync/include -o $@ $^

$(OUT)/test_mipi: test_mipi.c harness/regfile.c \
		$(CR)/libmipidrv/src/mipi_core.c $(CR)/libmipidrv/src/mipi_ioctl.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(CR)/libmipidrv/include -o $@ $^

$(OUT)/test_msc_disk: test_msc_disk.c harness/musb_sim.c \
		$(CR)/libusbdrv/src/musb_host.c $(CR)/libusbdrv/src/usb_core.c \
		$(CR)/libusbdrv/src/usb_hub.c $(CR)/libusbdrv_msc/src/bot_scsi.c \
		$(CR)/libusbdrv_msc/src/msc_disk.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(CR)/libusbdrv/include \
		-I$(CR)/libusbdrv_msc/include -o $@ $^

AD := $(CR)/libauddsp
$(OUT)/test_auddsp: test_auddsp.c harness/sha256.c $(AD)/src/hermite.c \
		$(AD)/src/webrtc_resample.c $(AD)/third_party/webrtc/resample_by_2.c \
		$(AD)/third_party/webrtc/resample_by_2_internal.c \
		$(AD)/third_party/webrtc/resample_fractional.c \
		$(AD)/third_party/webrtc/resample_48khz.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -fno-sanitize=signed-integer-overflow,shift \
		-I$(AD)/include -I$(AD)/third_party/compat -o $@ $^

$(OUT)/test_vid_chip: test_vid_chip.c harness/regfile.c $(CR)/libviddrv/src/chip.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(CR)/libviddrv/include -o $@ $^

AU := $(CR)/libauddrv
$(OUT)/test_auddrv: test_auddrv.c harness/regfile.c $(AU)/src/aud_common.c \
		$(AU)/src/aud_dai.c $(AU)/src/aud_i2so.c $(AU)/src/aud_spo.c \
		$(AU)/src/aud_downmix.c $(AU)/src/aud_stubs.c
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -Wno-cast-function-type -I$(AU)/include -o $@ $^

HD := $(CR)/libviddrv_h264dec
PICTURE_SRC := $(HD)/src/h264_parse.c $(HD)/src/h264_hw.c $(HD)/src/h264_picture.c
PLAYER_SRC := $(HD)/src/h264_dpb.c $(HD)/src/h264_ve.c $(HD)/src/h264_player.c \
	harness/h264_host.c
VD := $(CR)/libviddrv
SDK ?= $(abspath $(CR)/../../../SDK-rtos)
VID_UAPI := $(SDK)/components/kernel/source/include/uapi
VEC_DIR ?= $(CR)/../re/specs/libviddrv/vectors

# The paths are compiled into the test. Changing either must invalidate a cached binary.
.PHONY: FORCE
$(OUT)/vid_boot.paths: FORCE
	@mkdir -p $(OUT)
	@printf '%s\n' "$(abspath $(VID_UAPI))" "$(abspath $(VEC_DIR))" > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

$(OUT)/viddec_vectors.h: viddec_vectors.py $(VEC_DIR)/viddec-boot.json $(OUT)/vid_boot.paths
	python3 $< "$(abspath $(VEC_DIR))/viddec-boot.json" "$@"

$(OUT)/viddec_session_vectors.h: viddec_session_vectors.py $(VEC_DIR)/viddec-session.json $(OUT)/vid_boot.paths
	python3 $< "$(abspath $(VEC_DIR))/viddec-session.json" "$@"

$(OUT)/h264_playback_steps.h: h264_playback_steps.py $(VEC_DIR)/h264-boot-playback.json \
		$(VEC_DIR)/viddec-boot.json $(OUT)/vid_boot.paths
	python3 $< "$(abspath $(VEC_DIR))/h264-boot-playback.json" \
		"$(abspath $(VEC_DIR))/viddec-boot.json" "$@"

$(OUT)/test_vid_boot: test_vid_boot.c test_vid_stream.c test_vid_session.c test_vid_play.c \
		test_vid_playback.c $(OUT)/h264_playback_steps.h \
		$(PICTURE_SRC) $(PLAYER_SRC) $(HD)/src/h264_plugin.c \
		$(HD)/src/h264_status.c $(CR)/libavsync/src/avsync_core.c $(HD)/include/h264dec.h \
		$(HD)/include/h264_os.h $(CR)/include/cr_vdec.h harness/h264_host.h \
		harness/regfile.c $(VD)/src/vid_dev.c \
		$(VD)/src/vid_seq.c $(VD)/src/vid_seq_data.c $(VD)/src/vid_tables.c $(VD)/src/vid_dis.c \
		$(VD)/src/vid_pq.c $(VD)/src/vid_vdec.c $(VD)/src/vid_stream.c $(VD)/src/vid_plugin.c \
		$(VD)/include/vid_sdk.h $(VD)/include/vid_stream.h $(OUT)/viddec_vectors.h $(OUT)/viddec_session_vectors.h \
		$(addprefix $(VID_UAPI)/hcuapi/,viddec.h vidmp.h common.h codec_id.h iocbase.h avsync.h)
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -Wno-format-nonliteral -Wl,--wrap=calloc -I$(CR)/libavsync/include -I$(HD)/include -I$(VD)/include -I$(OUT) \
		-idirafter "$(VID_UAPI)" '-DVEC_DIR="$(abspath $(VEC_DIR))"' \
		'-DTRACE_DIR="$(OUT)"' -o $@ $(filter %.c,$^)

$(OUT)/test_h264: test_h264.c test_h264_picture.c test_h264_status.c test_h264_play.c \
		test_h264_dpb.c $(PICTURE_SRC) $(PLAYER_SRC) \
		$(HD)/src/h264_plugin.c $(HD)/src/h264_status.c harness/regfile.c \
		$(HD)/include/h264dec.h $(HD)/include/h264_os.h $(CR)/include/cr_io.h \
		$(CR)/include/cr_vdec.h harness/h264_host.h $(OUT)/viddec_vectors.h $(OUT)/vid_boot.paths \
		$(addprefix $(VID_UAPI)/hcuapi/,avsync.h vidmp.h iocbase.h viddec.h)
	@mkdir -p $(OUT)
	$(HOSTCC) $(CFLAGS) -I$(HD)/include -I$(OUT) -idirafter "$(VID_UAPI)" -o $@ $(filter %.c,$^)

TESTS := test_lnx test_lnx_rtos test_usb_msc test_msc_disk test_avsync test_mipi \
	 test_auddsp test_vid_chip test_auddrv test_vid_boot test_h264

# test_vid_boot writes one trace per playback variant; compare them with
# the original's vectors afterwards.
run: $(addprefix $(OUT)/,$(TESTS))
	@fail=0; for t in $(TESTS); do echo "== $$t"; \
		./$(OUT)/$$t || fail=1; done; \
	echo "== h264_playback_compare"; \
	python3 h264_playback_compare.py "$(abspath $(VEC_DIR))/h264-boot-playback.json" \
		$(OUT) || fail=1; exit $$fail

clean:
	rm -rf $(OUT)

.PHONY: all run clean
