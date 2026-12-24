#!/bin/sh
# Run the host tests.
#
#   tests/run.sh          against the loader source in this repository (source/)
#   tests/run.sh SDK      against the loader source inside an HCRTOS SDK tree, to check a tree
#                         after scripts/install-into-sdk.py
#
# Needs python3, patch and a host C compiler; the USB boot and flash hand-over tests also need the libfdt
# headers, the decompressor address test make, the stick update test POSIX threads, the chime
# tests numpy and Pillow (they are skipped without them). HOST_CFLAGS is passed to the compiler of
# the USB boot, stick update and flash hand-over tests, for example
#   HOST_CFLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' tests/run.sh
#   HOST_CFLAGS='-fsanitize=thread' tests/run.sh    (the stick update test's threads)
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
export PYTHONDONTWRITEBYTECODE=1

if [ $# -ge 1 ]; then
	loader=$(cd "$1" && pwd)/components/applications/apps-bootloader/source
	fdt=$(cd "$1" && pwd)/components/kernel/source/lib/fdt/fdt.c
else
	loader=$here/source
	fdt=$here/tests/libfdt/fdt.c
fi
[ -f "$loader/main.c" ] || { echo "tests/run.sh: no loader source at $loader" >&2; exit 2; }
echo "tests/run.sh: loader source $loader"

run() { python3 -m unittest discover -s "$1" -p "$2" -v; }
VF320_BOOTLOADER_SOURCE=$loader run "$here/tests" 'test_boot_readback.py'
VF320_BOOTLOADER_SOURCE=$loader run "$here/tests" 'test_decompressor_address.py'
VF320_BOOT_SOURCE=$loader/main.c VF320_FDT_SOURCE=$fdt run "$here/tests" 'test_usb_boot.py'
VF320_UPGRADE_SOURCE=$loader/cmd/upgrade.c run "$here/tests" 'test_stick_fota.py'
VF320_BOOT_SOURCE=$loader/main.c VF320_UPGRADE_SOURCE=$loader/cmd/upgrade.c VF320_FDT_SOURCE=$fdt \
	run "$here/tests" 'test_flash_handover.py'
VF320_SHOWLOGO_SOURCE=$loader/cmd/showlogo.c run "$here/tools/tests" 'test_*.py'
if [ "$#" -eq 0 ]; then
	run "$here/tests" 'test_clean10b_fade.py'
fi
