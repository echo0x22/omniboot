# SPDX-License-Identifier: GPL-2.0-only
#
# Clean-room replacements for the OmniBoot vendor archives.
#   make            build every archive that has sources (SDK mipsel toolchain)
#   make test       host acceptance tests (tests/)
#   make symbols    list exported symbols per archive
# Override SDK=/path/to/avp and SDK_OUT=... if the tree lives elsewhere.

LIBS := liblnx libusbdrv libusbdrv_msc libavsync libmipidrv libauddsp libauddrv \
	libviddrv libviddrv_h264dec

all:
	@for d in $(LIBS); do $(MAKE) -s -C $$d || exit 1; done

test:
	$(MAKE) -C tests

symbols: all
	@for d in $(LIBS); do echo "== $$d"; $(MAKE) -s -C $$d symbols; done

clean:
	@for d in $(LIBS); do $(MAKE) -s -C $$d clean; done
	$(MAKE) -s -C tests clean

.PHONY: all test symbols clean
