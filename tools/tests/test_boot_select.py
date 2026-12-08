"""vf320_boot_select.sh on a temporary VFBOOT directory: it writes only vf320.boot, honours
--dry-run and refuses incomplete kernel/DTB pairs and a wrong mount source."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / 'vf320_boot_select.sh'


class BootSelectTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.boot = self.root / 'VFBOOT'
        self.boot.mkdir()
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        # Only substitute block-device discovery. Selection operates on real files.
        self.command('lsblk', 'case "$*" in *TYPE,TRAN*) echo "disk usb";; *FSTYPE,LABEL*) echo "vfat VFBOOT";; *) exit 2;; esac')
        self.command('findmnt', 'case "$*" in *TARGET*) printf "%s\\n" "$TEST_BOOT";; *SOURCE*) echo /dev/sda1;; *) exit 2;; esac')
        self.env = dict(os.environ, PATH=str(self.bin) + ':' + os.environ['PATH'], TEST_BOOT=str(self.boot))
        for name, data in [('vmlinux.uImage', b'current-kernel'), ('dtb.bin', b'current-dtb'),
                           ('vmlinux.uImage.prev', b'previous-kernel'), ('dtb_prev.bin', b'previous-dtb')]:
            (self.boot / name).write_bytes(data)
        self.before = {p.name: p.read_bytes() for p in self.boot.iterdir()}

    def command(self, name, body):
        p = self.bin / name
        p.write_text('#!/bin/sh\n' + body + '\n')
        p.chmod(0o755)

    def run_select(self, *args):
        return subprocess.run(['bash', str(SCRIPT), '--disk', '/dev/sda', *args],
                              env=self.env, text=True, capture_output=True)

    def assert_pairs_unchanged(self):
        self.assertEqual(self.before, {n: (self.boot / n).read_bytes() for n in self.before})

    def test_modes_write_only_control_file(self):
        for mode in ('hcrtos', 'previous', 'trial', 'auto'):
            with self.subTest(mode=mode):
                (self.boot / 'vf320.trial').write_bytes(b'old-marker')
                r = self.run_select(mode)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual((self.boot / 'vf320.boot').read_bytes(), (mode + '\n').encode())
                self.assertFalse((self.boot / 'vf320.trial').exists())
                self.assert_pairs_unchanged()

    def test_dry_run_changes_nothing(self):
        r = self.run_select('--dry-run', 'hcrtos')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse((self.boot / 'vf320.boot').exists())
        self.assert_pairs_unchanged()

    def test_previous_requires_complete_pair(self):
        (self.boot / 'dtb_prev.bin').unlink()
        r = self.run_select('previous')
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((self.boot / 'vf320.boot').exists())

    def test_trial_requires_complete_current_pair(self):
        (self.boot / 'dtb.bin').unlink()
        r = self.run_select('trial')
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((self.boot / 'vf320.boot').exists())

    def test_wrong_mount_source_rejected(self):
        self.command('findmnt', 'case "$*" in *TARGET*) printf "%s\\n" "$TEST_BOOT";; *SOURCE*) echo /dev/nvme0n1p2;; esac')
        r = self.run_select('hcrtos')
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse((self.boot / 'vf320.boot').exists())

    def test_legacy_debian_selection_no_longer_replaces_dtb(self):
        (self.boot / 'dtb_debian.bin').write_bytes(b'incompatible-old-tree')
        r = self.run_select('debian')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('previous', r.stderr)
        self.assert_pairs_unchanged()


if __name__ == '__main__':
    unittest.main()
