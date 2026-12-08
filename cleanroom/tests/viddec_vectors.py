# SPDX-License-Identifier: GPL-2.0-only
"""Translate the neutral boot-clip fixture into arrays for the standalone C test."""
import base64
import hashlib
import json
from pathlib import Path
import struct
import sys
import zlib


def byte_array(name, data):
    rows = [", ".join(f"0x{v:02x}" for v in data[i:i + 16]) for i in range(0, len(data), 16)]
    return f"static const uint8_t {name}[] = {{\n" + ",\n".join(rows) + "\n};\n"


def verify(data, digest):
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"fixture SHA-256 mismatch, expected {digest}")


def generate(path):
    spec = json.loads(path.read_text())
    source = spec["input"]
    clip = zlib.decompress(base64.b64decode(source["zlib_base64"], validate=True))
    verify(clip, source["sha256"])
    raw = spec["expected"]["raw-two-au"]
    sizes = source["au_lengths"]
    if sum(sizes) != len(clip) or len(sizes) != 2:
        raise ValueError("expected two complete access units")
    payloads = [clip[:sizes[0]], clip[sizes[0]:], bytes.fromhex("0000000109")]
    headers = [bytes.fromhex(h) for h in raw["headers_hex"]]
    if len(headers) != 3 or raw["write_lengths"] != [n for p in payloads for n in (16, len(p))]:
        raise ValueError("unexpected raw writes")
    for i, data in enumerate(payloads):
        verify(data, raw["payload_sha256"][i])
        if len(headers[i]) != 16 or struct.unpack_from("<I", headers[i], 8)[0] != len(data):
            raise ValueError("unexpected packet header")
    # MIPS O32 zero-orientation INIT buffer, using the public field offsets.
    config = bytearray(644)
    for offset, value in [(0, 27), (20, 25000), (24, 1280), (28, 720), (32, 1),
                          (36, 1), (0x24c, 3), (0x260, 0x200000)]:
        struct.pack_into("<I", config, offset, value)
    config[11], config[14] = 5, 1
    verify(config, raw["config_sha256"])
    eos = bytes.fromhex(spec["expected"]["control-and-drain"]["eos_hex"])
    return (byte_array("raw_clip", clip) + byte_array("raw_headers", b"".join(headers))
            + byte_array("raw_tail", payloads[-1]) + byte_array("raw_cfg_o32", config)
            + byte_array("eos_header", eos))


if __name__ == "__main__":
    Path(sys.argv[2]).write_text(generate(Path(sys.argv[1])))
