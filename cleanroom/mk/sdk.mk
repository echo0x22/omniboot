# SPDX-License-Identifier: GPL-2.0-only
#
# Shared build fragment for the clean-room replacement archives.
#
# Mirrors how the HCRTOS SDK compiles kernel-side code for the bootloader
# (output-bl): the same cross compiler, BR2_TARGET_CFLAGS, the SDK's
# Makefile.rules additions and the same include roots the kernel installs
# into staging/usr/include_fix.  Nothing in the SDK is modified; the SDK is
# only read for headers.
#
# Per-library Makefiles set LIB (archive base name, e.g. usbdrv_msc) and
# SRCS (sources relative to the library directory), then include this file.

CLEANROOM	?= $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
SDK		?= $(abspath $(CLEANROOM)/../../../SDK-rtos)
SDK_OUT		?= $(SDK)/output-bl
CROSS		?= /opt/mips32-mti-elf/2019.09-03-2/bin/mips-mti-elf-

CC		:= $(CROSS)gcc
AR		:= $(CROSS)ar
NM		:= $(CROSS)nm

# BR2_TARGET_CFLAGS of the bootloader configuration (output-bl/.config)
SDK_CFLAGS	:= -g -EL -mips2 -Os -msoft-float -fsigned-char -W \
		   -ffunction-sections -Wformat=2 -D_FORTIFY_SOURCE=0 \
		   -fdata-sections -G0
# build/Makefile.rules additions
SDK_CFLAGS	+= -Wno-error -Wstrict-prototypes -fno-builtin-printf \
		   -Wstack-protector -D__DEBUG__ -D__HCRTOS__

SDK_INCLUDES	:= -I$(SDK_OUT)/staging/usr/include_fix \
		   -I$(SDK_OUT)/staging/usr/include \
		   -I$(SDK_OUT)/include \
		   -I$(SDK)/components/prebuilts/boot/sysroot/usr/include

LIBDIR		?= $(CURDIR)
OBJDIR		?= $(LIBDIR)/build
ARCHIVE		:= $(OBJDIR)/lib$(LIB).a

# Keep source-level debug info usable across public checkouts.
CFLAGS		+= -fdebug-prefix-map=$(CLEANROOM)=cleanroom \
		   -fdebug-prefix-map=$(SDK)=sdk
CFLAGS		+= $(SDK_CFLAGS) $(SDK_INCLUDES) -I$(LIBDIR)/include \
		   -I$(CLEANROOM)/include -Wall -Wno-unused-parameter -Wno-unused-function

OBJS		:= $(patsubst %.c,$(OBJDIR)/%.o,$(SRCS))

all: $(ARCHIVE)

ifeq ($(V),1)
Q :=
else
Q := @
endif

$(OBJDIR)/%.o: $(LIBDIR)/%.c $(CLEANROOM)/mk/sdk.mk
	@mkdir -p $(dir $@)
	@echo "  CC      $(LIB): $<"
	$(Q)$(CC) -c $(CFLAGS) -MMD -MP -MF $(@:.o=.d) -o $@ $(patsubst $(LIBDIR)/%,%,$<)

# header dependencies: a changed header rebuilds every object that includes it
# (a stale object with an old struct layout corrupted memory, 2026-11-28)
-include $(OBJS:.o=.d)

$(ARCHIVE): $(OBJS)
	@rm -f $@
	@echo "  AR      $@"
	$(Q)$(AR) rcsD $@ $^

# Exported (global, defined) symbols of the archive, for STATUS.md and the
# link test.
symbols: $(ARCHIVE)
	@$(NM) -g --defined-only $(ARCHIVE) | awk 'NF==3 {print $$3}' | sort -u

clean:
	rm -rf $(OBJDIR)

.PHONY: all clean symbols
