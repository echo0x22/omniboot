"""Compile the actual readback helper; reject addresses outside the board map.

VF320_BOOTLOADER_SOURCE names the apps-bootloader source directory to test (the one with
lib/vf320_ultra.c and include/vf320_ultra.h); the default is the workspace mirror.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
SOURCE = Path(os.environ.get("VF320_BOOTLOADER_SOURCE") or ROOT / "clean_dev/bootloader/source")


class ReadbackTests(unittest.TestCase):
    def test_boot_and_handoff_read_only_uncached_gma_and_pwm_registers(self):
        if not (SOURCE / "lib/vf320_ultra.c").is_file():
            self.skipTest("set VF320_BOOTLOADER_SOURCE to the apps-bootloader source directory")
        scratch = ROOT / "scratchpad/boot-uart-sound-20261115"
        with tempfile.TemporaryDirectory(prefix="readback-test-",
                                         dir=scratch if scratch.is_dir() else None) as tmp:
            work = Path(tmp)
            for directory in ("kernel", "freertos"):
                (work / directory).mkdir()
            (work / "kernel/io.h").write_text(
                "#include <stdint.h>\n"
                "uint32_t fixture_read(uint32_t addr);\n"
                "#define REG32_READ(addr) fixture_read(addr)\n")
            (work / "freertos/FreeRTOS.h").write_text("")
            (work / "freertos/task.h").write_text(
                "static inline unsigned long xTaskGetTickCount(void) { return 123; }\n")
            (work / "fixture.c").write_text(r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vf320_ultra.h>

uint32_t fixture_read(uint32_t addr)
{
    switch (addr) {
    case 0xb8808300: case 0xb8808304: case 0xb8808308:
    case 0xb8808350: case 0xb8808b00:
    case 0xb8818410: case 0xb881841c: case 0xb8818414:
        printf("READ %08x\n", addr);
        return addr;
    default:
        fprintf(stderr, "unexpected or unmapped register: %08x\n", addr);
        exit(1);
    }
}

int main(void)
{
    vf320_ultra_log_boot_stage("fixture");
    vf320_ultra_log_linux_handoff(0x82b5b000, 0x82ac4000);
    return 0;
}
''')
            binary = work / "readback"
            subprocess.run([
                "cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                "-I", str(work), "-I", str(SOURCE / "include"),
                str(SOURCE / "lib/vf320_ultra.c"),
                str(work / "fixture.c"), "-o", str(binary),
            ], check=True, capture_output=True, text=True)
            result = subprocess.run([binary], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        reads = [line.removeprefix("READ ") for line in result.stdout.splitlines()
                 if line.startswith("READ ")]
        self.assertCountEqual(reads, [
            "b8808300", "b8808304", "b8808308", "b8808350", "b8808b00",
            "b8818410", "b881841c", "b8818414", "b8808300", "b8808304",
        ])
        self.assertIn("stage=fixture", result.stdout)
        self.assertIn("linux_handoff kernel=82b5b000 dtb=82ac4000", result.stdout)


if __name__ == "__main__":
    unittest.main()
