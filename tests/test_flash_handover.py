"""One flash writer at a time, inside the boot scan: the real try_boot_hclinux_from_usb() (main.c)
compiled together with the real update gate of cmd/upgrade.c (vf320_upgrade_claim,
vf320_upgrade_release, vf320_upgrade_hold_for_os, vf320_stick_fota). The other writer, on the
stick's mount notifier (another task on the device: a legacy HCFOTA.bin, or the persistentmem
record every mount writes), is modelled: at a chosen moment it claims vf320_upgrade_busy the way
usb_mmc_upgrade_entry() and fs_mount_notify() do, then "writes flash" for LEGACY_MS of model time
(advanced by every usleep of the main task) and fails, giving the flash back (LEGACY_OK: succeeds
and resets).

Invariants: the main task never hands the SoC to an OS (bootm, or the return to bootup_hcrtos(),
which loads the firmware from flash and boots it) while the other writer flashes, and holds the
flash itself (HANDOVER, 2) when it does; two writers never flash at once; nothing starts writing
once the hand-over has begun; a staged request turned away by the other writer is looked at again
in the same boot.

Run: python3 -m unittest discover -s fixes/dualboot-linux/tests -p test_flash_handover.py -v
Needs a C compiler and the libfdt headers (as test_usb_boot.py). VF320_SDK names the SDK tree
(default SDK-rtos, the source of record); VF320_BOOT_SOURCE, VF320_UPGRADE_SOURCE and
VF320_FDT_SOURCE override main.c, cmd/upgrade.c and the SDK's lib/fdt/fdt.c.
Written from the 2611231600 candidate review's adversarial test.
"""
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[3]
SDK = Path(os.environ.get("VF320_SDK") or ROOT / "SDK-rtos")
LOADER = SDK / "components/applications/apps-bootloader/source"
BOOT = Path(os.environ.get("VF320_BOOT_SOURCE") or LOADER / "main.c")
UPGRADE = Path(os.environ.get("VF320_UPGRADE_SOURCE") or LOADER / "cmd/upgrade.c")
FDT = Path(os.environ.get("VF320_FDT_SOURCE") or SDK / "components/kernel/source/lib/fdt/fdt.c")
HERE = Path(__file__).resolve().parent
FREE, WRITER, HANDOVER = 0, 1, 2      # vf320_upgrade_busy, include/upgrade.h


def function_body(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def flash_states(source):
    """The VF320_FLASH_* lines of include/upgrade.h beside cmd/ (none before 2611231900)."""
    header = source.parents[1] / "include/upgrade.h"
    if not header.is_file():
        return ""
    return "".join(line + "\n" for line in header.read_text().splitlines()
                   if line.startswith("#define VF320_FLASH_"))


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise AssertionError("harness anchor not found exactly once: %r" % old)
    return text.replace(old, new)


def dtb(marker=101):
    values = dict(magic=0xD00DFEED, totalsize=72, off_dt_struct=56, off_dt_strings=72,
                  off_mem_rsvmap=40, version=17, last_comp_version=16, boot_cpuid_phys=marker,
                  size_dt_strings=0, size_dt_struct=16)
    return struct.pack(">10I", *values.values()) + bytes(16) + struct.pack(">4I", 1, 0, 2, 9)


def package(size=0x1800, seed=7):
    body = bytes((seed * 31 + i * 7) & 255 for i in range(size - 4))
    return struct.pack("<I", zlib.crc32(bytes(4) + body)) + body


def request(data):
    return b"%d %08x\n" % (len(data), zlib.crc32(data))


MODEL = r'''
/* ---- model: time, and the legacy HCFOTA.bin writer on the mount notifier's task ---- */
static int model_ms, legacy_writing, legacy_left_ms, injected, package_fd = -1;
static int vf320_upgrade_claim(void);
#ifdef HAVE_RELEASE
static void vf320_upgrade_release(void);
#endif
static void legacy_start(const char *where)
{
    if (injected++) return;
#ifdef HAVE_CLAIM
    if (vf320_upgrade_claim()) { printf("LEGACY refused (%s)\n", where); return; }
#else
    vf320_upgrade_busy = 1;          /* up to 2611171205 usb_mmc_upgrade_entry set it unconditionally */
#endif
    legacy_writing = 1;
    legacy_left_ms = getenv("LEGACY_MS") ? atoi(getenv("LEGACY_MS")) : 8000;
    printf("LEGACY start writing (%s) t=%d\n", where, scan_poll * 100 + extra_ms);
}
static void model_usleep(long us)
{
    /* vf320_stick_fota's success path is the only usleep(200000): "done -> reset" */
    if (us == 200000 && getenv("NOTIFIER_BEFORE_STAGED_RESET"))
        legacy_start("between the staged success and its reset");
    model_ms += us / 1000;
    if (legacy_writing && (legacy_left_ms -= us / 1000) <= 0) {
        legacy_writing = 0;
        if (getenv("LEGACY_OK")) {   /* fs_mount_notify() resets after a successful update */
            printf("LEGACY done (ok) -> RESET busy=%d\n", (int)vf320_upgrade_busy);
            fflush(stdout);
            exit(0);
        }
#ifdef HAVE_RELEASE
        vf320_upgrade_release();     /* hcfota failed: usb_mmc_upgrade_entry gives the flash back */
#else
        vf320_upgrade_busy = 0;
#endif
        printf("LEGACY done (failed), flag released\n");
    }
}
static int stick_visible(void)
{
    return !getenv("STICK_AT_POLL") || scan_poll >= atoi(getenv("STICK_AT_POLL"));
}
'''

STAGED = r'''
/* ---- the staged update's SDK calls ---- */
#define HCFOTA_ERR_VERSION (-16)
static int critical_depth;
#define taskENTER_CRITICAL() ((void)critical_depth++)
#define taskEXIT_CRITICAL() ((void)(critical_depth-- > 0 || (abort(), 0)))
static void showlogo_shutdown_for_os(void) { puts("SCREEN logo off (staged)"); }
static void upgrade_progress_begin(void) {}
static void upgrade_progress_exit(int ret) { (void)ret; }
static int upgrade_progress_report(void) { return 0; }
static void reset(void)
{
    printf("RESET busy=%d legacy_writing=%d\n", (int)vf320_upgrade_busy, legacy_writing);
    fflush(stdout);
    exit(0);
}
static int hcfota_url(const char *url, void *report, unsigned long arg)
{
    (void)report; (void)arg;
    if (getenv("NOTIFIER_DURING_STAGED_FLASH"))
        legacy_start("during the staged flash");
    printf("FLASH staged %s busy=%d legacy_writing=%d\n", url, (int)vf320_upgrade_busy, legacy_writing);
    return getenv("FLASH_RESULT") ? atoi(getenv("FLASH_RESULT")) : 0;
}
'''


class FlashHandoverTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not (BOOT.is_file() and UPGRADE.is_file() and FDT.is_file()):
            raise unittest.SkipTest("set VF320_SDK (or VF320_BOOT_SOURCE, VF320_UPGRADE_SOURCE, "
                                    "VF320_FDT_SOURCE) to the loader source")
        cls.build = tempfile.TemporaryDirectory(prefix="vf320-handover-test-")
        host = (HERE / "usb_boot_host.c").read_text()
        crc = function_body((HERE / "stick_fota_host.c").read_text(), "static uint32_t crc32(")
        # the real update gate instead of usb_boot_host.c's inert stubs
        host = replace_once(host, "static volatile int vf320_upgrade_busy;\n"
                            "static int vf320_stick_fota(const char *media) { return -ENOENT; }\n"
                            "static int os_hold;\n"
                            "static void vf320_upgrade_hold_for_os(void) { os_hold = 1; "
                            "vf320_upgrade_busy = VF320_FLASH_HANDOVER; puts(\"HOLD\"); }\n",
                            "volatile int vf320_upgrade_busy;\n"
                            "int vf320_stick_fota(const char *media);\n"
                            "void vf320_upgrade_hold_for_os(void);\n")
        host = replace_once(host, "static uint32_t crc32(uint32_t crc, const void *data, size_t len)"
                            " { return crc; }", crc)
        host = replace_once(host, "static TickType_t xTaskGetTickCount(void) { return scan_poll * 100; }",
                            "static int extra_ms;\n"
                            "static TickType_t xTaskGetTickCount(void) { return scan_poll * 100 + extra_ms; }")
        anchor = "static void *fixture_malloc(size_t n)"
        host = replace_once(host, anchor, MODEL + "\n" + anchor)
        # where the other writer can turn up
        tail = "    const char *fail = getenv(\"FAIL_READ\");"
        host = replace_once(host, tail, "    if (strstr(path, \"/vf320-fota.bin\")) package_fd = fd;\n" + tail)
        failed = "    if (fd == failed_fd) { errno = EIO; return -1; }"
        host = replace_once(host, failed, failed + r'''
    if (fd == package_fd && getenv("NOTIFIER_DURING_VERIFY") && !injected) {
        legacy_start("during the staged verify");
        extra_ms += getenv("VERIFY_MS") ? atoi(getenv("VERIFY_MS")) : 1500;
    }''')
        stat = "static int fixture_stat(const char *path, struct stat *sb)\n{\n    char mapped[1024];\n"
        host = replace_once(host, stat, stat + r'''    if (!stick_visible()) { errno = ENOENT; return -1; }
    if (getenv("NOTIFIER_AT_KERNEL_STAT") && strstr(path, "/vmlinux.uImage") && !strstr(path, ".prev"))
        legacy_start("as the scan finds the kernel");
''')
        uart = "    if (fd == UART_FIXTURE_FD) {\n"
        host = replace_once(host, uart, uart + "        if (getenv(\"NOTIFIER_AT_UART\") && getenv(\"UART_INPUT\"))\n"
                            "            legacy_start(\"as the UART asks for HCRTOS\");\n")
        load = "static int mtdloaduImage(int argc, char **argv)\n{\n"
        host = replace_once(host, load, load +
                            "    if (getenv(\"NOTIFIER_DURING_KERNEL_LOAD\") && strstr(argv[1], \"vmlinux\"))\n"
                            "        legacy_start(\"during the kernel load\");\n")
        host = replace_once(host, "        printf(\"ATTEMPT %s %u\\n\", image_path, fdt_boot_cpuid_phys(last_dtb));",
                            "        printf(\"ATTEMPT %s %u busy=%d legacy_writing=%d\\n\", image_path, "
                            "fdt_boot_cpuid_phys(last_dtb), (int)vf320_upgrade_busy, legacy_writing);")
        host = replace_once(host, "#define usleep(...) ((void)0)", "#define usleep(us) model_usleep(us)")

        upgrade = UPGRADE.read_text()
        begin = upgrade.index("#define VF320_FOTA_REQUEST")
        entry = "int vf320_stick_fota("
        end = upgrade.index(entry) + len(function_body(upgrade, entry))
        boot = BOOT.read_text()
        b0 = boot.index("static const char *const vf_media_candidates[] = {")
        be = "static int try_boot_hclinux_from_usb("
        b1 = boot.index(be) + len(function_body(boot, be))
        body = boot[b0:b1]
        body = body.replace(function_body(body, "static void vf320_bt_backlight_on("),
                            "static void vf320_bt_backlight_on(void) {}")
        check = function_body(FDT.read_text(), "int fdt_check_header(")
        src = flash_states(UPGRADE) + \
            ("#define HAVE_CLAIM 1\n" if "vf320_upgrade_claim" in upgrade else "") + \
            ("#define HAVE_RELEASE 1\n" if "static void vf320_upgrade_release(" in upgrade else "") + host + STAGED + \
            upgrade[begin:end] + "\n" + check + "\n" + body + r'''
#ifndef HAVE_CLAIM
static int vf320_upgrade_claim(void) { return 0; }
#endif
int main(int argc, char **argv)
{
    (void)argc;
    fixture_root = argv[1];
    if (getenv("LEGACY_AT_START")) legacy_start("before the scan");
    loop_running = 1;
    int result = try_boot_hclinux_from_usb();
    printf("RESULT %d busy=%d legacy_writing=%d critical=%d\n", result, (int)vf320_upgrade_busy,
           legacy_writing, critical_depth);
    return 0;
}
'''
        path = Path(cls.build.name) / "handover.c"
        path.write_text(src)
        cls.binary = Path(cls.build.name) / "handover"
        subprocess.run(["cc", "-std=gnu99", "-O1", "-w", *shlex.split(os.environ.get("HOST_CFLAGS", "")),
                        "-o", cls.binary, path], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def run_boot(self, files, **env):
        with tempfile.TemporaryDirectory(prefix="vf320-media-") as d:
            for name, value in files.items():
                p = Path(d) / name
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(value)
            out = subprocess.run([self.binary, d], text=True, capture_output=True, check=True,
                                 env={**os.environ, **env}, timeout=60).stdout
        return out

    def assert_no_os_while_writing(self, out):
        for line in out.splitlines():
            if line.startswith("ATTEMPT ") or line.startswith("RESULT "):
                self.assertNotIn("legacy_writing=1", line, "OS hand-over while the legacy writer flashes:\n" + out)
                # the main task itself holds the flash from its choice of an OS to the hand-over
                # (the exact state, HANDOVER, is test_stick_fota.py's business)
                self.assertNotIn(" busy=%d " % FREE, line + " ", "flash not held at the hand-over:\n" + out)
            if line.startswith("FLASH staged"):
                self.assertNotIn("legacy_writing=1", line, "two writers:\n" + out)

    def assert_held_at(self, out, prefix):
        """A line starting with prefix: the flash held by the main task, nobody writing."""
        lines = [line for line in out.splitlines() if line.startswith(prefix)]
        self.assertTrue(lines, "no %r line:\n%s" % (prefix, out))
        for line in lines:
            self.assertIn(" legacy_writing=0", line, out)
            self.assertNotIn(" busy=%d " % FREE, line + " ", out)

    def linux_stick(self, **extra):
        data = package()
        files = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                 "sda1/HCFOTA.bin": b"legacy", "sda1/vf320-fota.bin": data, "sda1/vf320.fota": request(data)}
        files.update(extra)
        return files

    # the legacy writer claims while the staged package is verified: the staged request is turned
    # away (2611231600 then went on to the OS hand-over, under the writer)
    def test_staged_request_turned_away_does_not_boot_linux_under_the_legacy_writer(self):
        out = self.run_boot(self.linux_stick(), NOTIFIER_DURING_VERIFY="1", VERIFY_MS="1500")
        self.assert_no_os_while_writing(out)
        self.assertIn("FLASH staged", out)            # looked at again once the writer gave up
        self.assertTrue(out.endswith("RESET busy=1 legacy_writing=0\n"), out)

    def test_staged_request_turned_away_does_not_return_to_hcrtos_under_the_legacy_writer(self):
        for control in ({"sda1/vf320.boot": b"hcrtos\n"}, {"sda1/vf320.trial": b"armed\n"}):
            with self.subTest(control=list(control)):
                out = self.run_boot(self.linux_stick(**control), NOTIFIER_DURING_VERIFY="1",
                                    VERIFY_MS="1500", FLASH_RESULT="-5")
                self.assert_no_os_while_writing(out)
                self.assertIn("FLASH staged", out)
                self.assert_held_at(out, "RESULT 0 ")

    def test_fast_verify_is_handled_the_same(self):
        out = self.run_boot(self.linux_stick(), NOTIFIER_DURING_VERIFY="1", VERIFY_MS="300",
                            FLASH_RESULT="-5")
        self.assert_no_os_while_writing(out)
        self.assert_held_at(out, "ATTEMPT /media/sda1/vmlinux.uImage 101 ")

    # no staged request: the notifier claims between the loop's last look and the hand-over
    def test_legacy_writer_starting_as_the_scan_finds_the_kernel_is_waited_for(self):
        files = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(), "sda1/HCFOTA.bin": b"legacy"}
        out = self.run_boot(files, NOTIFIER_AT_KERNEL_STAT="1", STICK_AT_POLL="10")
        self.assert_no_os_while_writing(out)
        self.assertLess(out.index("LEGACY done"), out.index("ATTEMPT "))

    def test_legacy_writer_that_succeeds_while_the_boot_waits_resets_before_any_os(self):
        files = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(), "sda1/HCFOTA.bin": b"legacy"}
        out = self.run_boot(files, NOTIFIER_AT_KERNEL_STAT="1", STICK_AT_POLL="10", LEGACY_OK="1")
        self.assertNotIn("ATTEMPT", out)
        self.assertNotIn("RESULT", out)
        self.assertTrue(out.endswith("LEGACY done (ok) -> RESET busy=1\n"), out)

    # the notifier (e.g. a second partition or stick) turns up during the kernel load
    def test_legacy_writer_turning_up_during_the_kernel_load_is_not_started(self):
        files = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(), "sda1/HCFOTA.bin": b"legacy"}
        out = self.run_boot(files, NOTIFIER_DURING_KERNEL_LOAD="1")
        self.assert_no_os_while_writing(out)
        self.assertIn("LEGACY refused (during the kernel load)", out)
        self.assertNotIn("LEGACY start", out)

    # a stale HCFOTA.bin (refused by version after its CRC read, nothing written) holds the flag
    # while the staged package is verified: the staged update still runs in this boot
    def test_staged_update_is_not_deferred_by_a_stale_legacy_check(self):
        out = self.run_boot(self.linux_stick(), NOTIFIER_DURING_VERIFY="1", VERIFY_MS="1500",
                            LEGACY_MS="300", FLASH_RESULT="-5")
        self.assertIn("FLASH staged", out, "staged update deferred to the next boot:\n" + out)
        self.assert_no_os_while_writing(out)

    def test_staged_success_keeps_the_flag_until_its_reset(self):
        out = self.run_boot(self.linux_stick(), NOTIFIER_BEFORE_STAGED_RESET="1")
        self.assertIn("LEGACY refused (between the staged success and its reset)", out)
        self.assertNotIn("LEGACY start", out, "a legacy writer started and the staged reset cut it:\n" + out)
        self.assertTrue(out.endswith("RESET busy=1 legacy_writing=0\n"), out)

    def test_writer_active_before_the_scan_is_waited_for(self):
        out = self.run_boot(self.linux_stick(), LEGACY_AT_START="1", FLASH_RESULT="-5")
        self.assert_no_os_while_writing(out)
        self.assertLess(out.index("LEGACY done"), out.index("FLASH staged"))


    # another writer turns up while the staged update writes (a second partition, a late stick)
    def test_legacy_writer_turning_up_during_a_staged_flash_is_not_started(self):
        out = self.run_boot(self.linux_stick(), NOTIFIER_DURING_STAGED_FLASH="1")
        self.assertIn("LEGACY refused (during the staged flash)", out)
        self.assertNotIn("LEGACY start", out)
        self.assertIn("FLASH staged /media/sda1/vf320-fota.bin busy=%d legacy_writing=0" % WRITER, out)
        self.assertTrue(out.endswith("RESET busy=%d legacy_writing=0\n" % WRITER), out)

    # the scan ends towards HCRTOS (the UART line) just as a writer starts
    def test_writer_starting_as_the_uart_asks_for_hcrtos_is_waited_for(self):
        files = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(), "sda1/HCFOTA.bin": b"legacy"}
        out = self.run_boot(files, UART_INPUT="hcrtos\n", NOTIFIER_AT_UART="1", LEGACY_MS="3000")
        self.assert_no_os_while_writing(out)
        self.assertIn("LEGACY start writing (as the UART asks for HCRTOS)", out)
        self.assertLess(out.index("LEGACY done"), out.index("RESULT "))
        self.assert_held_at(out, "RESULT 0 ")

    # a short writer: a mount's persistentmem record in progress as the scan finds the kernel
    def test_a_short_record_in_progress_at_the_choice_is_waited_for_too(self):
        files = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()}
        out = self.run_boot(files, NOTIFIER_AT_KERNEL_STAT="1", STICK_AT_POLL="10", LEGACY_MS="100")
        self.assert_no_os_while_writing(out)
        self.assertLess(out.index("LEGACY done"), out.index("ATTEMPT "))


if __name__ == "__main__":
    unittest.main()
