#!/usr/bin/env python3
"""
Build a device-accepted HCFOTA by repacking a GENUINE template OTA (e.g. the
2509161011 stock OTA) with a new firmware uImage.

CORRECT format (verified against SDK hcfota.{h,c}, hcfota_do_upgrade):
  file[0x00:0x40]   = struct hcfota_header        (sizeof = 0x40)
  file[0x40:0x440]  = struct hcfota_payload_header (sizeof = 0x400: crc,
                       entry_number, reserved, 31 x 32-byte entries)
  file[0x440:]      = entry DATA, concatenated in entry order.
  An entry's data lives at file offset  (offset_in_payload + 0x440)
  i.e. hcfota_do_upgrade does: iob_off = oip + sizeof(header) + sizeof(payload_header).

  The bootloader's integrity check (hcfota_check) is a single crc32 over
  header[0:0x40] (with crc=0) continued over  uncompressed_length  payload
  bytes, compared to header.crc @0x00. compress_type must be 0 (IH_COMP_NONE).

Firmware-only by default: only the firmware partition (dev_off 0x7E0000) entry
is upgrade_enable=1; the rest keep their data (for layout/crc) but are disabled.
Optional --eromfs rewrites the logo partition too. Optional --boot adds the proven
VF320 synthetic NORMAL boot entry at flash offset 0x0, padded to a 0x70000 erase span.

Usage:
  build_hcfota_from_template.py <template.bin> <new_fw.uImage> <out.bin> [version] [--all]
    [--no-fw] [--eromfs romfs.img] [--boot bootloader.bin] [--boot-erase 0x70000]
  build_hcfota_from_template.py --main-release ...   (scripts/make_release.sh; see its --help)

--no-fw keeps the firmware entry's template data but leaves it disabled (boot/eromfs-only
package). An enabled entry whose data is longer than its erase span is refused: the updater
writes the whole length and would run into the next partition.
"""
import sys, struct, zlib
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
from datetime import datetime

def crc32(b): return zlib.crc32(b) & 0xffffffff

def f(e, o): return struct.unpack_from("<I", e, o)[0]

HDR      = 0x40       # sizeof(struct hcfota_header)
PH       = 0x400      # sizeof(struct hcfota_payload_header)
DATABASE = HDR + PH   # 0x440 : where entry data begins; data_off = oip + DATABASE
FW_OFF     = 0x7E0000 # firmware partition offset_in_dev
EROMFS_OFF = 0xA6000  # eromfs partition (holds the boot logo.hc)
BOOT_OFF   = 0x000000
DEFAULT_BOOT_ERASE = 0x70000
BOOT_HEADER_SIZE = 0x3000
BOOT_BOUNDARY = 0x96000
ERASE_BLOCK = 0x10000
KSEG0_RAM_START = 0x80000000
KSEG0_RAM_END = 0x88000000  # exclusive: 128 MiB physical DDR through KSEG0
FW_SIZE = 0x800000
FLASH_SIZE = 0x1000000


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def finish_header(out, version):
    """Write the header fields every repack sets, then both CRCs (payload CRC first: the outer one covers it).

    0x05..0x07 = 0: compress_type NONE, keep the version gate, ignore_version_update=0 keeps
    persistentmem (saved wifi networks, language, settings) across a flash; =1 would make the
    loader call hcfota_persistentmem_mark_invalid() and wipe it. 0x0C uncompressed_length is the
    extent of the outer CRC, 0x20 payload_size the same (payload_header + data). The payload CRC
    @0x40 is informational; the bootloader checks the header CRC @0x00, a crc32 over the whole
    image with that field zeroed.
    """
    out[5:8] = b"\0\0\0"
    struct.pack_into("<II", out, 8, version, len(out) - HDR)
    struct.pack_into("<I", out, 0x20, len(out) - HDR)
    struct.pack_into("<I", out, 0x40, 0)
    struct.pack_into("<I", out, 0x40, crc32(out[0x40:]))
    struct.pack_into("<I", out, 0, 0)
    struct.pack_into("<I", out, 0, crc32(out))


def validate_uimage(data):
    if len(data) < 64 or struct.unpack_from(">I", data)[0] != 0x27051956:
        raise ValueError("invalid uImage header")
    header = bytearray(data[:64])
    stored = struct.unpack_from(">I", header, 4)[0]
    struct.pack_into(">I", header, 4, 0)
    if crc32(header) != stored:
        raise ValueError("uImage header CRC mismatch")
    size = struct.unpack_from(">I", data, 12)[0]
    if len(data) != 64 + size:
        raise ValueError("uImage length does not match header")
    if crc32(data[64:]) != struct.unpack_from(">I", data, 24)[0]:
        raise ValueError("uImage data CRC mismatch")
    if len(data) > FW_SIZE:
        raise ValueError("uImage exceeds 8 MiB firmware partition")
    if data[28:31] != bytes((17, 5, 1)):
        raise ValueError("uImage must be U-Boot/MIPS/standalone HCRTOS firmware")
    if struct.unpack_from(">II", data, 16) != (0x80001000, 0x80001000):
        raise ValueError("uImage load/entry must match VF320 firmware at 0x80001000")
    if data[31] not in (0, 3):
        raise ValueError("uImage compression must be none or LZMA")
    if data[31] == 3 and (len(data) < 77 or struct.unpack_from("<I", data, 65)[0] != 0x800000):
        raise ValueError("uImage LZMA dictionary must match the factory 8 MiB profile")
    return {"size": len(data), "sha256": sha256(data),
            "load": struct.unpack_from(">I", data, 16)[0],
            "entry": struct.unpack_from(">I", data, 20)[0],
            "compression": data[31], "header_crc_ok": True, "data_crc_ok": True}


def validate_template(data):
    """Check all reads before trusting a legacy template's entry table.

    Some genuine containers have an unused/stale inner CRC. Their outer CRC
    must still pass; main-release records this and regenerates both CRCs.
    """
    if len(data) < DATABASE or data[5] != 0:
        raise ValueError("template must be an uncompressed HCFOTA container")
    if data[0x10:0x20].rstrip(b"\0") != b"HC16D3100V10":
        raise ValueError("template board is not HC16D3100V10")
    if data[0x30] or data[0x31]:
        raise ValueError("template requests whole-chip erase")
    if f(data, 0x0c) != len(data) - HDR or f(data, 0x20) != len(data) - HDR:
        raise ValueError("template payload extent does not match file size")
    if crc32(b"\0" * 4 + data[4:]) != f(data, 0):
        raise ValueError("template outer CRC mismatch")
    count = f(data, 0x44)
    if not 1 <= count <= 31:
        raise ValueError("template entry count must be 1..31")
    entries = []
    main = []
    for i in range(count):
        entry = bytearray(data[0x60 + i * 32:0x80 + i * 32])
        start, length = f(entry, 4), f(entry, 8)
        if start + length > len(data) - DATABASE:
            raise ValueError("template entry data exceeds payload bounds")
        entries.append(entry)
        if entry[0x10] == 0 and f(entry, 0x14) == FW_OFF:
            # SDK hcfota_do_upgrade's NOR path uses offset_in_dev; dev_index
            # and offset_in_blkdev are ignored (stock sets them to all ones).
            if entry[2] != 0:
                raise ValueError("template main entry is not SPI NOR")
            if f(entry, 12) != FW_SIZE:
                raise ValueError("template main erase span is not the 8 MiB partition")
            main.append(i)
    if len(main) != 1:
        raise ValueError("template must contain exactly one main firmware entry")
    return entries, main[0], crc32(b"\0" * 4 + data[0x44:]) == f(data, 0x40)


def repack_main(template_data, firmware, version):
    entries, main, _ = validate_template(template_data)
    out = bytearray(template_data[:DATABASE])
    for i, entry in enumerate(entries):
        start, length = f(entry, 4), f(entry, 8)
        payload = firmware if i == main else template_data[DATABASE + start:DATABASE + start + length]
        entry[3] = int(i == main)  # Includes REMAP/DDR entries: no other operation.
        struct.pack_into("<II", entry, 4, len(out) - DATABASE, len(payload))
        out[0x60 + i * 32:0x80 + i * 32] = entry
        out += payload
    finish_header(out, version)
    checked, index, inner_ok = validate_template(out)
    if not inner_ok or [i for i, e in enumerate(checked) if e[3]] != [index]:
        raise ValueError("internal OTA validation failed")
    return bytes(out)


def load_bootloader_bundle(directory, golden):
    """Validate a review bundle and build the mask-ROM boot partition image."""
    directory = directory.resolve(strict=True)
    manifest_path = directory / "manifest.json"
    if not manifest_path.is_file() or manifest_path.is_symlink():
        raise ValueError("bootloader directory lacks a regular manifest.json")
    manifest = json.loads(manifest_path.read_text())
    artifacts = manifest.get("artifacts")
    if not isinstance(artifacts, dict):
        raise ValueError("bootloader manifest lacks artifacts")
    checked = {}
    for name, metadata in artifacts.items():
        relative = Path(name)
        if (not isinstance(name, str) or relative.is_absolute() or ".." in relative.parts or
                name != relative.as_posix() or not isinstance(metadata, dict)):
            raise ValueError(f"unsafe bootloader manifest artifact: {name!r}")
        path = directory / relative
        resolved = path.resolve(strict=True)
        if directory not in (resolved, *resolved.parents) or not resolved.is_file() or path.is_symlink():
            raise ValueError(f"bootloader artifact escapes bundle or is not regular: {name}")
        data = path.read_bytes()
        expected_hash = metadata.get("sha256")
        if not isinstance(expected_hash, str) or sha256(data) != expected_hash.lower():
            raise ValueError(f"bootloader artifact SHA-256 mismatch: {name}")
        if "bytes" in metadata and metadata["bytes"] != len(data):
            raise ValueError(f"bootloader artifact size mismatch: {name}")
        checked[name] = data
    if "hcboot.bin" not in checked or "hcboot.out" not in checked:
        raise ValueError("bootloader manifest must hash hcboot.bin and hcboot.out")
    raw = checked["hcboot.bin"]
    elf = checked["hcboot.out"]
    if not raw:
        raise ValueError("bootloader raw hcboot.bin is empty")
    if (len(elf) < 52 or elf[:7] != b"\x7fELF\x01\x01\x01" or
            struct.unpack_from("<HH", elf, 16) != (2, 8)):
        raise ValueError("bootloader ELF must be ELF32 little-endian MIPS executable")
    entry = struct.unpack_from("<I", elf, 24)[0]
    if (entry & 3 or not KSEG0_RAM_START <= entry < KSEG0_RAM_END or
            entry + len(raw) > KSEG0_RAM_END):
        raise ValueError(
            f"bootloader ELF entry/raw extent is outside 128 MiB KSEG0 or unaligned: "
            f"entry=0x{entry:08x}, raw=0x{len(raw):x}"
        )
    declared_entry = artifacts["hcboot.out"].get("entry")
    if declared_entry is not None:
        try:
            declared_entry_value = (int(declared_entry, 0) if isinstance(declared_entry, str)
                                    else int(declared_entry))
        except (TypeError, ValueError):
            raise ValueError(f"bootloader manifest entry is invalid: {declared_entry!r}")
        if declared_entry_value != entry:
            raise ValueError(
                f"bootloader manifest entry 0x{declared_entry_value:08x} "
                f"does not match ELF entry 0x{entry:08x}"
            )
    if len(golden) < BOOT_HEADER_SIZE:
        raise ValueError("golden image lacks the 0x3000-byte mask-ROM header")
    prefix = bytearray(golden[:BOOT_HEADER_SIZE])
    if struct.unpack_from("<I", prefix, 0x10)[0] != 0x5a5aa5a5:
        raise ValueError("golden boot header magic is not 0x5a5aa5a5")
    if struct.unpack_from("<I", prefix, 0x28)[0] != 0xafc03000:
        raise ValueError("golden boot header source is not 0xafc03000")
    runtime_entry = entry | 0xa0000000
    struct.pack_into("<I", prefix, 0x20, len(raw))
    struct.pack_into("<I", prefix, 0x24, runtime_entry)
    struct.pack_into("<I", prefix, 0x2c, runtime_entry)
    used = BOOT_HEADER_SIZE + len(raw)
    erase_span = ((used + ERASE_BLOCK - 1) // ERASE_BLOCK) * ERASE_BLOCK
    if erase_span > BOOT_BOUNDARY:
        raise ValueError(
            f"wrapped bootloader needs 0x{erase_span:x}, beyond boot partition boundary 0x{BOOT_BOUNDARY:x}"
        )
    wrapped = bytes(prefix) + raw + b"\xff" * (erase_span - used)
    original_prefix = golden[:BOOT_HEADER_SIZE]
    for start, end in ((0, 0x20), (0x24 + 4, 0x2c), (0x2c + 4, BOOT_HEADER_SIZE)):
        if wrapped[start:end] != original_prefix[start:end]:
            raise ValueError("internal boot header preservation check failed")
    return wrapped, {
        "path": str(directory),
        "manifest_sha256": sha256(manifest_path.read_bytes()),
        "raw_file": "hcboot.bin",
        "raw_bytes": len(raw),
        "raw_sha256": sha256(raw),
        "elf_file": "hcboot.out",
        "elf_sha256": sha256(elf),
        "elf_entry": f"0x{entry:08x}",
        "runtime_to_entry": f"0x{runtime_entry:08x}",
        "header_source": "true_golden[0:0x3000]",
        "header_from": "0xafc03000",
        "erase_span": erase_span,
        "boot_partition_boundary": BOOT_BOUNDARY,
        "bundle_artifacts": {
            name: {"bytes": len(data), "sha256": sha256(data)}
            for name, data in checked.items()
        },
    }


def repack_main_with_boot(template_data, firmware, bootloader, boot_erase, version):
    """Append one synthetic NORMAL boot entry after a normal main-only repack."""
    base = repack_main(template_data, firmware, version)
    entries, main, _ = validate_template(base)
    if len(entries) >= 31:
        raise ValueError("template entry count must be below 31 to append bootloader")
    payloads = []
    for entry in entries:
        start, length = f(entry, 4), f(entry, 8)
        payloads.append(base[DATABASE + start:DATABASE + start + length])
    for index, entry in enumerate(entries):
        entry[3] = int(index == main)
    boot_entry = bytearray(struct.pack(
        "<4B3I4B3I", len(entries), 0xff, 0, 1,
        0, len(bootloader), boot_erase, 0, 0, 0, 0,
        BOOT_OFF, 0xffffffff, 0,
    ))
    entries.append(boot_entry)
    payloads.append(bootloader)
    out = bytearray(base[:DATABASE])
    struct.pack_into("<I", out, 0x44, len(entries))
    cursor = 0
    for index, (entry, payload) in enumerate(zip(entries, payloads)):
        struct.pack_into("<II", entry, 4, cursor, len(payload))
        out[0x60 + index * 32:0x80 + index * 32] = entry
        cursor += len(payload)
    for payload in payloads:
        out += payload
    finish_header(out, version)
    checked, checked_main, inner_ok = validate_template(out)
    enabled = [index for index, entry in enumerate(checked) if entry[3]]
    last = checked[-1]
    if (not inner_ok or checked_main != main or enabled != [main, len(checked) - 1] or
            last[0x10] != 0 or f(last, 0x0c) != boot_erase or
            f(last, 0x14) != BOOT_OFF or f(last, 0x08) != len(bootloader)):
        raise ValueError("internal combined OTA validation failed")
    return bytes(out)


def git_provenance(path):
    def git(*args):
        result = subprocess.run(["git", "--no-optional-locks", "-C", str(path), *args],
                                capture_output=True, text=True)
        return result.stdout.strip() if result.returncode == 0 else None
    return {"path": str(path), "head": git("rev-parse", "HEAD"),
            "status": git("status", "--porcelain=v1")}


def main_release(argv):
    parser = argparse.ArgumentParser(description="Build/package a VF320 main candidate; no device writes.")
    parser.add_argument("--golden", required=True, type=Path)
    parser.add_argument("--golden-sha256", required=True)
    parser.add_argument("--template", required=True, type=Path)
    parser.add_argument("--version", required=True, type=int)
    parser.add_argument("--out", required=True, type=Path, help="new directory; never overwritten")
    parser.add_argument("--skip-build", action="store_true")
    parser.add_argument("--firmware", type=Path, help="required with --skip-build")
    parser.add_argument("--sdk", type=Path, default=Path(__file__).resolve().parents[1] / "SDK-rtos")
    parser.add_argument("--build-dir", type=Path, help="configured SDK output dir, relative to SDK; required to build")
    parser.add_argument("--jobs", type=int, default=min(os.cpu_count() or 1, 8),
                        help="jobs within packages; package installation stays serial")
    parser.add_argument("--bootloader-dir", type=Path,
                        help="validated bootloader review bundle; also emit opt-in combined artifacts")
    args = parser.parse_args(argv)
    if args.out.exists():
        raise ValueError("release output directory already exists")
    if not 0 < args.version <= 0xffffffff:
        raise ValueError("version must fit unsigned 32 bits")
    golden = args.golden.read_bytes()
    if len(golden) != FLASH_SIZE:
        raise ValueError("golden must be exactly 16 MiB")
    if sha256(golden) != args.golden_sha256.lower():
        raise ValueError("golden SHA-256 does not match explicit reference")
    tmpl = args.template.read_bytes()
    _, _, template_inner_ok = validate_template(tmpl)
    if args.version <= f(tmpl, 8):
        raise ValueError("release version must be newer than template version")
    build = None
    if args.skip_build:
        if args.firmware is None:
            raise ValueError("--skip-build requires --firmware")
    else:
        if args.firmware is not None or args.build_dir is None or args.jobs < 1:
            raise ValueError("build requires --build-dir and positive --jobs; --firmware is for --skip-build")
        sdk = args.sdk.resolve()
        directory = (sdk / args.build_dir).resolve()
        config_path = directory / ".config"
        config = config_path.read_bytes()
        if b"BR2_PACKAGE_APPS_PROJECTOR=y\n" not in config or b"BR2_PACKAGE_APPS_BOOTLOADER=y\n" in config:
            raise ValueError("build config must select projector, not bootloader")
        images = directory / "images"
        (images / "fs-partition1-root").mkdir(parents=True, exist_ok=True)
        env = os.environ.copy()
        env["PATH"] = "/opt/mips32-mti-elf/2019.09-03-2/bin:" + env["PATH"]
        env["CMAKE_POLICY_VERSION_MINIMUM"] = "3.5"
        command = ["make", "-j1", "BR2_JLEVEL=" + str(args.jobs),
                   "O=" + os.path.relpath(directory, sdk),
                   "IMAGES_DIR=" + str(images), "DATA_DIR=" + str(images / "user_data")]
        # The vendor `world` target also assembles full-flash/bootloader images.
        # App dependencies and its install target suffice for main-only releases.
        for targets in (["syncconfig"], ["apps-projector-rebuild"]):
            subprocess.run(command + targets, cwd=sdk, env=env, check=True)
        elf = (images / "projector.out").read_bytes()
        if (len(elf) < 52 or elf[:7] != b"\x7fELF\x01\x01\x01" or
                struct.unpack_from("<HH", elf, 16) != (2, 8) or
                struct.unpack_from("<I", elf, 24)[0] != 0x80001000):
            raise ValueError("projector ELF must be MIPS little-endian executable at 0x80001000")
        args.firmware = images / "projector.uImage"
        subprocess.run([sys.executable, str(Path(__file__).with_name("rebuild_uimage.py")),
                        str(images / "projector.bin"), str(args.firmware),
                        "--dict-size", "0x800000"], check=True)
        build = {"sdk": git_provenance(sdk), "config": str(config_path),
                 "config_before_sha256": sha256(config), "config_sha256": sha256(config_path.read_bytes()),
                 "command": command, "jobs": args.jobs}
    firmware = args.firmware.read_bytes()
    uimage_info = validate_uimage(firmware)
    ota = repack_main(tmpl, firmware, args.version)
    programmer = golden[:FW_OFF] + firmware + b"\xff" * (FW_SIZE - len(firmware)) + golden[FW_OFF + FW_SIZE:]
    if len(programmer) != FLASH_SIZE or programmer[:FW_OFF] != golden[:FW_OFF] or programmer[FW_OFF + FW_SIZE:] != golden[FW_OFF + FW_SIZE:]:
        raise ValueError("internal preservation check failed")
    artifacts = {"projector.uImage": firmware, "HCFOTA-main-only.bin": ota,
                 "programmer-main-only.bin": programmer}
    bootloader_info = None
    preserved_ranges = [[0, FW_OFF], [FW_OFF + FW_SIZE, FLASH_SIZE]]
    ota_enabled_offsets = [FW_OFF]
    if args.bootloader_dir is not None:
        bootloader, bootloader_info = load_bootloader_bundle(args.bootloader_dir, golden)
        boot_erase = bootloader_info["erase_span"]
        combined_ota = repack_main_with_boot(tmpl, firmware, bootloader, boot_erase, args.version)
        combined_programmer = bytearray(programmer)
        combined_programmer[:boot_erase] = bootloader
        preserved_ranges = [[boot_erase, FW_OFF], [FW_OFF + FW_SIZE, FLASH_SIZE]]
        if (bytes(combined_programmer[boot_erase:FW_OFF]) != golden[boot_erase:FW_OFF] or
                bytes(combined_programmer[FW_OFF + FW_SIZE:]) != golden[FW_OFF + FW_SIZE:]):
            raise ValueError("internal combined programmer preservation check failed")
        artifacts.update({"HCFOTA.bin": combined_ota,
                          "bootloader.bin": bootloader,
                          "programmer-combined.bin": bytes(combined_programmer)})
        ota_enabled_offsets = [FW_OFF, BOOT_OFF]
    if build is not None:
        artifacts["app.config"] = config_path.read_bytes()
    manifest = {"schema": 1, "device_validated": False, "version": args.version,
                "golden": {"path": str(args.golden.resolve()), "sha256": sha256(golden)},
                "template": {"path": str(args.template.resolve()), "sha256": sha256(tmpl),
                             "outer_crc_ok": True, "payload_crc_ok": template_inner_ok},
                "firmware": {"path": str(args.firmware.resolve()), **uimage_info},
                "build": build, "firmware_partition": {"offset": FW_OFF, "size": FW_SIZE},
                "bootloader": bootloader_info,
                "preserved_ranges": preserved_ranges,
                "preserved_ranges_match": True, "preservation_scope": "programmer_image",
                "ota_enabled_offsets": ota_enabled_offsets, "ota_version_metadata_update": True,
                "ota_status_metadata_update": True,
                "ota_persistentmem_invalidation": False,
                "ota_ignore_version_check": False,
                "artifacts": {name: {"size": len(data), "sha256": sha256(data)} for name, data in artifacts.items()}}
    args.out.mkdir(parents=True, exist_ok=False)
    for name, data in artifacts.items():
        (args.out / name).write_bytes(data)
    (args.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Release candidate: {args.out.resolve()}")
    print(f"Preserved golden ranges: {preserved_ranges}. Device validation pending.")

def pop_opt(args, name, default=None):
    if name not in args:
        return default
    i = args.index(name)
    if i + 1 >= len(args):
        raise SystemExit(f"{name} requires a value")
    val = args[i + 1]
    del args[i:i + 2]
    return val

def main():
    tmpl = bytearray(open(sys.argv[1], "rb").read())
    new_fw = open(sys.argv[2], "rb").read()
    out_path = sys.argv[3]
    rest = sys.argv[4:]
    keep_all = "--all" in rest
    # --no-fw: keep the firmware entry's template data for layout/CRC but leave
    # it DISABLED (device firmware untouched) — boot/eromfs-only OTA.
    no_fw = "--no-fw" in rest
    if no_fw:
        rest = [a for a in rest if a != "--no-fw"]
    # optional: --eromfs <romfs.img> -> also (re)write the eromfs partition (stamped logo)
    eromfs_data = None
    eromfs_path = pop_opt(rest, "--eromfs")
    if eromfs_path:
        eromfs_data = open(eromfs_path, "rb").read()
    boot_data = None
    boot_path = pop_opt(rest, "--boot")
    boot_erase = int(pop_opt(rest, "--boot-erase", hex(DEFAULT_BOOT_ERASE)), 0)
    if boot_path:
        # The per-unit "individual" partition starts at 0x96000: an erase span that reaches it
        # destroys data no package can restore.
        if not 0 < boot_erase <= BOOT_BOUNDARY or boot_erase % ERASE_BLOCK:
            raise SystemExit(f"--boot-erase 0x{boot_erase:x} must be a multiple of 0x{ERASE_BLOCK:x} "
                             f"that ends inside the boot partition (below 0x{BOOT_BOUNDARY:x})")
        raw_boot = open(boot_path, "rb").read()
        if len(raw_boot) > boot_erase:
            raise SystemExit(f"boot image {boot_path} is {len(raw_boot)} bytes, larger than --boot-erase 0x{boot_erase:x}")
        boot_data = raw_boot + b"\xff" * (boot_erase - len(raw_boot))
    ver_args = [a for a in rest if a != "--all"]
    # default version: YYMMDDHHMM (monotonic, same scheme as device 2506161647)
    version = int(ver_args[0]) if ver_args else int(datetime.now().strftime("%y%m%d%H%M"))

    n = struct.unpack_from("<I", tmpl, 0x44)[0]
    ents = [bytearray(tmpl[0x60 + i*0x20: 0x60 + i*0x20 + 0x20]) for i in range(n)]

    # 1) extract each entry's ORIGINAL data at the correct offset (oip + 0x440)
    data = []
    for e in ents:
        oip, ln = f(e, 0x04), f(e, 0x08)
        data.append(bytes(tmpl[oip + DATABASE: oip + DATABASE + ln]))

    # 2) swap the firmware entry; enable it, disable other writable partitions
    enabled = []
    boot_done = False
    for i, e in enumerate(ents):
        off_in_dev = f(e, 0x14)
        etype = e[0x10]
        if etype == 0 and off_in_dev == FW_OFF:
            if no_fw:
                e[3] = 0                    # firmware untouched on device
            else:
                data[i] = new_fw
                e[3] = 1
                enabled.append(hex(off_in_dev))
        elif etype == 0 and off_in_dev == EROMFS_OFF and eromfs_data is not None:
            data[i] = eromfs_data           # stamped-logo eromfs
            e[3] = 1
            enabled.append(hex(off_in_dev))
        elif etype == 0 and boot_data is not None and not boot_done:
            data[i] = boot_data             # synthetic NORMAL boot entry
            e[3] = 1
            struct.pack_into("<I", e, 0x0C, boot_erase)
            struct.pack_into("<I", e, 0x14, BOOT_OFF)
            boot_done = True
            enabled.append(hex(BOOT_OFF))
        elif etype == 0 and not keep_all:
            e[3] = 0
        elif e[3] == 1:
            enabled.append(hex(off_in_dev))
    if boot_data is not None and not boot_done:
        raise SystemExit("no NORMAL entry available for synthetic boot write")
    # The updater writes `length` bytes at offset_in_dev and erases only erase_length: a firmware
    # over 8 MiB would continue into persistentmem, an oversized eromfs into the firmware.
    for i, e in enumerate(ents):
        if e[3] and e[0x10] == 0 and len(data[i]) > f(e, 0x0C):
            raise SystemExit(f"entry {i} at 0x{f(e, 0x14):x}: {len(data[i])} bytes of data do not fit "
                             f"its erase span 0x{f(e, 0x0C):x}")

    # 3) reassemble: header+payload_header, then concatenated data; oip from 0
    out = bytearray(tmpl[0:DATABASE])
    cursor = 0
    for i, e in enumerate(ents):
        struct.pack_into("<I", e, 0x04, cursor)         # offset_in_payload
        struct.pack_into("<I", e, 0x08, len(data[i]))   # length
        out += data[i]
        cursor += len(data[i])

    # 4) write entry table back into the payload_header
    for i, e in enumerate(ents):
        out[0x60 + i*0x20: 0x60 + i*0x20 + 0x20] = e

    # 5) header fields and both CRCs
    finish_header(out, version)

    open(out_path, "wb").write(out)
    print(f"wrote {out_path} size={len(out)} (0x{len(out):x}) version={version}")
    print(f"  firmware={len(new_fw)} B  enabled writes: {enabled}")

if __name__ == "__main__":
    if sys.argv[1:2] == ["--main-release"]:
        try:
            main_release(sys.argv[2:])
        except (ValueError, OSError, subprocess.CalledProcessError) as exc:
            raise SystemExit(str(exc))
    else:
        main()
