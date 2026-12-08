"""Execute the loader's staged update gate (vf320_stick_fota) on host fixture media.

Run: tests/run.sh in the published tree, or from the workspace
python3 -m unittest discover -s oss/bootloader/tests -p test_stick_fota.py -v
The flasher (hcfota_url) is a fake; everything that decides whether flash may be touched is
the loader's own code: the staged update (vf320_stick_fota), the vendor HCFOTA.bin path of
the stick's mount notifier (usb_mmc_upgrade_entry) and the persistentmem record that notifier
writes after every mount (fs_mount_notify), which must never write at the same time, and the
main task's hold on the flash from its choice of an OS to the hand-over
(vf320_upgrade_hold_for_os, given back by upgrade_force for the recovery path). The state they
share is vf320_upgrade_busy: 0 free, 1 a writer, 2 the main task's hand-over (include/upgrade.h).
VF320_UPGRADE_SOURCE overrides the upgrade.c that is tested; the default is the loader's
source of record in the SDK. test_flash_handover.py runs the same code inside the boot scan.
"""
import errno
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[3]
SOURCE = Path(os.environ.get("VF320_UPGRADE_SOURCE") or
              ROOT / "SDK-rtos/components/applications/apps-bootloader/source/cmd/upgrade.c")
# Results of an HCFOTA.bin attempt that fs_mount_notify() treats specially: 0 = reset,
# -ENOENT = no file, HCFOTA_ERR_* (-10..-16; -16 = version refused, which also releases the
# boot's upgrade_detect() wait). A refused claim must not look like any of them.
SPECIAL_RESULTS = {0, -2} | set(range(-16, -9))
# A staged request left alone because another update writes (the boot scan waits and asks
# again). The C code is compiled against the host's errno.h; on the loader (newlib) it is -119.
IN_PROGRESS = -errno.EINPROGRESS
FREE, WRITER, HANDOVER = 0, 1, 2      # vf320_upgrade_busy, include/upgrade.h


def function_body(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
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


def package(size=0x1800, seed=7):
    """An HCFOTA-like file: bytes 0..3 = CRC32 of the file with those four bytes zeroed."""
    body = bytes((seed * 31 + i * 7) & 255 for i in range(size - 4))
    return struct.pack("<I", zlib.crc32(bytes(4) + body)) + body


def request(data):
    return b"%d %08x\n" % (len(data), zlib.crc32(data))


def compile_c(text, binary, *extra):
    path = binary.with_suffix(".c")
    path.write_text(text)
    subprocess.run(["cc", "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter",
                    "-Wno-unused-function", "-Wno-unused-variable",
                    *shlex.split(os.environ.get("HOST_CFLAGS", "")), "-o", binary, path, *extra],
                   check=True)


HARNESS_TAIL = r'''
#define HCFOTA_REBOOT_OTA_DETECT_USB_HOST 1
#define HCFOTA_REBOOT_OTA_DETECT_SD 2
#define HCFOTA_REBOOT_OTA_DETECT_NETWORK 4
#define HCFOTA_REBOOT_OTA_DETECT_USB_DEVICE 8
static unsigned long hcfota_reboot_ota_detect_mode_priority(unsigned long mode, int priority)
{
    return mode << (priority * 4);
}
/* the recovery: waits for a stick with HCFOTA.bin, whose path must be able to take the flash */
static int do_hcfota_upgrade(unsigned int ota_mode)
{
    printf("RECOVERY modes=%x busy=%d\n", ota_mode, (int)vf320_upgrade_busy);
    return 0;
}
'''

HARNESS_MAIN = r'''
#undef stat
static int hcfota_url(const char *url, void *report, unsigned long arg)
{
    char run[1024];
    struct stat sb;

    (void)report; (void)arg;
    snprintf(run, sizeof(run), "%s/sda1/vf320.fota.run", fixture_root);
    printf("FLASH attempt %d %s run_marker=%d busy=%d critical=%d\n", ++flash_attempts, url,
           !stat(run, &sb), (int)vf320_upgrade_busy, critical_depth);
    if (getenv("POWER_LOSS")) { fflush(stdout); _exit(0); }
    return getenv("FLASH_RESULT") ? atoi(getenv("FLASH_RESULT")) : 0;
}
/* STEPS = comma-separated, in order: other (another writer takes the flash), staged
 * (vf320_stick_fota), legacy (usb_mmc_upgrade_entry: the mount notifier found HCFOTA.bin on
 * sda1), mount (fs_mount_notify for sda1: the legacy path, then the persistentmem record),
 * hold (the main task chose an OS), release (vf320_upgrade_release_os_hold), force
 * (upgrade_force: the OS did not start). Without STEPS: OTHER_FLASH_RUNNING, then LEGACY or
 * the staged update. */
int main(int argc, char **argv)
{
    char steps[256], *step;

    (void)argc;
    fixture_root = argv[1];
    snprintf(steps, sizeof(steps), "%s", getenv("STEPS") ? getenv("STEPS") :
             getenv("OTHER_FLASH_RUNNING") ? (getenv("LEGACY") ? "other,legacy" : "other,staged") :
             getenv("LEGACY") ? "legacy" : "staged");
    for (step = strtok(steps, ","); step; step = strtok(NULL, ",")) {
        if (!strcmp(step, "other"))
            vf320_upgrade_busy = VF320_FLASH_WRITER;    /* the other path is writing flash now */
        else if (!strcmp(step, "staged"))
            printf("RESULT %d\n", vf320_stick_fota("sda1"));
        else if (!strcmp(step, "legacy"))
            printf("LEGACY %d\n", usb_mmc_upgrade_entry((void *)"sda1"));
        else if (!strcmp(step, "mount"))
            printf("MOUNT %d busy=%d\n", fs_mount_notify(NULL, USB_MSC_NOTIFY_MOUNT, (void *)"sda1"),
                   (int)vf320_upgrade_busy);
        else if (!strcmp(step, "force"))
            printf("FORCE %d\n", upgrade_force());
#ifdef HAVE_OS_HOLD
        else if (!strcmp(step, "hold")) {
            vf320_upgrade_hold_for_os();
            printf("HOLD busy=%d\n", (int)vf320_upgrade_busy);
        } else if (!strcmp(step, "release")) {
            vf320_upgrade_release_os_hold();
            printf("RELEASE busy=%d\n", (int)vf320_upgrade_busy);
        }
#endif
        else
            printf("NO STEP %s\n", step);
    }
    printf("BUSY %d CRITICAL %d READY %d DONE %d\n", (int)vf320_upgrade_busy, critical_depth,
           hcfota_ready.done, upgrade_done.done);
    return 0;
}
'''

# The gate functions alone, with real threads: taskENTER/EXIT_CRITICAL become one mutex (the
# property interrupts-off gives the one core of the loader). Two writer threads (staged and
# legacy), the persistentmem record and the main task's hand-over hammer the one state; each
# owner checks that it is alone and that nobody started under the hand-over.
RACE_HEAD = r'''
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#ifndef VF320_FLASH_FREE
#define VF320_FLASH_FREE 0
#define VF320_FLASH_WRITER 1
#define VF320_FLASH_HANDOVER 2
#endif
static pthread_mutex_t critical = PTHREAD_MUTEX_INITIALIZER;
#define taskENTER_CRITICAL() pthread_mutex_lock(&critical)
#define taskEXIT_CRITICAL() pthread_mutex_unlock(&critical)
#define usleep(us) sched_yield()
#define printf(...) ((void)0)
volatile int vf320_upgrade_busy;
'''

RACE_MAIN = r'''
static int writers, handovers, rounds = 20000, failures;
/* the checks read and count under the same lock (so that -fsanitize=thread sees only the gate) */
static int tally(int *count, int delta)
{
    int now;
    pthread_mutex_lock(&critical);
    now = *count += delta;
    pthread_mutex_unlock(&critical);
    return now;
}
static int state(void) { return tally((int *)&vf320_upgrade_busy, 0); }
static void *writer(void *arg)
{
    int done = 0, i;
    for (i = 0; i < rounds; i++) {
        if (vf320_upgrade_claim())
            continue;
        if (tally(&writers, 1) != 1 || tally(&handovers, 0))
            tally(&failures, 1);
        sched_yield();                /* "writing" */
        if (state() != VF320_FLASH_WRITER || tally(&handovers, 0))
            tally(&failures, 1);
        tally(&writers, -1);
        vf320_upgrade_release();
        done++;
    }
    return (void *)(long)done;
}
static void *main_task(void *arg)
{
    int i;
    for (i = 0; i < rounds / 10; i++) {
        vf320_upgrade_hold_for_os();
        vf320_upgrade_hold_for_os();  /* taken once: a second call does not wait on itself */
        if (tally(&handovers, 1) != 1 || tally(&writers, 0) || state() != VF320_FLASH_HANDOVER)
            tally(&failures, 1);
        sched_yield();                /* "bootm" */
        if (tally(&writers, 0) || state() != VF320_FLASH_HANDOVER)
            tally(&failures, 1);
        tally(&handovers, -1);
        vf320_upgrade_release_os_hold();
    }
    return NULL;
}
int main(void)
{
    pthread_t w[3], m;
    long written = 0;
    int i;
    for (i = 0; i < 3; i++)
        pthread_create(&w[i], NULL, writer, NULL);
    pthread_create(&m, NULL, main_task, NULL);
    for (i = 0; i < 3; i++) {
        void *n;
        pthread_join(w[i], &n);
        written += (long)n;
    }
    pthread_join(m, NULL);
    fprintf(stdout, "RACE writes=%ld handovers=%d failures=%d final=%d\n", written, rounds / 10,
            failures, (int)vf320_upgrade_busy);
    return 0;
}
'''


class StickFotaTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not SOURCE.is_file():
            raise unittest.SkipTest("set VF320_UPGRADE_SOURCE to the loader's cmd/upgrade.c")
        cls.build = tempfile.TemporaryDirectory(prefix="vf320-fota-test-")
        source = SOURCE.read_text()
        begin = source.index("#define VF320_FOTA_REQUEST")
        entry = "int vf320_stick_fota("
        end = source.index(entry) + len(function_body(source, entry))
        legacy = function_body(source, "static int usb_mmc_upgrade_entry(")
        # the mount notifier that runs the legacy path and then writes persistentmem
        notifier = function_body(source, "static int fs_mount_notify(")
        # the recovery entry that bootup_hcrtos() calls when its bootm returns
        recovery = (function_body(source, "static unsigned long upgrade_all_modes(") + "\n" +
                    function_body(source, "int upgrade_force("))
        cls.has_os_hold = "void vf320_upgrade_hold_for_os(" in source
        cls.has_release = "static void vf320_upgrade_release(" in source
        states = flash_states(SOURCE)
        harness = Path(__file__).with_name("stick_fota_host.c").read_text()
        cls.binary = Path(cls.build.name) / "stick_fota"
        compile_c(("#define HAVE_OS_HOLD 1\n" if cls.has_os_hold else "") + states + harness +
                  "\nvolatile int vf320_upgrade_busy;\n" + source[begin:end] + "\n" + legacy +
                  "\n" + notifier + HARNESS_TAIL + recovery + HARNESS_MAIN, cls.binary)
        cls.race = None
        if cls.has_os_hold and cls.has_release:
            cls.race = Path(cls.build.name) / "race"
            gate = "\n".join(function_body(source, s) for s in (
                "static int vf320_upgrade_claim(", "static void vf320_upgrade_release(",
                "void vf320_upgrade_hold_for_os(", "void vf320_upgrade_release_os_hold("))
            compile_c(states + RACE_HEAD + gate + RACE_MAIN, cls.race, "-pthread")

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def boot(self, media, **env):
        # usleep() is a no-op here: a wait for a flag nobody gives back would spin, so time out
        process = subprocess.run([self.binary, media], text=True, capture_output=True,
                                 check=True, env={**os.environ, **env}, timeout=30)
        return process.stdout

    def media(self, files):
        directory = tempfile.TemporaryDirectory(prefix="vf320-media-")
        self.addCleanup(directory.cleanup)
        (Path(directory.name) / "sda1").mkdir()
        for name, value in files.items():
            (Path(directory.name) / "sda1" / name).write_bytes(value)
        return directory.name

    def names(self, media):
        return sorted(p.name for p in (Path(media) / "sda1").iterdir())

    def test_no_request_touches_nothing(self):
        media = self.media({"vf320-fota.bin": package()})
        self.assertIn("RESULT -2\n", self.boot(media))          # -ENOENT: keep looking / boot on
        self.assertEqual(self.names(media), ["vf320-fota.bin"])

    def test_verified_package_is_flashed_once_then_reset(self):
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media)
        self.assertEqual(out.count("FLASH attempt"), 1)
        self.assertIn("run_marker=1", out)                      # marker is durable before flash
        self.assertTrue(out.endswith("RESET busy=1\n"))         # nothing else writes until the reset
        self.assertEqual(self.names(media), ["vf320-fota.bin", "vf320.fota.ok", "vf320.fota.run"])
        self.assertIn("RESULT -2\n", self.boot(media))          # next boot: no request left

    def test_nothing_is_flashed_unless_size_file_crc_and_header_crc_match(self):
        data = package()
        wrong_header = bytes([data[0] ^ 1]) + data[1:]
        cases = {
            "payload bit flip": ({"vf320-fota.bin": data[:-1] + bytes([data[-1] ^ 1]), "vf320.fota": request(data)}),
            "truncated copy": ({"vf320-fota.bin": data[:-16], "vf320.fota": request(data)}),
            "longer file": ({"vf320-fota.bin": data + b"x", "vf320.fota": request(data)}),
            "missing package": ({"vf320.fota": request(data)}),
            "header crc": ({"vf320-fota.bin": wrong_header, "vf320.fota": request(wrong_header)}),
            "too small": ({"vf320-fota.bin": package(0x800), "vf320.fota": request(package(0x800))}),
            "no newline separator": ({"vf320-fota.bin": data, "vf320.fota": b"%d,%08x\n" % (len(data), zlib.crc32(data))}),
            "short crc": ({"vf320-fota.bin": data, "vf320.fota": b"%d %07x\n" % (len(data), zlib.crc32(data) >> 4)}),
            "trailing text": ({"vf320-fota.bin": data, "vf320.fota": request(data) + b"x"}),
            "empty request": ({"vf320-fota.bin": data, "vf320.fota": b""}),
            "oversized request": ({"vf320-fota.bin": data, "vf320.fota": request(data) + bytes(64)}),
        }
        for name, files in cases.items():
            with self.subTest(name):
                media = self.media(files)
                out = self.boot(media)
                self.assertNotIn("FLASH", out)
                self.assertIn("RESULT 1\n", out)                 # refused, boot goes on
                self.assertNotIn("vf320.fota.run", self.names(media))

    def test_flash_is_refused_when_the_run_marker_cannot_be_written(self):
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media, FAIL_RUN_MARKER="1")
        self.assertNotIn("FLASH", out)
        self.assertIn("vf320.fota", self.names(media))          # request kept for a later boot

    def test_used_request_is_never_repeated(self):
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data),
                            "vf320.fota.run": b"stale\n"})
        self.assertNotIn("FLASH", self.boot(media))

    def test_power_loss_during_flash_is_not_retried_on_the_next_boot(self):
        """By design the update cannot loop; the price is that an interrupted one is not resumed."""
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        self.assertIn("FLASH attempt 1", self.boot(media, POWER_LOSS="1"))
        self.assertEqual(self.names(media), ["vf320-fota.bin", "vf320.fota.run"])
        out = self.boot(media)
        self.assertNotIn("FLASH", out)
        self.assertIn("RESULT -2\n", out)                       # looks like "no request"

    def test_failed_flash_is_tried_three_times_and_reported(self):
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media, FLASH_RESULT="-5")
        self.assertEqual(out.count("FLASH attempt"), 3)
        self.assertIn("RESULT -5\n", out)
        self.assertIn(b"result=-5", (Path(media) / "sda1/vf320.fota.fail").read_bytes())

    def test_old_version_is_reported_without_retry(self):
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media, FLASH_RESULT="-16")
        self.assertEqual(out.count("FLASH attempt"), 1)
        self.assertIn("vf320.fota.fail", self.names(media))

    def test_second_flasher_does_not_start_while_another_update_is_writing(self):
        """The mount notifier is flashing a legacy HCFOTA.bin: the staged request is verified but
        left alone before its .run marker, with a result of its own (the boot scan then waits
        for the other writer and asks again; 1 would make it boot an OS under that writer), and
        the other writer's flag is left alone."""
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media, OTHER_FLASH_RUNNING="1")
        self.assertNotIn("FLASH", out)
        self.assertNotIn("SCREEN", out)                         # nothing of the boot is torn down
        self.assertIn("RESULT %d\n" % IN_PROGRESS, out)
        self.assertIn("BUSY 1 CRITICAL 0", out)
        self.assertEqual(self.names(media), ["vf320-fota.bin", "vf320.fota"])
        out = self.boot(media)                                  # asked again once it is free
        self.assertEqual(out.count("FLASH attempt"), 1)
        self.assertTrue(out.endswith("RESET busy=1\n"))

    def test_legacy_update_does_not_start_while_a_staged_update_is_writing(self):
        data = package()
        media = self.media({"HCFOTA.bin": data})
        out = self.boot(media, LEGACY="1", OTHER_FLASH_RUNNING="1")
        self.assertNotIn("FLASH", out)
        self.assertNotIn("SCREEN", out)
        self.assertIn("BUSY 1 CRITICAL 0 READY 0", out)          # upgrade_detect() not woken either
        result = int(out.split("LEGACY ")[1].split()[0])
        self.assertNotIn(result, SPECIAL_RESULTS)                 # not "version refused" (-16)

    def test_legacy_update_holds_the_flag_while_writing_and_releases_it_on_failure(self):
        data = package()
        media = self.media({"HCFOTA.bin": data})
        out = self.boot(media, LEGACY="1", FLASH_RESULT="-5")
        self.assertIn("FLASH attempt 1", out)
        self.assertIn("busy=1 critical=0", out)
        self.assertIn("LEGACY -5\n", out)
        self.assertIn("BUSY 0 CRITICAL 0 READY 1", out)
        out = self.boot(media, LEGACY="1")
        self.assertIn("LEGACY 0\nBUSY 1", out)                  # success: the caller resets

    def test_staged_update_holds_the_flag_while_writing_and_releases_it_unless_reset(self):
        data = package()
        for env, flashes in (({"FLASH_RESULT": "-5"}, 3), ({"FLASH_RESULT": "-16"}, 1),
                             ({"FAIL_RUN_MARKER": "1"}, 0)):
            with self.subTest(env=env):
                media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
                out = self.boot(media, **env)
                self.assertEqual(out.count("busy=1 critical=0"), flashes)
                self.assertIn("BUSY 0 CRITICAL 0", out)
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media)
        self.assertIn("busy=1 critical=0", out)
        self.assertTrue(out.endswith("RESET busy=1\n"))         # success: kept until the reset

    def test_os_hold_refuses_a_legacy_update_until_the_recovery_gives_it_back(self):
        """The main task chose an OS and holds the flash: an HCFOTA.bin found now is not started
        (looked at again next boot) and wakes nothing; if that OS does not start,
        upgrade_force() lets the recovery's HCFOTA.bin write."""
        if not self.has_os_hold:
            self.fail("this source has no vf320_upgrade_hold_for_os(): an update can start under an OS")
        media = self.media({"HCFOTA.bin": package()})
        out = self.boot(media, STEPS="hold,legacy,force,legacy")
        lines = out.splitlines()
        self.assertEqual(lines[0], "HOLD busy=%d" % HANDOVER)
        refused = int(out.split("LEGACY ")[1].split()[0])
        self.assertEqual(refused, IN_PROGRESS)
        self.assertNotIn(refused, SPECIAL_RESULTS)
        self.assertLess(out.index("LEGACY %d" % refused), out.index("RECOVERY"))
        self.assertIn("RECOVERY modes=8421 busy=0", out)        # given back before the recovery
        self.assertEqual(out.count("FLASH attempt"), 1)
        self.assertLess(out.index("RECOVERY"), out.index("FLASH attempt 1"))
        self.assertIn("busy=1 critical=0", out)
        self.assertIn("LEGACY 0\nBUSY 1 CRITICAL 0 READY 1", out)

    def test_os_hold_also_turns_a_staged_request_away_and_is_taken_once(self):
        if not self.has_os_hold:
            self.fail("this source has no vf320_upgrade_hold_for_os()")
        data = package()
        media = self.media({"vf320-fota.bin": data, "vf320.fota": request(data)})
        out = self.boot(media, STEPS="hold,hold,staged,release,release")
        self.assertEqual(out.count("HOLD busy=%d" % HANDOVER), 2)   # a second hold does not wait on itself
        self.assertIn("RESULT %d\n" % IN_PROGRESS, out)
        self.assertNotIn("FLASH", out)
        self.assertEqual(out.count("RELEASE busy=0"), 2)
        self.assertEqual(self.names(media), ["vf320-fota.bin", "vf320.fota"])

    def test_release_and_recovery_leave_another_writers_flag_alone(self):
        """Only the main task's own hold is given back: a writer's state is never cleared."""
        if not self.has_os_hold:
            self.fail("this source has no vf320_upgrade_release_os_hold()")
        media = self.media({})
        out = self.boot(media, STEPS="other,release,force")
        self.assertIn("RELEASE busy=1", out)
        self.assertIn("RECOVERY modes=8421 busy=1", out)
        self.assertIn("BUSY 1 CRITICAL 0", out)


    # --- the mount notifier's persistentmem record (fs_mount_notify) is a flash writer too ---

    def mount(self, files, **env):
        out = self.boot(self.media(files), **env)
        return out, [line for line in out.splitlines() if line.startswith("PERSISTENTMEM")]

    def test_mount_writes_its_persistentmem_record_with_the_flash_claimed(self):
        """Every mount appends the OTA detect mode to persistentmem (NOR): with the flash taken
        as a writer, so that the main task cannot start an OS in the middle of it, and given
        back afterwards."""
        out, records = self.mount({}, STEPS="mount")
        self.assertEqual(records, ["PERSISTENTMEM mode=0 busy=%d critical=0" % WRITER], out)
        self.assertIn("MOUNT 0 busy=%d" % FREE, out)
        self.assertIn("BUSY %d CRITICAL 0 READY 0 DONE 0" % FREE, out)

    def test_mount_leaves_persistentmem_alone_while_the_main_task_holds_the_flash(self):
        """A stick partition mounted during the hand-over (the kernel load, bootm, the firmware
        load of the HCRTOS path): neither its HCFOTA.bin nor its persistentmem record is written."""
        if not self.has_os_hold:
            self.fail("this source has no vf320_upgrade_hold_for_os()")
        for files in ({}, {"HCFOTA.bin": package()}):
            with self.subTest(files=list(files)):
                out, records = self.mount(files, STEPS="hold,mount")
                self.assertEqual(records, [], out)
                self.assertNotIn("FLASH", out)
                self.assertIn("flash busy, OTA detect mode not written", out)
                self.assertIn("BUSY %d CRITICAL 0 READY 0 DONE 0" % HANDOVER, out)

    def test_mount_leaves_persistentmem_alone_while_another_update_writes(self):
        out, records = self.mount({}, STEPS="other,mount")
        self.assertEqual(records, [], out)
        self.assertIn("BUSY %d CRITICAL 0" % WRITER, out)

    def test_successful_legacy_update_writes_the_record_still_holding_the_flash_then_resets(self):
        out, records = self.mount({"HCFOTA.bin": package()}, STEPS="mount")
        self.assertEqual(out.count("FLASH attempt"), 1)
        self.assertEqual(records, ["PERSISTENTMEM mode=0 busy=%d critical=0" % WRITER], out)
        self.assertTrue(out.endswith("RESET busy=%d\n" % WRITER), out)

    def test_failed_or_refused_legacy_update_gives_the_flash_back_before_the_record(self):
        for result, done in (("-5", 0), ("-16", 1)):
            with self.subTest(result=result):
                out, records = self.mount({"HCFOTA.bin": package()}, STEPS="mount", FLASH_RESULT=result)
                self.assertEqual(out.count("FLASH attempt"), 1)
                self.assertEqual(records, ["PERSISTENTMEM mode=0 busy=%d critical=0" % WRITER], out)
                self.assertIn("MOUNT 0 busy=%d" % FREE, out)
                # -16 (version refused, nothing written) also lets upgrade_detect() go on
                self.assertIn("BUSY %d CRITICAL 0 READY 1 DONE %d" % (FREE, done), out)

    def test_one_state_under_real_threads(self):
        """The gate alone, with real threads and taskENTER/EXIT_CRITICAL as one mutex: three
        writers and the main task's hand-over (taken twice per round, as a repeated hold must
        not wait on itself) hammer the state; never two owners, never a writer under the
        hand-over, never a hand-over under a writer, and the state ends free."""
        if not self.race:
            self.fail("this source has no one flash state (vf320_upgrade_release / _hold_for_os)")
        out = subprocess.run([self.race], text=True, capture_output=True, check=True,
                             timeout=120).stdout
        fields = dict(item.split("=") for item in out.split()[1:])
        self.assertEqual(fields["failures"], "0", out)
        self.assertEqual(fields["final"], str(FREE), out)
        self.assertEqual(fields["handovers"], "2000", out)
        self.assertGreater(int(fields["writes"]), 0, out)


if __name__ == "__main__":
    unittest.main()
