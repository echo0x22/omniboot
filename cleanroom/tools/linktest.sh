#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Link test: re-link the bootloader in a SCRATCH copy of the SDK with some
# vendor archives replaced by the clean-room ones.  Never touches SDK-rtos.
#
#   tools/linktest.sh SCRATCH OUTNAME "lnx usbdrv usbdrv_msc avsync mipidrv"
#
# SCRATCH must contain avp/ = reflink copy of the SDK tree in which
# "make O=$O apps-bootloader-rebuild" has been run once (it produces
# $O/build/apps-bootloader/built-in.o).  O selects the SDK output
# directory (default output-bl; the VF320 OmniBoot configuration with
# S/PDIF out is configs/vf320_omniboot_bl_defconfig).  The link command is
# the one the SDK uses (build/Makefile.link + the apps-bootloader Makefile,
# taken from a V=1 build log); the clean-room archives shadow the vendor
# ones through an extra -L directory searched first.
# Prints the image extent; the decompressed loader must end below
# 0x82800000 (start of the self-extractor).
set -eu
[ "$#" -eq 3 ] || { echo "usage: $0 SCRATCH NAME 'all-open | LIB ...'" >&2; exit 2; }
S=$(cd "$1" && pwd); OUT=$2; SUBST=$3
case "$OUT" in ''|.*|*[!a-zA-Z0-9_-]*) echo "Invalid build name" >&2; exit 2;; esac
if [ "$SUBST" = all-open ]; then
    open=1
    SUBST='lnx usbdrv usbdrv_msc avsync mipidrv auddsp auddrv viddrv viddrv_h264dec'
else
    open=0
fi
O=${O:-output-bl}
CR=$(cd "$(dirname "$0")/.." && pwd)
AVP=${SDK:-$S/avp}
AVP=$(cd "$AVP" && pwd)
T=${CROSS:-/opt/mips32-mti-elf/2019.09-03-2/bin/mips-mti-elf-}
mkdir -p "$S/linktest"
L=$(mktemp -d "$S/linktest/lib-$OUT.XXXXXX")
trap 'rm -rf "$L"' EXIT
for l in $SUBST; do
	case "$l" in
        lnx|usbdrv|usbdrv_msc|avsync|mipidrv|auddsp|auddrv|viddrv|viddrv_h264dec) d=lib$l ;;
        *) echo "Unknown archive: $l" >&2; exit 2 ;;
    esac
	cp "$CR/$d/build/lib$l.a" "$L/"
	# libauddsp lives in the aplugin directory: shadow it there too
	if [ "$l" = auddsp ]; then
		mkdir -p "$L/aplugin"
		cp "$CR/$d/build/lib$l.a" "$L/aplugin/"
	fi
done
if [ "$open" = 1 ]; then
    # These two libraries contribute no members to the VF320 loader.
    "${T}ar" crs "$L/libglist.a"
    "${T}ar" crs "$L/libswxf.a"
fi
libgcc=$("${T}gcc" -EL -mips2 -msoft-float -print-libgcc-file-name)
cd "$AVP/$O/build/apps-bootloader"
${T}ld -g -EL -Os --static -L"$L" -L"$AVP/$O/staging/usr/lib" \
	-L"$AVP/components/prebuilts/boot/sysroot/usr/lib" \
	-L"$(dirname "$libgcc")" \
	--wrap memset --wrap memcpy --wrap memmove --wrap strcpy --wrap strcat \
	--wrap strncat --wrap strncpy --wrap __errno --wrap rename -n \
	-defsym __mips32r2__=1 \
	-T "$AVP/components/applications/apps-bootloader/source/entry.ld" \
	-T "$AVP/components/ld/hc16xx/peripherals.ld" \
	-T "$AVP/components/ld/ldscript.ld" --gc-sections \
	-L"$L/aplugin" -L"$AVP/components/prebuilts/boot/sysroot/usr/lib/aplugin" \
	-o "$S/linktest/$OUT.out" -Map "$S/linktest/$OUT.map" \
	--start-group built-in.o -lm -lc -lgcc -lglist -lkernel -llnx -lpthread \
	-lhcfota -lz -lavsync -lviddrv -lswxf -lmipidrv -lusb --whole-archive \
	-lauddrv -lauddsp -lviddrv_h264dec -lusbdrv -lusbdrv_msc \
	--no-whole-archive --end-group
"${T}readelf" -lW "$S/linktest/$OUT.out" > "$L/segments"
python3 - "$OUT" "$L/segments" <<'PYSEG'
import sys
with open(sys.argv[2]) as f:
    loads = [line.split() for line in f if line.lstrip().startswith("LOAD ")]
start = min(int(row[2], 16) for row in loads)
end = max(int(row[2], 16) + int(row[4], 16) for row in loads)
bss = max(int(row[2], 16) + int(row[5], 16) for row in loads)
print(f"{sys.argv[1]}: start {start:#010x} image end {end:#010x} "
      f"({end-start} bytes, {0x82800000-end} bytes below 0x82800000) bss end {bss:#010x}")
if end > 0x82800000:
    raise SystemExit("loader overlaps decompressor")
PYSEG
