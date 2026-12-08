boot_compressed-y := head.o decompress.o piggy.o string.o

obj-y += boot_compressed.o
ifeq ($(CONFIG_BOOT_SELFCOMPRESSED_LZMA),y)
obj-y += lzma/
else ifeq ($(CONFIG_BOOT_SELFCOMPRESSED_LZO1X),y)
obj-y += lzo1x/
else ifeq ($(CONFIG_BOOT_SELFCOMPRESSED_GZIP),y)
obj-y += gzip/
endif

$(obj)/piggy.o: $(obj)/dummy.o $(target-y).bin.z
	$(Q)$(OBJCOPY) --remove-section=.reginfo --add-section=.image=$(target-y).bin.z --set-section-flags=.image=contents,alloc,load,readonly,data $< $@

BOOT_HEAP_SIZE := 0x400000

cflags-y += -DBOOT_HEAP_SIZE=$(BOOT_HEAP_SIZE) -D"VMLINUX_LOAD_ADDRESS_ULL=$(VMLINUX_LOAD_ADDRESS)ull" -DKERNEL_ENTRY=$(VMLINUX_ENTRY_ADDRESS)
cflags-y += -Wno-sign-compare

VMLINUX_ENTRY_ADDRESS := $(shell readelf -h $(target-y).out | grep Entry | awk '{print $$NF}')
VMLINUX_LOAD_ADDRESS := $(shell nm -n $(target-y).out | awk '/T _start/ {print "0x"$$1}')
# VF320: a fixed address, not ./calc_vmlinuz_load_addr (see the check below)
VMLINUZ_LOAD_ADDRESS := 0x82800000

__build: $(target-y).z.out

# VF320: every OmniBoot boot region loads this decompressor at 0x82800000 and enters it there
# (the factory loader, a bigger build, used 0x82810000). The decompressor writes the loader's
# text + data, $(target-y).bin, from VMLINUX_LOAD_ADDRESS upwards, so that image must end at or
# below 0x82800000 (.bss does not count: the loader's boot.S clears it after the hand-over).
# The vendor's calc_vmlinuz_load_addr linked the decompressor at the 64 KiB boundary after the
# image instead: a loader that grew past 0x82800000 moved it up, one that shrank below
# 0x827f0000 moved it down, and the build said nothing; only the release packaging, which keeps
# the boot header of the previous region (load address and entry 0xa2800000), checked it. So it
# is linked at the fixed address, and the link is refused for an image that would end above it
# (one that ends exactly at it fits; the packaging keeps a further 16 KiB free). An nm built for
# 64-bit MIPS prints this 32-bit ELF's addresses sign-extended (0xffffffff826d0000): only the
# low 32 bits count, cut off as text before any shell arithmetic. Checked in the recipe, not
# with $(error): "make clean" reads this file without a built loader.
$(target-y).z.out: $(obj)/built-in.o
	$(Q)load='$(VMLINUX_LOAD_ADDRESS)'; \
	case $$load in 0xffffffff????????) load=0x$${load#0xffffffff};; esac; \
	if [ -z "$$load" ]; then \
		echo 'VF320: no _start in $(target-y).out: cannot check the decompressor address' >&2; \
		exit 1; \
	fi; \
	size=$$(wc -c < $(target-y).bin) && start=$$(( $$load )) && end=$$(( start + size )) && \
	if [ $$start -lt $$(( 0x80000000 )) ] || [ $$start -ge $$(( $(VMLINUZ_LOAD_ADDRESS) )) ]; then \
		printf 'VF320: %s starts at 0x%x, not between 0x80000000 and the decompressor at %s\n' \
			"$(target-y).bin" "$$start" "$(VMLINUZ_LOAD_ADDRESS)" >&2; \
		exit 1; \
	elif [ $$end -gt $$(( $(VMLINUZ_LOAD_ADDRESS) )) ]; then \
		printf 'VF320: %s is %d bytes from 0x%x, ends at 0x%x: above the decompressor at %s\n' \
			"$(target-y).bin" "$$size" "$$start" "$$end" "$(VMLINUZ_LOAD_ADDRESS)" >&2; \
		exit 1; \
	fi
	$(Q)$(LD) -EL -Ttext $(VMLINUZ_LOAD_ADDRESS) -T $(srctree)/boot-compressed/ld.script -o $@ -Map $@.map $^
