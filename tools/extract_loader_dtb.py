#!/usr/bin/env python3
"""Pull the device tree out of a VF320 flash dump (or of a boot-region image).

    extract_loader_dtb.py DUMP OUT.dtb [--dts OUT.dts]

The loader on the SPI flash is a small decompressor followed by an LZMA stream; the
decompressed loader carries its flattened device tree. This tool finds the first LZMA
("alone" format) stream in the first 0x80000 bytes that expands to a plausible loader,
finds the device tree in it and writes it out. With --dts it also runs `dtc` to decompile it.
Only reads DUMP.

Why you need it: the board's device tree is not part of this repository (docs/BUILD.md).
"""
import argparse
import lzma
import re
import struct
import subprocess
import sys
from pathlib import Path

BOOT_REGION = 0x80000
FDT_MAGIC = b"\xd0\x0d\xfe\xed"


def loader_image(boot):
    for found in re.finditer(b"\x5d\x00\x00", boot):
        try:
            data = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(
                boot[found.start():], max_length=8 * 1024 * 1024)
        except lzma.LZMAError:
            continue
        if len(data) > 0x40000:
            return found.start(), data
    return None, None


def device_trees(image):
    position = image.find(FDT_MAGIC)
    while position >= 0:
        total, = struct.unpack_from(">I", image, position + 4)
        version, = struct.unpack_from(">I", image, position + 20)
        if 0x100 <= total <= 0x10000 and version == 17 and position + total <= len(image):
            yield position, image[position:position + total]
        position = image.find(FDT_MAGIC, position + 4)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("dump", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--dts", type=Path, help="also decompile with dtc")
    arguments = parser.parse_args()

    boot = arguments.dump.read_bytes()[:BOOT_REGION]
    offset, image = loader_image(boot)
    if image is None:
        sys.exit("no LZMA-compressed loader in the first 0x80000 bytes")
    trees = list(device_trees(image))
    if len(trees) != 1:
        sys.exit(f"expected one device tree in the loader, found {len(trees)}")
    position, tree = trees[0]
    arguments.out.write_bytes(tree)
    print(f"loader: LZMA stream at 0x{offset:x}, {len(image)} bytes decompressed")
    print(f"device tree: {len(tree)} bytes at 0x{position:x} of the loader -> {arguments.out}")
    if arguments.dts:
        subprocess.run(["dtc", "-I", "dtb", "-O", "dts", "-o", str(arguments.dts), str(arguments.out)],
                       check=True, stderr=subprocess.DEVNULL)
        print(f"decompiled -> {arguments.dts}")


if __name__ == "__main__":
    main()
