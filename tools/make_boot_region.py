#!/usr/bin/env python3
"""Wrap a built loader into the image that belongs at flash offset 0 of the VF320.

    make_boot_region.py --header-from DUMP --hcboot hcboot.bin --elf hcboot.out --out REGION
                        [--uncompressed hcboot.uncompress.bin] [--ddrinit PREBOOT]

`hcboot.bin` alone is not flashable: the SoC's boot ROM first reads a 0x3000-byte header
(magic, size, load address, entry, clocks, the DDR3 init program) and that is not part of the
SDK's loader build. This tool takes the header from DUMP, a full flash dump or a boot-region
image of a unit that boots (so the DDR program is one that is known to work on it), writes the
new size, load address and entry into it, appends hcboot.bin and pads with 0xFF to a whole
64 KiB block. The header logic is `load_bootloader_bundle()` of build_hcfota_from_template.py;
this is only a command line for it, plus two checks:

  * the DDR profile of the header, by the same CRC the loader uses for `vf320.loader`;
  * with --uncompressed, that the decompressed loader ends below the address the compressed
    one runs at (the linker does not check this; an overlap does not boot).

With --ddrinit, bytes 0x100..0x2fff (the DDR init program) come from PREBOOT, a 0x3000-byte
image of the OmniBoot pre-boot (clean_dev/bootloader/ddrinit, `make`), instead of from DUMP; the
header fields 0x000..0x0ff are still DUMP's. Such an image identifies itself by the string
"OmniBoot pre-boot DDR3-<MHz>" inside it.

Writes OUT and nothing else. It cannot tell whether the loader works: read docs/FLASHING.md.
"""
import argparse
import hashlib
import json
import struct
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_hcfota_from_template as hcfota  # noqa: E402

BOOT_REGION = 0x80000
DECOMPRESSED_AT = 0x826d0000  # 0x80000000 | the device tree's bootmem offset
MARGIN = 16384  # kept free below the running decompressor
DDR_PROFILES = {0x7d060e1f: "600", 0xac217884: "800", 0xb7349d2c: "1066",
                0x27a9745a: "1200", 0x670db6df: "1333", 0x9ebc1188: "1600"}
PREBOOT_ID = b"OmniBoot pre-boot DDR3-"


def ddr_label(region):
    """the DDR profile of a region: a vendor DDR init by its CRC, the OmniBoot pre-boot by its id"""
    crc = zlib.crc32(region[0x100:0x3000]) & 0xffffffff
    if crc in DDR_PROFILES:
        return "DDR3-%s (vendor DDR init, CRC 0x%08x)" % (DDR_PROFILES[crc], crc)
    i = region.find(PREBOOT_ID, 0x100, 0x3000)
    if i >= 0:
        mhz = region[i + len(PREBOOT_ID):i + len(PREBOOT_ID) + 4].split(b"\0")[0].decode("ascii", "replace")
        return "DDR3-%s (OmniBoot pre-boot, CRC 0x%08x)" % (mhz, crc)
    return "unknown (not one of the SDK profiles, CRC 0x%08x)" % crc


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--header-from", required=True, type=Path,
                        help="flash dump or boot-region image of a unit that boots")
    parser.add_argument("--hcboot", required=True, type=Path, help="output/images/hcboot.bin")
    parser.add_argument("--elf", required=True, type=Path, help="output/images/hcboot.out of the same build")
    parser.add_argument("--uncompressed", type=Path, help="output/images/hcboot.uncompress.bin of the same build")
    parser.add_argument("--ddrinit", type=Path,
                        help="0x3000-byte OmniBoot pre-boot image for 0x100..0x2fff (default: DUMP's)")
    parser.add_argument("--out", required=True, type=Path)
    arguments = parser.parse_args()
    if arguments.out.exists():
        sys.exit(f"{arguments.out} exists; not overwritten")

    raw, elf = arguments.hcboot.read_bytes(), arguments.elf.read_bytes()
    donor = arguments.header_from.read_bytes()
    with tempfile.TemporaryDirectory(prefix="vf320-boot-bundle-") as scratch:
        bundle = Path(scratch)
        (bundle / "hcboot.bin").write_bytes(raw)
        (bundle / "hcboot.out").write_bytes(elf)
        (bundle / "manifest.json").write_text(json.dumps({"artifacts": {
            "hcboot.bin": {"bytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest()},
            "hcboot.out": {"bytes": len(elf), "sha256": hashlib.sha256(elf).hexdigest()}}}))
        try:
            region, facts = hcfota.load_bootloader_bundle(bundle, donor)
        except ValueError as error:
            sys.exit(f"refused: {error}")
    if len(region) > BOOT_REGION:
        sys.exit(f"the loader needs 0x{len(region):x} bytes, more than the 0x{BOOT_REGION:x} boot region")
    region += b"\xff" * (BOOT_REGION - len(region))
    if arguments.ddrinit:
        pre = arguments.ddrinit.read_bytes()
        if len(pre) != 0x3000 or pre[0x10:0x14] != bytes.fromhex("a5a55a5a"):
            sys.exit(f"refused: {arguments.ddrinit} is not a 0x3000-byte header image with the 0x5a5aa5a5 magic")
        if pre.find(PREBOOT_ID, 0x100, 0x3000) < 0:
            sys.exit(f"refused: {arguments.ddrinit} does not carry the OmniBoot pre-boot id")
        region = bytearray(region)
        region[0x100:0x3000] = pre[0x100:0x3000]
        region = bytes(region)
        print(f"DDR init 0x100..0x2fff from {arguments.ddrinit}")

    entry = int(facts["elf_entry"], 16)
    print(f"header from {arguments.header_from}: {ddr_label(region)}")
    print(f"loader {len(raw)} bytes, runs at 0x{entry:08x}, {BOOT_REGION - 0x3000 - len(raw)} bytes of the region free")
    if arguments.uncompressed:
        end = DECOMPRESSED_AT + arguments.uncompressed.stat().st_size
        if end + MARGIN > entry:
            sys.exit(f"refused: the decompressed loader ends at 0x{end:08x}, too close to 0x{entry:08x}")
        print(f"decompressed loader ends at 0x{end:08x}, {entry - end} bytes below 0x{entry:08x}")
    else:
        print("no --uncompressed given: the decompressed size was NOT checked against the load address")
    arguments.out.write_bytes(region)
    print(f"{arguments.out}: {len(region)} bytes, sha256 {hashlib.sha256(region).hexdigest()}")


if __name__ == "__main__":
    main()
