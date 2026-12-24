"""Test the two OmniBoot USB handoff schedules with model time and no media."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
SOURCE = Path(os.environ.get('VF320_OMNI_SOURCE', HERE.parent / 'source'))
PATCH = HERE.parent / 'patches/clean10b-tail-overlap.patch'


def extract(text, start, end):
    position = text.index(start)
    return text[position:text.index(end, position)]


def function(text, signature):
    return extract(text, signature, '\n}') + '\n}'


def fixture(app, candidate):
    logo = (app / 'cmd/showlogo.c').read_text()
    main = (app / 'main.c').read_text()
    prepared = function(logo, 'void showlogo_chime_async_prepared(')
    post = extract(logo, 'played += frames;\n\t\ts_chime_played', '\n\t}')
    body = extract(main, 'vf320_ultra_log_boot_stage("kernel-loaded");',
                   'showlogo_shutdown_for_linux();')
    read = function(logo, 'static int showlogo_raw_h264_play(')
    if candidate:
        assert 'if (showlogo_read_raw_clip(fp, data, len))' in read
        read = function(logo, 'static int showlogo_read_raw_clip(')
    else:
        read = ('static int showlogo_read_raw_clip(FILE *fp, uint8_t *data, size_t len) {\n' +
                extract(read, 'if (fread(data, 1, len, fp)', 'video_fd = vf_session_ensure()') +
                'return 0; out: return -1; }')
    return '\n'.join([
        extract(logo, 'enum {\n\tVF320_CHIME_RATE', '/* Chime peak per luxvol'),
        extract(logo, 'static volatile int s_chime_fade_req', 'static int s_chime_fo_start'),
        extract(logo, '#define VF320_LOGO_FPS 25\n', 'static int showlogo_raw_h264_feed('),
        'static volatile int s_chime_active, s_feed_abort, s_chime_cancel;',
        'static void start(void) {',
        extract(prepared, 's_chime_cancel = 0;', 'taskEXIT_CRITICAL();'),
        '}',
        'static void accepted(int total, int played, int frames) {',
        '(void)total;', post, '}',
        function(logo, 'void showlogo_chime_wait('),
        function(logo, 'void showlogo_chime_fade_out('),
        function(logo, 'int showlogo_chime_wait_for_video(') if candidate else '',
        read,
        function(logo, 'static int showlogo_h264_start_code_len('),
        function(logo, 'static uint32_t showlogo_h264_find_start_code('),
        function(logo, 'static int showlogo_raw_h264_feed_access_units('),
        'static void handoff(void) {', body,
        extract(function(logo, 'void showlogo_shutdown_for_linux('), 's_linux_fade = 0;',
                'showlogo_status_loop_stop();') if candidate else '', '}',
    ])


class Clean10bFade(unittest.TestCase):
    def test_schedules(self):
        if not (SOURCE / 'main.c').is_file():
            raise unittest.SkipTest('Set VF320_OMNI_SOURCE to the clean10b loader source directory')
        compiler = shlex.split(os.environ.get('VF320_LOGO_CC', 'cc'))
        runner = shlex.split(os.environ.get('VF320_LOGO_RUNNER', ''))
        with tempfile.TemporaryDirectory() as tmp:
            app = Path(tmp)
            for relative in ['main.c', 'cmd/showlogo.c', 'include/showlogo.h']:
                (app / relative).parent.mkdir(exist_ok=True)
                shutil.copyfile(SOURCE / relative, app / relative)
            results = []
            for candidate in [False, True]:
                if candidate:
                    subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i', PATCH],
                                   cwd=tmp, check=True, stdout=subprocess.DEVNULL)
                (app / 'handoff.inc').write_text(fixture(app, candidate))
                exe = app / ('overlap' if candidate else 'original')
                subprocess.run(compiler + ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror',
                                            '-I', tmp, HERE / 'clean10b_fade.c', '-o', exe], check=True)
                result = subprocess.run(runner + [exe], text=True, capture_output=True, timeout=15)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                results.append({name: int(us) for name, us in
                                (line.split()[1:] for line in result.stdout.splitlines()
                                 if line.startswith('SIM '))})
            original, candidate = results
            self.assertEqual(len(original), 15)
            self.assertEqual(original.keys(), candidate.keys())
            for key, old in original.items():
                with self.subTest(case=key):
                    delta = old - candidate[key]
                    if key in ['normal', 'late', 'slow_tail', 'tiny', 'saturated']:
                        self.assertGreaterEqual(delta, 600_000)
                        self.assertLessEqual(delta, 720_000)
                    elif key in ['short_fade', 'short_chime']:
                        self.assertGreater(delta, 0)
                    else:
                        self.assertEqual(delta, 0)
                    print(f'{key}: {old} -> {candidate[key]} us')


if __name__ == '__main__':
    unittest.main()
