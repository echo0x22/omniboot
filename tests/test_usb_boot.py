"""Execute the real USB boot path on host fixture media; hardware alone is stubbed.

Run: tests/run.sh in the published tree, or from the workspace
python3 -m unittest discover -s oss/bootloader/tests -p test_usb_boot.py -v
Requires a C compiler and libfdt headers. No board, mount or SDK build is used.

VF320_SDK names an HCRTOS SDK tree (the directory that holds components/) with the loader
source in it; main.c and the SDK's own fdt_check_header() are then taken from it (default:
SDK-rtos, the source of record). VF320_BOOT_SOURCE overrides main.c alone, VF320_FDT_SOURCE
the SDK's lib/fdt/fdt.c.
"""
import os
from pathlib import Path
import struct
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SDK = Path(os.environ.get("VF320_SDK") or ROOT / "SDK-rtos")
SOURCE = Path(os.environ.get("VF320_BOOT_SOURCE") or
              SDK / "components/applications/apps-bootloader/source/main.c")


def function_body(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def flash_states(main_c):
    """The VF320_FLASH_* lines of include/upgrade.h beside main.c (none before 2611231900)."""
    header = main_c.parent / "include/upgrade.h"
    if not header.is_file():
        return ""
    return "".join(line + "\n" for line in header.read_text().splitlines()
                   if line.startswith("#define VF320_FLASH_"))


def dtb(marker=101, **fields):
    # v17 empty root, terminated memory reservations, independently built bytes.
    values = dict(magic=0xD00DFEED, totalsize=72, off_dt_struct=56,
                  off_dt_strings=72, off_mem_rsvmap=40, version=17,
                  last_comp_version=16, boot_cpuid_phys=marker,
                  size_dt_strings=0, size_dt_struct=16)
    values.update(fields)
    return struct.pack(">10I", *values.values()) + bytes(16) + struct.pack(">4I", 1, 0, 2, 9)


class UsbBootTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        vendor = Path(os.environ.get("VF320_FDT_SOURCE") or SDK / "components/kernel/source/lib/fdt/fdt.c")
        if not SOURCE.is_file() or not vendor.is_file():
            raise unittest.SkipTest("set VF320_SDK to an HCRTOS SDK tree with the loader source in it")
        cls.build = tempfile.TemporaryDirectory(prefix="vf320-usb-test-")
        source = SOURCE.read_text()
        begin = source.index("static const char *const vf_media_candidates[] = {")
        entry = "static int try_boot_hclinux_from_usb("
        end = source.index(entry) + len(function_body(source, entry))
        body = source[begin:end]
        hardware = function_body(body, "static void vf320_bt_backlight_on(")
        body = body.replace(hardware, "static void vf320_bt_backlight_on(void) {}")
        # Use the exact SDK header checker, not the more thorough host libfdt one.
        check = function_body(vendor.read_text(), "int fdt_check_header(")
        harness = Path(__file__).with_name("usb_boot_host.c").read_text()
        path = Path(cls.build.name) / "test.c"
        path.write_text(flash_states(SOURCE) + harness + "\n" + check + "\n" + body + "\n" + r'''
int main(int argc, char **argv)
{
    fixture_root = argv[1];
    if (getenv("NOTIFY_DEVICE")) {
        usbsd_nt.nb_partitions = 1;
        usbsd_nt.dev[0] = getenv("NOTIFY_DEVICE");
    }
    loop_running = 1;                   /* bootup_show_bootmedia() started boot_loop.264 */
    int result = try_boot_hclinux_from_usb();
    printf("RESULT %d LIVE_DTB %d\n", result, dtb_live);
    printf("MAILBOX %02x %08x\n", reg8, reg32);
    printf("LOOP_RUNNING %d\n", loop_running);
    printf("FLASH_HELD %d\n", os_hold);
    return 0;
}
''')
        cls.binary = Path(cls.build.name) / "usb_boot"
        subprocess.run(["cc", "-std=gnu99", "-O1", "-Wall", "-Wextra",
                        "-Wno-unused-parameter", "-Wno-unused-function",
                        "-Wno-pointer-to-int-cast", "-Wno-int-to-pointer-cast", *shlex.split(os.environ.get("HOST_CFLAGS", "")),
                        "-o", cls.binary, path], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def run_boot(self, files, **env):
        with tempfile.TemporaryDirectory(prefix="vf320-media-") as directory:
            for name, value in files.items():
                path = Path(directory) / name
                path.parent.mkdir(parents=True, exist_ok=True)
                if value is None:
                    path.mkdir()
                else:
                    path.write_bytes(value)
            process = subprocess.run([self.binary, directory], text=True,
                                     capture_output=True, check=True,
                                     env={**os.environ, **env})
        return process.stdout

    def attempts(self, output):
        return [line.removeprefix("ATTEMPT ") for line in output.splitlines()
                if line.startswith("ATTEMPT ")]

    def test_cross_partition_dtb_is_never_paired_with_kernel(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda2/dtb.bin": dtb()})
        self.assertEqual(self.attempts(out), [], out)

    def test_complete_pair_on_later_partition_wins_over_incomplete_first(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda2/dtb.bin": dtb(222),
                             "sdb1/vmlinux.uImage": b"kernel", "sdb1/dtb.bin": dtb(333)})
        self.assertEqual(self.attempts(out), ["/media/sdb1/vmlinux.uImage 333"], out)

    def test_previous_kernel_gets_previous_dtb(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(101),
                             "sda1/vmlinux.uImage.prev": b"previous", "sda1/dtb_prev.bin": dtb(202)})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101",
                                             "/media/sda1/vmlinux.uImage.prev 202"], out)

    def test_previous_kernel_without_previous_dtb_is_skipped(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sda1/vmlinux.uImage.prev": b"previous"})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)

    def test_previous_pair_is_not_taken_from_another_partition(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sda2/vmlinux.uImage.prev": b"previous", "sda2/dtb_prev.bin": dtb(202)})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)

    def test_previous_pair_can_boot_when_current_pair_is_absent(self):
        out = self.run_boot({"sda1/vmlinux.uImage.prev": b"previous", "sda1/dtb_prev.bin": dtb(202)})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage.prev 202"], out)

    def test_invalid_dtb_is_rejected_before_sysdata_or_boot(self):
        cases = [b"", b"tiny", dtb(magic=0), dtb(magic=0x2FF20112),
                 dtb(totalsize=39), dtb(totalsize=100), dtb(totalsize=0xFFFFFFFF),
                 dtb() + bytes(65537), dtb(off_dt_struct=65520),
                 dtb(off_dt_strings=65520), dtb(off_mem_rsvmap=65520),
                 dtb(size_dt_struct=0xFFFFFFFF), dtb(size_dt_strings=0xFFFFFFFF),
                 dtb(version=16), dtb(version=18), dtb(last_comp_version=18),
                 dtb(off_dt_struct=57), dtb(off_mem_rsvmap=41),
                 dtb(off_dt_strings=56, size_dt_strings=16),
                 dtb(off_dt_struct=40), dtb(off_mem_rsvmap=56)]
        for broken in cases:
            with self.subTest(header=broken[:40].hex(), length=len(broken)):
                out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": broken})
                self.assertEqual(self.attempts(out), [], out)
                self.assertNotIn("UPDATE_DTB", out)

    def test_failed_primary_dtb_read_tries_previous_pair(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sda1/vmlinux.uImage.prev": b"previous", "sda1/dtb_prev.bin": dtb(202)},
                            FAIL_READ="dtb.bin")
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage.prev 202"], out)

    def test_failed_kernel_load_tries_previous_pair(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"LOADFAIL", "sda1/dtb.bin": dtb(),
                             "sda1/vmlinux.uImage.prev": b"previous", "sda1/dtb_prev.bin": dtb(202)})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage.prev 202"], out)

    def test_partial_and_interrupted_reads_are_completed(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()},
                            READ_CHUNK="1", READ_EINTR="1")
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)

    def test_short_dtb_read_does_not_boot_or_update_sysdata(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()}, READ_EOF="1")
        self.assertEqual(self.attempts(out), [], out)
        self.assertNotIn("UPDATE_DTB", out)

    def test_dtb_at_size_limit_is_accepted(self):
        blob = dtb(totalsize=65536) + bytes(65536 - 72)
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": blob})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)
        self.assertIn("FLUSH 65536", out)

    def test_allocation_failure_leaves_rtos_mailbox_unchanged(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()}, FAIL_ALLOC="1")
        self.assertEqual(self.attempts(out), [], out)
        self.assertIn("RESULT 0 LIVE_DTB 0", out)
        self.assertIn("MAILBOX 5a 12345678", out)

    def test_no_media_returns_to_rtos(self):
        out = self.run_boot({})
        self.assertEqual(self.attempts(out), [], out)
        self.assertIn("RESULT 0 LIVE_DTB 0", out)

    def test_failed_attempts_release_dtb_before_rtos(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()})
        self.assertIn("RESULT 0 LIVE_DTB 0", out)
        self.assertIn("MAILBOX 5a 12345678", out)

    def test_notifier_partition_uses_its_matching_pair(self):
        out = self.run_boot({"sdd9/vmlinux.uImage": b"kernel", "sdd9/dtb.bin": dtb(444)},
                            NOTIFY_DEVICE="sdd9")
        self.assertEqual(self.attempts(out), ["/media/sdd9/vmlinux.uImage 444"], out)

    def test_hcrtos_control_overrides_complete_linux_pair(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sdb1/vf320.boot": b"hcrtos\r\n"})
        self.assertEqual(self.attempts(out), [], out)
        self.assertIn("RESULT 0 LIVE_DTB 0", out)

    def test_uart_hcrtos_token_overrides_already_found_linux_pair(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()},
                            UART_INPUT="hcrtos\n", UART_AT_POLL="3", UART_CHUNK="1")
        self.assertEqual(self.attempts(out), [], out)
        self.assertIn("UART requests HCRTOS", out)

    def test_uart_override_requires_exact_complete_line(self):
        rejected = ["hcrtos", "HCRTOS\n", " hcrtos\n", "hcrtos\r\n",
                    "hcrtos \n", "xhcrtos\n"]
        for uart_input in rejected:
            with self.subTest(uart_input=uart_input):
                out = self.run_boot({"sda1/vmlinux.uImage": b"kernel",
                                     "sda1/dtb.bin": dtb()}, UART_INPUT=uart_input)
                self.assertEqual(self.attempts(out),
                                 ["/media/sda1/vmlinux.uImage 101"], out)

    def test_uart_exact_line_is_found_after_unrelated_line(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()},
                            UART_INPUT="noise\nhcrtos\n")
        self.assertEqual(self.attempts(out), [], out)
        self.assertIn("UART requests HCRTOS", out)

    def test_uart_open_failure_preserves_linux_boot(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()},
                            UART_INPUT="hcrtos\n", UART_OPEN_FAIL="1")
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)

    def test_previous_control_binds_recovery_to_its_partition(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"current", "sda1/dtb.bin": dtb(101),
                             "sdb1/vf320.boot": b"previous\n",
                             "sdb1/vmlinux.uImage.prev": b"previous",
                             "sdb1/dtb_prev.bin": dtb(202)})
        self.assertEqual(self.attempts(out),
                         ["/media/sdb1/vmlinux.uImage.prev 202"], out)

    def test_trial_arms_hcrtos_then_boots_current_once(self):
        out = self.run_boot({"sda1/vf320.boot": b"trial\n",
                             "sda1/vmlinux.uImage": b"current",
                             "sda1/dtb.bin": dtb(101)})
        self.assertIn("MARKER armed\n", out)
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)

    def test_any_trial_marker_content_forces_hcrtos(self):
        for marker in (b"", b"a", b"partial-marker"):
            with self.subTest(marker=marker):
                out = self.run_boot({"sda1/vf320.boot": b"auto\n",
                                     "sda1/vf320.trial": marker,
                                     "sda1/vmlinux.uImage": b"current",
                                     "sda1/dtb.bin": dtb(101)})
                self.assertEqual(self.attempts(out), [], out)
                self.assertIn("vf320.trial forces HCRTOS", out)

    def test_trial_binds_current_pair_to_control_partition(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"wrong",
                             "sda1/dtb.bin": dtb(101),
                             "sdb1/vf320.boot": b"trial",
                             "sdb1/vmlinux.uImage": b"trial-current",
                             "sdb1/dtb.bin": dtb(202)})
        self.assertEqual(self.attempts(out), ["/media/sdb1/vmlinux.uImage 202"], out)

    def test_trial_transaction_failure_stays_in_hcrtos(self):
        for failure in ("FAIL_TRIAL_OPEN", "FAIL_TRIAL_WRITE", "FAIL_TRIAL_FSYNC",
                        "FAIL_TRIAL_CLOSE", "FAIL_TRIAL_READBACK"):
            with self.subTest(failure=failure):
                out = self.run_boot({"sda1/vf320.boot": b"trial",
                                     "sda1/vmlinux.uImage": b"current",
                                     "sda1/dtb.bin": dtb(101)}, **{failure: "1"})
                self.assertEqual(self.attempts(out), [], out)
                self.assertIn("trial arm failed", out)

    def test_previous_control_never_falls_forward_to_current(self):
        out = self.run_boot({"sda1/vf320.boot": b"previous",
                             "sda1/vmlinux.uImage": b"current",
                             "sda1/dtb.bin": dtb(101)})
        self.assertEqual(self.attempts(out), [], out)

    def test_auto_control_preserves_automatic_current_then_previous_order(self):
        out = self.run_boot({"sda1/vf320.boot": b"auto\r\n",
                             "sda1/vmlinux.uImage": b"current",
                             "sda1/dtb.bin": dtb(101),
                             "sda1/vmlinux.uImage.prev": b"previous",
                             "sda1/dtb_prev.bin": dtb(202)})
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101",
                                             "/media/sda1/vmlinux.uImage.prev 202"], out)

    def test_unrecognized_control_content_is_ignored(self):
        rejected = [b"HCRTOS", b" hcrtos", b"hcrtos ", b"hcrtos\n\n",
                    b"previous\r", b"current", b"hcrtos" + bytes(16)]
        for control in rejected:
            with self.subTest(control=control):
                out = self.run_boot({"sda1/vf320.boot": control,
                                     "sda1/vmlinux.uImage": b"current",
                                     "sda1/dtb.bin": dtb(101)})
                self.assertEqual(self.attempts(out),
                                 ["/media/sda1/vmlinux.uImage 101"], out)

    def test_unreadable_control_file_is_ignored(self):
        out = self.run_boot({"sda1/vf320.boot": b"hcrtos",
                             "sda1/vmlinux.uImage": b"current",
                             "sda1/dtb.bin": dtb(101)}, FAIL_READ="vf320.boot")
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)

    def test_partial_and_interrupted_control_read_is_completed(self):
        out = self.run_boot({"sda1/vf320.boot": b"previous\r\n",
                             "sda1/vmlinux.uImage": b"current",
                             "sda1/dtb.bin": dtb(101),
                             "sda1/vmlinux.uImage.prev": b"previous",
                             "sda1/dtb_prev.bin": dtb(202)},
                            READ_CHUNK="1", READ_EINTR="1")
        self.assertEqual(self.attempts(out),
                         ["/media/sda1/vmlinux.uImage.prev 202"], out)

    def test_notifier_control_precedes_conventional_partition_pair(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"current", "sda1/dtb.bin": dtb(101),
                             "sdd9/vf320.boot": b"previous",
                             "sdd9/vmlinux.uImage.prev": b"previous",
                             "sdd9/dtb_prev.bin": dtb(444)}, NOTIFY_DEVICE="sdd9")
        self.assertEqual(self.attempts(out),
                         ["/media/sdd9/vmlinux.uImage.prev 444"], out)

    def test_dtb_directory_is_not_a_boot_pair(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": None})
        self.assertEqual(self.attempts(out), [], out)

    def test_avp_is_not_loaded_from_another_partition(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sda2/avp.uImage": b"avp"})
        self.assertNotIn("AVP_BOOT", out)

    def test_failed_avp_load_never_calls_bootm_with_stale_image(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sda1/avp.uImage": b"LOADFAIL"})
        self.assertNotIn("AVP_BOOT", out)
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)
        self.assertIn("RESULT 0 LIVE_DTB 0", out)

    def test_every_return_to_hcrtos_has_stopped_the_logo_loop(self):
        """The caller's HCRTOS path plays its own clips on the decoder session the loop task
        feeds; a loop left running interleaves the two (allocation failure and attempts that
        all fail before the hand-off returned with it running up to 2611171205)."""
        cases = {
            "no stick": ({}, {}),
            "vf320.boot hcrtos": ({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                                   "sda1/vf320.boot": b"hcrtos"}, {}),
            "DTB allocation failure": ({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()},
                                       {"FAIL_ALLOC": "1"}),
            "invalid DTB": ({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(magic=0)}, {}),
            "every kernel load fails": ({"sda1/vmlinux.uImage": b"LOADFAIL", "sda1/dtb.bin": dtb(),
                                         "sda1/vmlinux.uImage.prev": b"LOADFAIL",
                                         "sda1/dtb_prev.bin": dtb(202)}, {}),
            "bootm returned": ({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()}, {}),
        }
        for name, (files, env) in cases.items():
            with self.subTest(name):
                out = self.run_boot(files, **env)
                self.assertIn("RESULT 0 LIVE_DTB 0", out)
                self.assertIn("LOOP_RUNNING 0", out)

    def test_flash_is_held_before_every_step_towards_an_os(self):
        """2611231700: once the scan is over no update may start writing flash (a legacy
        HCFOTA.bin on a partition mounted late was written while the kernel loaded, or under
        the OS): the hold comes once, before the trial marker, the AVP, the kernel and every
        return to HCRTOS (which then loads and boots the firmware from flash)."""
        linux = {"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb()}
        cases = {
            "linux": (linux, {}, "ATTEMPT "),
            "trial": ({"sda1/vf320.boot": b"trial\n", "sda1/vmlinux.uImage": b"current",
                       "sda1/dtb.bin": dtb(101)}, {}, "MARKER armed"),
            "avp": ({**linux, "sda1/avp.uImage": b"avp"}, {}, "AVP_BOOT "),
            "no stick": ({}, {}, "RESULT "),
            "vf320.boot hcrtos": ({**linux, "sda1/vf320.boot": b"hcrtos"}, {}, "RESULT "),
            "vf320.trial": ({**linux, "sda1/vf320.trial": b"armed"}, {}, "RESULT "),
            "uart hcrtos": (linux, {"UART_INPUT": "hcrtos\n"}, "RESULT "),
            "DTB allocation failure": (linux, {"FAIL_ALLOC": "1"}, "RESULT "),
        }
        for name, (files, env, first) in cases.items():
            with self.subTest(name):
                lines = self.run_boot(files, **env).splitlines()
                self.assertEqual(lines.count("HOLD"), 1, lines)
                step = next(i for i, line in enumerate(lines) if line.startswith(first))
                self.assertLess(lines.index("HOLD"), step, lines)
                self.assertIn("FLASH_HELD 1", lines)

    def test_started_avp_keeps_dtb_allocation_alive_on_return(self):
        out = self.run_boot({"sda1/vmlinux.uImage": b"kernel", "sda1/dtb.bin": dtb(),
                             "sda1/avp.uImage": b"avp"})
        self.assertIn("AVP_BOOT /media/sda1/avp.uImage", out)
        self.assertEqual(self.attempts(out), ["/media/sda1/vmlinux.uImage 101"], out)
        self.assertIn("RESULT 0 LIVE_DTB 1", out)


if __name__ == "__main__":
    unittest.main()
