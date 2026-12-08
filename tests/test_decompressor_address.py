"""Run the loader's own boot-compressed/Makefile link rule for stand-in images of chosen sizes.

Every OmniBoot boot region loads the compressed loader (the decompressor) at 0x82800000 and enters
it there (the factory loader, a bigger build, used 0x82810000). The decompressed loader
(hcboot.bin = text + data, linked at 0x826d0000) must end at or below that address. The rule links
the decompressor at that fixed address, whatever the image size, and refuses an image that would
end above it, also when nm prints the load address sign-extended to 64 bits; LD is replaced by an
echo.

VF320_BOOTLOADER_SOURCE names the apps-bootloader source directory (the one holding
boot-compressed/); the default is the SDK's source of record. Needs make.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = Path(os.environ.get("VF320_BOOTLOADER_SOURCE") or
              ROOT / "SDK-rtos/components/applications/apps-bootloader/source")
MAKEFILE = SOURCE / "boot-compressed/Makefile"
LOAD = 0x826d0000          # VMLINUX_LOAD_ADDRESS: where the loader is linked and decompressed to
AT = 0x82800000            # where the boot header puts the decompressor


class DecompressorAddressTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not MAKEFILE.is_file() or not shutil.which("make"):
            raise unittest.SkipTest("set VF320_BOOTLOADER_SOURCE to the apps-bootloader source directory")
        cls.work = tempfile.TemporaryDirectory(prefix="vf320-decompressor-test-")
        cls.dir = Path(cls.work.name)
        (cls.dir / "built-in.o").write_bytes(b"")
        calc = SOURCE / "boot-compressed/calc_vmlinuz_load_addr.c"
        if calc.is_file() and shutil.which("cc"):   # what the vendor rule (up to 2611171205) runs
            subprocess.run(["cc", "-o", cls.dir / "calc_vmlinuz_load_addr", calc], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.work.cleanup()

    def link(self, image_end, load="0x%08x" % LOAD, size=None):
        """The link step of a loader whose decompressed image ends (exclusive) at image_end
        (or is size bytes long), with nm's _start address given as load."""
        with open(self.dir / "hcboot.bin", "wb") as image:
            image.truncate(image_end - LOAD if size is None else size)
        return subprocess.run(
            ["make", "-s", "-f", str(MAKEFILE), "hcboot.z.out", "target-y=hcboot", "obj=.",
             "srctree=%s/" % SOURCE, "Q=", "LD=echo LINK", "VMLINUX_LOAD_ADDRESS=" + load,
             "VMLINUX_ENTRY_ADDRESS=0x%08x" % LOAD],
            cwd=self.dir, text=True, capture_output=True)

    def test_decompressor_is_linked_at_0x82800000_for_every_image_that_fits(self):
        for end in (0x827f79c4,     # 2611231600
                    0x827f7544,     # 2611171205
                    0x827ec6c4,     # variant C (HDMI TX and MIPI off): the vendor rule moved it down
                    0x827effff,
                    AT):            # last byte just below the decompressor
            with self.subTest(end=hex(end)):
                result = self.link(end)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("LINK -EL -Ttext 0x82800000 ", result.stdout)

    def test_link_is_refused_for_an_image_ending_above_the_decompressor(self):
        for end in (AT + 1, AT + 0x2000):   # the vendor rule moved the decompressor up silently
            with self.subTest(end=hex(end)):
                result = self.link(end)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("LINK", result.stdout)
                self.assertIn("ends at 0x%x: above the decompressor at 0x82800000" % end, result.stderr)

    def test_sign_extended_load_address_counts_as_32_bits(self):
        """The toolchain's own mips-mti-elf-nm prints this 32-bit ELF's _start as
        0xffffffff826d0000 (the host's binutils print 0x826d0000). Taken as a 64-bit number the
        end came out negative and a 1 MiB overshoot linked (2611231600 candidate)."""
        wide = "0xffffffff%08x" % LOAD
        result = self.link(0x827f79c4, load=wide)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("LINK -EL -Ttext 0x82800000 ", result.stdout)
        for end in (AT + 1, AT + 0x100000):
            with self.subTest(end=hex(end)):
                result = self.link(end, load=wide)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("LINK", result.stdout)
                self.assertIn("ends at 0x%x: above the decompressor at 0x82800000" % end, result.stderr)

    def link_with_nm(self, image_end, nm_output):
        """The link step with VMLINUX_LOAD_ADDRESS left to the Makefile's own
        `nm -n hcboot.out | awk`, from an nm on PATH that prints nm_output."""
        bindir = self.dir / "nm-bin"
        bindir.mkdir(exist_ok=True)
        nm = bindir / "nm"
        nm.write_text("#!/bin/sh\ncat <<'EOF'\n%sEOF\n" % nm_output)
        nm.chmod(0o755)
        (self.dir / "hcboot.out").write_bytes(b"")
        with open(self.dir / "hcboot.bin", "wb") as image:
            image.truncate(image_end - LOAD)
        return subprocess.run(
            ["make", "-s", "-f", str(MAKEFILE), "hcboot.z.out", "target-y=hcboot", "obj=.",
             "srctree=%s/" % SOURCE, "Q=", "LD=echo LINK", "VMLINUX_ENTRY_ADDRESS=0x%08x" % LOAD],
            cwd=self.dir, text=True, capture_output=True,
            env={**os.environ, "PATH": "%s%s%s" % (bindir, os.pathsep, os.environ.get("PATH", ""))})

    def test_the_makefiles_own_nm_pipe_with_64_bit_output(self):
        """What the Makefile reads from nm itself: the toolchain's mips-mti-elf-nm prints
        `ffffffff826d0000 T _start` for this 32-bit ELF, the host's binutils `826d0000 T _start`
        (a zero-extended 64-bit form is taken too). Each one links an image that fits at
        0x82800000 and refuses one 1 MiB too big."""
        for name, address in (("toolchain nm, sign-extended", "ffffffff%08x" % LOAD),
                              ("host nm, 32 bits", "%08x" % LOAD),
                              ("zero-extended", "00000000%08x" % LOAD)):
            output = "%s T _start\n%s t _start_of_text_helper\n" % (address, address[:-1] + "4")
            with self.subTest(name):
                fits = self.link_with_nm(0x827f79c4, output)
                self.assertEqual(fits.returncode, 0, fits.stderr)
                self.assertIn("LINK -EL -Ttext 0x82800000 ", fits.stdout)
                big = self.link_with_nm(AT + 0x100000, output)
                self.assertNotEqual(big.returncode, 0)
                self.assertNotIn("LINK", big.stdout)
                self.assertIn("ends at 0x%x: above the decompressor at 0x82800000" % (AT + 0x100000),
                              big.stderr)

    def test_load_address_must_lie_below_the_decompressor(self):
        for load in ("0x00001000", "0x7ffffffc", "0x82800000", "0x82900000"):
            with self.subTest(load=load):
                result = self.link(0, load=load, size=4)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn("LINK", result.stdout)
                self.assertIn("not between 0x80000000 and the decompressor", result.stderr)

    def test_link_is_refused_without_the_loader_address(self):
        result = self.link(0x827f79c4, load="")
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn("LINK", result.stdout)

    def test_makefile_is_still_read_without_a_built_loader(self):
        """`make clean` includes this Makefile, also before anything was built."""
        with tempfile.TemporaryDirectory(prefix="vf320-decompressor-empty-") as empty:
            result = subprocess.run(["make", "-s", "-f", str(MAKEFILE), "-f", "-", "noop",
                                     "target-y=hcboot", "obj=."], input="noop:\n\t@echo NOOP\n",
                                    cwd=empty, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("NOOP", result.stdout)


if __name__ == "__main__":
    unittest.main()
