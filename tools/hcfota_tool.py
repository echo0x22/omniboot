#!/usr/bin/env python3
"""
hcfota_tool.py — parse / verify / re-checksum HCFOTA containers.

Format reversed from genuine OTAs and CONFIRMED against the vendor SDK source
(components/hcfota/source/hcfota.{h,c}). All little-endian.

struct hcfota_header (0x00..0x3F):
  0x00 u32 crc                  = crc32(WHOLE FILE with bytes[0x00:0x04]=0)
  0x04 u8  reserved1
  0x05 u8  compress_type
  0x06 u8  ignore_version_check   (1 => skip "version must increase" gate)
  0x07 u8  ignore_version_update
  0x08 u32 version                (e.g. 2509161011)
  0x0C u32 uncompressed_length
  0x10 u8  board[16]              ("HC16D3100V10") — printed only, NOT enforced
  0x20 u32 payload_size
  0x24 .. 0x3F reserved
struct hcfota_payload_header (starts 0x40):
  0x40 u32 crc                  = crc32(file[0x40:] with bytes[0x40:0x44]=0)
  0x44 u32 entry_number
  0x48 .. 0x5F reserved
  0x60 union hcfota_entry entry[31]   (32 bytes each)
union hcfota_entry.upgrade (32 bytes):
  +0x00 u8 index, +0x01 u8 dev_index, +0x02 u8 dev_type, +0x03 u8 upgrade_enable
  +0x04 u32 offset_in_payload, +0x08 u32 length, +0x0C u32 erase_length
  +0x10 u8 entry_type (0=IH_ENTTRY_NORMAL), +0x11 u8[3] resv
  +0x14 u32 offset_in_dev (target flash offset), +0x18 u32 offset_in_blkdev, +0x1C u8[4] resv

On-device checks (hcfota.c): header crc, payload crc, and
  version <= device_version && !ignore_version_check  => HCFOTA_ERR_VERSION.
NO board/product comparison is done -> a structurally-valid file is burned wherever
its entries point, regardless of product name. Wrong flash layout => BRICK.
"""
import sys, struct, zlib, glob, os

VF320 = {"flash": 0x1000000, "version": 2506161647, "board": "HC16D3100V10",
         "firmware": (0x7E0000, 0x800000)}  # 16 MiB device map
# VF320 16 MiB partition bases -> size. An OTA is compatible only if every
# enabled NORMAL entry writes to one of these (offset==base, erase<=size).
VF320_PARTS = {0x000000: 0x096000, 0x096000: 0x010000, 0x0A6000: 0x73A000,
               0x7E0000: 0x800000, 0xFE0000: 0x020000}

def crc32(b): return zlib.crc32(b) & 0xffffffff

def parse(d):
    # a short or foreign file must not end in a struct.error half way through a table
    if len(d) < 0x60:
        raise ValueError("not an HCFOTA container: shorter than its headers")
    if not 0 <= struct.unpack_from('<I', d, 0x44)[0] <= 31 or len(d) < 0x60 + struct.unpack_from('<I', d, 0x44)[0]*0x20:
        raise ValueError("not an HCFOTA container: entry count outside 0..31")
    h = dict(
        crc=struct.unpack_from('<I', d, 0)[0],
        compress_type=d[5], ignore_version_check=d[6], ignore_version_update=d[7],
        version=struct.unpack_from('<I', d, 8)[0],
        uncompressed_length=struct.unpack_from('<I', d, 0x0C)[0],
        board=d[0x10:0x20].split(b'\x00')[0].decode('latin1', 'replace'),
        payload_size=struct.unpack_from('<I', d, 0x20)[0],
        pcrc=struct.unpack_from('<I', d, 0x40)[0],
        entry_number=struct.unpack_from('<I', d, 0x44)[0],
        size=len(d), entries=[])
    for i in range(h['entry_number']):
        o = 0x60 + i*0x20
        e = struct.unpack_from('<8I', d, o)
        b = d[o:o+0x20]
        h['entries'].append(dict(
            index=b[0], dev_index=b[1], dev_type=b[2], upgrade_enable=b[3],
            offset_in_payload=e[1], length=e[2], erase_length=e[3],
            entry_type=b[0x10], offset_in_dev=e[5]))
    return h

def verify(d):
    z0 = bytearray(d); z0[0:4] = b'\x00'*4
    z4 = bytearray(d); z4[0x40:0x44] = b'\x00'*4
    h = parse(d)
    return crc32(bytes(z0)) == h['crc'], crc32(bytes(z4)[0x40:]) == h['pcrc']

def fix_crc(d):
    """Recompute both CRC fields in-place; return fixed bytes (use after editing payload)."""
    d = bytearray(d)
    d[0x40:0x44] = b'\x00'*4
    struct.pack_into('<I', d, 0x40, crc32(bytes(d)[0x40:]))
    d[0:4] = b'\x00'*4
    struct.pack_into('<I', d, 0, crc32(bytes(d)))
    return bytes(d)

def flash_span(h):
    s = 0
    for e in h['entries']:
        if e['entry_type'] == 0 and e['upgrade_enable'] and e['offset_in_dev'] != 0xffffffff:
            s = max(s, e['offset_in_dev'] + e['erase_length'])
    return s

def verdict(h):
    if h['board'] != VF320['board']:
        return f"BRICK (wrong product {h['board']})"
    written = []
    for e in h['entries']:
        if e['entry_type'] != 0 or not e['upgrade_enable'] or e['offset_in_dev'] == 0xffffffff:
            continue
        off, sz = e['offset_in_dev'], e['erase_length']
        if off not in VF320_PARTS or sz > VF320_PARTS[off]:
            return f"BRICK (entry @0x{off:x}/0x{sz:x} not a VF320 16MiB partition)"
        written.append(off)
    if not written:
        return "no flash writes (info/no-op)"
    parts = {0: 'boot', 0x96000: 'individual', 0xA6000: 'eromfs', 0x7E0000: 'firmware', 0xFE0000: 'persist'}
    names = ",".join(parts.get(o, hex(o)) for o in sorted(written))
    gate = "passes" if (h['version'] > VF320['version'] or h['ignore_version_check']) else "REJECTED-by-version-gate"
    return f"VF320-OK 16MiB writes:[{names}]; version-gate:{gate}"

def info(path):
    d = open(path, 'rb').read()
    try:
        h = parse(d); v0, v4 = verify(d)
    except ValueError as exc:
        print(f"\n=== {os.path.basename(path)} ===\n  {exc}")
        return False
    print(f"\n=== {os.path.basename(path)} ===")
    print(f"  size=0x{h['size']:x}  board={h['board']}  version={h['version']}  compress={h['compress_type']}")
    print(f"  ignore_version_check={h['ignore_version_check']} ignore_version_update={h['ignore_version_update']}")
    print(f"  header crc {'OK' if v0 else 'BAD'} / payload crc {'OK' if v4 else 'BAD'}")
    print(f"  flash_span=0x{flash_span(h):x}   VERDICT: {verdict(h)}")
    print(f"  {'idx':>3} {'en':>2} {'etype':>5} {'pay_off':>10} {'length':>10} {'erase':>10} {'flash_off':>10}")
    for e in h['entries']:
        fo = 'NONE' if e['offset_in_dev'] == 0xffffffff else f"0x{e['offset_in_dev']:08x}"
        print(f"  {e['index']:>3} {e['upgrade_enable']:>2} {e['entry_type']:>5} "
              f"0x{e['offset_in_payload']:08x} 0x{e['length']:08x} 0x{e['erase_length']:08x} {fo:>10}")
    return v0 and v4

def table(paths):
    print(f"{'file':54s} {'board':14s} {'version':>11} {'flash':>9} {'hdr':>4} {'pay':>4}  verdict")
    for p in sorted(paths):
        d = open(p, 'rb').read()
        try:
            h = parse(d); v0, v4 = verify(d)
        except ValueError as exc:
            print(f"{os.path.basename(p):54s} {exc}")
            continue
        print(f"{os.path.basename(p):54s} {h['board']:14s} {h['version']:>11} "
              f"0x{flash_span(h):>7x} {'OK' if v0 else 'BAD':>4} {'OK' if v4 else 'BAD':>4}  {verdict(h)}")

if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd not in ("info", "table", "verify", "fixcrc") or len(sys.argv) != (4 if cmd == "fixcrc" else 3):
        print("usage: hcfota_tool.py {info|table|verify} <file|glob>   (verify: status 1 if any file is bad)\n"
              "       hcfota_tool.py fixcrc <in> <out>")
        raise SystemExit(1)
    if cmd == "fixcrc":
        open(sys.argv[3], 'wb').write(fix_crc(open(sys.argv[2], 'rb').read()))
        print("wrote", sys.argv[3])
        raise SystemExit(0)
    paths = sorted(glob.glob(sys.argv[2]))
    if not paths:
        # an empty match must fail: printing nothing with exit 0 lets "verify && flash" flash unverified
        raise SystemExit(f"hcfota_tool: no file matches {sys.argv[2]}")
    if cmd == "info":
        for p in paths: info(p)
    elif cmd == "table":
        table(paths)
    elif cmd == "verify":
        bad = 0
        for p in paths:
            try:
                v0, v4 = verify(open(p, 'rb').read())
            except ValueError as exc:
                print(f"BAD {os.path.basename(p)} ({exc})"); bad += 1
                continue
            print(f"{'OK ' if v0 and v4 else 'BAD'} {os.path.basename(p)} (hdr={v0} pay={v4})")
            bad += not (v0 and v4)
        raise SystemExit(1 if bad else 0)
