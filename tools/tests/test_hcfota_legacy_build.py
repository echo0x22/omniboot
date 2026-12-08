"""The positional (pre --main-release) mode of build_hcfota_from_template.py: size guards.

Host files only; nothing is flashed.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

SCRIPT = Path(__file__).resolve().parents[1] / "build_hcfota_from_template.py"
EROMFS, FIRMWARE = 0xA6000, 0x7E0000


def template(firmware_span=0x800000, eromfs_span=0x73A000):
    data = bytearray(0x440)
    data[0x10:0x20] = b"HC16D3100V10".ljust(16, b"\0")
    struct.pack_into("<I", data, 0x44, 3)
    for i, (offset, span) in enumerate(((EROMFS, eromfs_span), (FIRMWARE, firmware_span),
                                        (0xfe0000, 0x20000))):
        struct.pack_into("<4B3I4B3I", data, 0x60 + i * 32, i, 255, 0, 1,
                         i, 1, span, 0, 0, 0, 0, offset, 0xffffffff, 0)
    data += b"ABC"
    struct.pack_into("<I", data, 0x0c, len(data) - 64)
    struct.pack_into("<I", data, 0x20, len(data) - 64)
    struct.pack_into("<I", data, 0x40, zlib.crc32(data[0x40:]))
    struct.pack_into("<I", data, 0, zlib.crc32(data))
    return bytes(data)


class LegacyBuildTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="hcfota-legacy-test-")
        self.addCleanup(self.temp.cleanup)
        self.dir = Path(self.temp.name)
        (self.dir / "template.bin").write_bytes(template())
        (self.dir / "fw.uImage").write_bytes(b"F" * 4096)
        (self.dir / "boot.bin").write_bytes(b"B" * 4096)
        (self.dir / "romfs.img").write_bytes(b"R" * 4096)

    def build(self, *extra, firmware="fw.uImage"):
        return subprocess.run(
            [sys.executable, "-B", str(SCRIPT), str(self.dir / "template.bin"), str(self.dir / firmware),
             str(self.dir / "out.bin"), "2612010000", *extra], capture_output=True, text=True)

    def entries(self):
        data = (self.dir / "out.bin").read_bytes()
        table = {}
        for i in range(struct.unpack_from("<I", data, 0x44)[0]):
            raw = data[0x60 + i * 32:0x80 + i * 32]
            table[struct.unpack_from("<I", raw, 0x14)[0]] = (
                raw[3], struct.unpack_from("<I", raw, 8)[0], struct.unpack_from("<I", raw, 12)[0])
        return table, data

    def test_firmware_only_package_has_valid_crcs_and_one_enabled_entry(self):
        result = self.build()
        self.assertEqual(result.returncode, 0, result.stderr)
        table, data = self.entries()
        self.assertEqual(table[FIRMWARE], (1, 4096, 0x800000))
        self.assertEqual([offset for offset, entry in table.items() if entry[0]], [FIRMWARE])
        self.assertEqual(zlib.crc32(b"\0" * 4 + data[4:]), struct.unpack_from("<I", data, 0)[0])
        self.assertEqual(zlib.crc32(b"\0" * 4 + data[0x44:]), struct.unpack_from("<I", data, 0x40)[0])
        self.assertEqual(struct.unpack_from("<I", data, 0x0C)[0], len(data) - 0x40)

    def test_data_longer_than_the_erase_span_is_refused(self):
        (self.dir / "template.bin").write_bytes(template(firmware_span=0x1000, eromfs_span=0x1000))
        (self.dir / "big.bin").write_bytes(b"X" * 0x1001)
        result = self.build(firmware="big.bin")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("do not fit its erase span", result.stderr)
        result = self.build("--eromfs", str(self.dir / "big.bin"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(f"entry 0 at 0x{EROMFS:x}", result.stderr)
        self.assertFalse((self.dir / "out.bin").exists())
        (self.dir / "fits.bin").write_bytes(b"X" * 0x1000)
        self.assertEqual(self.build(firmware="fits.bin").returncode, 0)

    def test_boot_erase_span_must_stay_inside_the_boot_partition(self):
        for span in ("0xa0000", "0x96000", "0x71000", "0"):
            with self.subTest(span=span):
                result = self.build("--no-fw", "--boot", str(self.dir / "boot.bin"), "--boot-erase", span)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("--boot-erase", result.stderr)
        self.assertFalse((self.dir / "out.bin").exists())
        result = self.build("--no-fw", "--boot", str(self.dir / "boot.bin"))
        self.assertEqual(result.returncode, 0, result.stderr)
        table, _ = self.entries()
        self.assertEqual(table[0], (1, 0x70000, 0x70000))            # default span, padded
        self.assertEqual(table[FIRMWARE][0], 0)


if __name__ == "__main__":
    unittest.main()
