"""The boot chime that gen_logo.py synthesises, checked against what the loader does with it.

Host only. Needs numpy and Pillow (gen_logo.py imports both) and scipy (the dawn chime); the last test also needs a C
compiler and the loader's cmd/showlogo.c, from which the real chime window and scaling code
is compiled and run on the generated file. VF320_SHOWLOGO_SOURCE names that file; by default
it is looked for where the published repository and the workspace keep it.
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve()
SCRIPT = HERE.parents[1] / "gen_logo.py"
SHOWLOGO = [Path(p) for p in (
    os.environ.get("VF320_SHOWLOGO_SOURCE") or "",
    HERE.parents[2] / "source/cmd/showlogo.c",
    HERE.parents[2] / "images/releases/2026-11-22-loader-fastboot-v7-ddr1066/src/showlogo.c.as-built",
) if str(p)]

try:
    import numpy as np
    spec = importlib.util.spec_from_file_location("gen_logo", SCRIPT)
    gen_logo = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gen_logo)
except ImportError as missing:                                   # numpy or Pillow
    gen_logo, reason = None, str(missing)


def function_body(text, signature):
    start = text.index(signature)
    depth, end = 1, text.index("{", start) + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


@unittest.skipIf(gen_logo is None, "gen_logo.py cannot be imported (numpy and Pillow are needed)")
class ChimeTests(unittest.TestCase):
    def chime(self, figure):
        with tempfile.TemporaryDirectory(prefix="vf320-chime-") as directory:
            path = Path(directory) / "logo.pcm"
            gen_logo.make_pcm_chime(str(path), figure)
            data = path.read_bytes()
        self.assertEqual(len(data) % 4, 0, "whole 16-bit stereo frames")
        return np.frombuffer(data, dtype="<i2").reshape(-1, 2).astype(np.int64)

    def test_it_is_synthesis_and_nothing_else(self):
        # the same table gives the same bytes: no recording, no file, no clock, no random number
        self.assertEqual(gen_logo.CHIME_FIGURE, os.environ.get("VF320_CHIME_FIGURE", "dawn"))
        for figure in gen_logo.CHIME_NAMES:
            self.assertTrue((self.chime(figure) == self.chime(figure)).all())
        figures = [name for name in gen_logo.CHIME_NAMES if name not in gen_logo.CHIME_SWELLS]
        for i, one in enumerate(figures):
            for other in figures[i + 1:]:
                self.assertFalse((self.chime(one)[:20000] == self.chime(other)[:20000]).all(), (one, other))

    def test_dawn(self):
        # 2026-12-08, chosen by ear: the soft swells and timing of the earlier chime, other notes
        rate = gen_logo.PCM_RATE
        pcm = self.chime("dawn")
        self.assertEqual(len(pcm), 193536)                                   # 4.032 s
        self.assertEqual(hashlib.sha256(pcm.astype("<i2").tobytes()).hexdigest(),
                         "d768d9cd84dde947a7f3939fea4073d252cd817a1278f01012a8c815e7197742",
                         "the bytes of the reference render chosen-dawn-v3.wav")
        peak = int(np.abs(pcm).max())
        self.assertEqual(peak, int(gen_logo.CHIME_SWELL_CEIL * 32767))
        self.assertLessEqual(peak, gen_logo.CHIME_PEAK)
        self.assertLess(int((np.abs(pcm) == peak).sum()), 40, "peaks are held by a gain, not clipped flat")
        for channel in (0, 1):
            self.assertLess(abs(pcm[:, channel].mean()), 0.5)
        self.assertTrue((pcm[0] == 0).all() and (pcm[-1] == 0).all())
        self.assertLess(int(np.abs(np.diff(pcm, axis=0)).max()), peak // 4, "no click")
        # the loader skips the quiet second at the start: the swells begin right after it
        audible = np.nonzero(np.abs(pcm).max(axis=1) >= gen_logo.CHIME_LOADER_THRESHOLD)[0]
        self.assertTrue(0.95 * rate < audible[0] < 1.05 * rate)
        self.assertLessEqual(len(pcm) - int(audible[0]), gen_logo.CHIME_LOADER_MAX_S * rate)   # played whole

    def test_variants_change_a_couple_of_tones_and_nothing_else(self):
        # 2026-12-08: a couple of amber's tones change, nothing more:
        # the same length, rhythm, first note and loudness (a quiet chime)
        length, amber = gen_logo.CHIME_FIGURES["amber"]
        rate = gen_logo.PCM_RATE

        def rms(figure):
            pcm = self.chime(figure)[:, 0].astype(float)
            return 20 * np.log10(np.sqrt((pcm * pcm).mean()))

        for figure in ("ember", "glow", "dusk"):
            with self.subTest(figure=figure):
                own_length, notes = gen_logo.CHIME_FIGURES[figure]
                self.assertEqual(own_length, length)
                self.assertEqual([n[0] for n in notes], [n[0] for n in amber])          # rhythm
                self.assertEqual(notes[0], amber[0])
                changed = sum(n[1] != a[1] for n, a in zip(notes, amber))
                self.assertIn(changed, (1, 2))
                self.assertLess(abs(rms(figure) - rms("amber")), 1.0, "as loud as amber, within 1 dB")
                self.assertEqual(len(self.chime(figure)), int(round(length * rate)))
        # the default rises and settles: its last note is not its highest
        notes = gen_logo.CHIME_FIGURES["ember"][1]
        self.assertLess(notes[-1][1], max(n[1] for n in notes))

    def test_format_length_level_fades_and_offset(self):
        rate = gen_logo.PCM_RATE
        self.assertEqual(rate, 48000)
        for figure in gen_logo.CHIME_FIGURES:
            with self.subTest(figure=figure):
                pcm = self.chime(figure)
                seconds = len(pcm) / rate
                self.assertGreaterEqual(seconds, 0.8)
                self.assertLessEqual(seconds, gen_logo.CHIME_LOADER_MAX_S)      # played whole
                # level: exactly the intended peak, far from full scale, nothing flat-topped
                peak = int(np.abs(pcm).max())
                self.assertEqual(peak, gen_logo.CHIME_PEAK)
                self.assertLessEqual(peak, 2300)
                self.assertLess(int((np.abs(pcm) == peak).sum()), 4, "a clipped wave repeats its peak")
                # no DC: each channel averages to well under one step of the 16-bit scale
                for channel in (0, 1):
                    self.assertLess(abs(pcm[:, channel].mean()), 0.5)
                # both ends at zero, with a smooth way in and out
                self.assertTrue((pcm[0] == 0).all() and (pcm[-1] == 0).all())
                self.assertLess(int(np.abs(pcm[:rate // 1000]).max()), peak // 20)      # first 1 ms
                self.assertLess(int(np.abs(pcm[-rate // 100:]).max()), peak // 50)      # last 10 ms
                block = rate // 50                                                       # 20 ms
                tail = pcm[-10 * block:, 0].reshape(10, block)
                loud = np.sqrt((tail * tail).mean(axis=1))
                self.assertTrue((np.diff(loud) < 0).all(), "the last 200 ms only get quieter")
                step = np.abs(np.diff(pcm, axis=0)).max()
                self.assertLess(int(step), peak // 4, "no click: no jump between two samples")
                # the loader starts at the first sample of 64 or more: no silence to skip
                audible = np.nonzero(np.abs(pcm).max(axis=1) >= gen_logo.CHIME_LOADER_THRESHOLD)[0]
                self.assertLess(int(audible[0]), rate // 100)
                # two or three separate notes: the level rises again at every later onset
                onsets = [note[0] for note in gen_logo.CHIME_FIGURES[figure][1]]
                self.assertIn(len(onsets), (2, 3))
                for onset in onsets[1:]:
                    at, span = int(onset * rate), rate // 50
                    before = np.abs(pcm[at - span:at, 0]).max()
                    after = np.abs(pcm[at:at + 2 * span, 0]).max()
                    self.assertGreater(int(after), int(before))

    def test_the_loader_plays_all_of_it_within_its_limit(self):
        source = next((p for p in SHOWLOGO if p.is_file()), None)
        if source is None:
            self.skipTest("no cmd/showlogo.c (set VF320_SHOWLOGO_SOURCE)")
        text = source.read_text()
        enum = text[text.index("enum {\n\tVF320_CHIME_RATE"):]
        enum = enum[:enum.index("};") + 2]
        values = {}
        for name, expression in re.findall(r"(VF320_CHIME_\w+) = ([^,\n]+)", enum):
            product = 1                                      # a number, or a product of earlier names
            for term in expression.split("*"):
                product *= int(values[term.strip()]) if term.strip() in values else int(term.strip(), 0)
            values[name] = product
        self.assertEqual(int(values["VF320_CHIME_RATE"]), gen_logo.PCM_RATE)
        self.assertEqual(int(values["VF320_CHIME_PEAK_MAX"]), gen_logo.CHIME_PEAK)
        self.assertEqual(int(values["VF320_CHIME_INPUT_THRESHOLD"]), gen_logo.CHIME_LOADER_THRESHOLD)
        default_peak = int(values["VF320_CHIME_PEAK_DEFAULT"])
        scale = text[text.index("#define VF320_CHIME_FO"):]
        scale = scale[:scale.index("static void showlogo_chime_scale_pcm(")] + \
            function_body(scale, "static void showlogo_chime_scale_pcm(")
        program = "\n".join([
            "#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>",
            "static volatile int s_chime_cancel;", enum,
            "static int s_chime_peak = VF320_CHIME_PEAK_DEFAULT;",
            function_body(text, "static int showlogo_chime_window("), scale, r'''
int main(int argc, char **argv)
{
    static uint8_t buf[VF320_CHIME_PERIOD_FRAMES * VF320_CHIME_FRAME_BYTES];
    FILE *fp = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    int total = 0, peak = 0, offset, result;
    long length;

    s_chime_peak = atoi(argv[3]);
    fseek(fp, 0, SEEK_END);
    length = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    result = showlogo_chime_window(fp, buf, length / VF320_CHIME_FRAME_BYTES, &total, &peak);
    printf("%d %d %d\n", result, total, peak);
    for (offset = 0; result == 0 && offset < total;) {      /* as showlogo_play_pcm_chime feeds it */
        int frames = total - offset;
        if (frames > VF320_CHIME_PERIOD_FRAMES)
            frames = VF320_CHIME_PERIOD_FRAMES;
        if (fread(buf, 1, frames * VF320_CHIME_FRAME_BYTES, fp) != (size_t)frames * VF320_CHIME_FRAME_BYTES)
            return 1;
        showlogo_chime_scale_pcm(buf, frames, offset, total, peak);
        fwrite(buf, 1, frames * VF320_CHIME_FRAME_BYTES, out);
        offset += frames;
    }
    return 0;
}
'''])
        with tempfile.TemporaryDirectory(prefix="vf320-chime-") as directory:
            work = Path(directory)
            (work / "chime.c").write_text(program)
            try:
                subprocess.run(["cc", "-std=gnu99", "-O1", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                                "-o", str(work / "chime"), str(work / "chime.c")], check=True)
            except FileNotFoundError:
                self.skipTest("no C compiler")
            for figure in gen_logo.CHIME_NAMES:
                gen_logo.make_pcm_chime(str(work / "logo.pcm"), figure)
                frames_in_file = (work / "logo.pcm").stat().st_size // 4
                pcm = self.chime(figure)
                file_peak = int(np.abs(pcm).max())
                skipped = int(np.nonzero(np.abs(pcm).max(axis=1) >= gen_logo.CHIME_LOADER_THRESHOLD)[0][0])
                for level in (default_peak, int(values["VF320_CHIME_PEAK_MAX"])):
                    with self.subTest(figure=figure, level=level):
                        done = subprocess.run([str(work / "chime"), str(work / "logo.pcm"), str(work / "out.pcm"),
                                               str(level)], check=True, capture_output=True, text=True)
                        result, total, measured = map(int, done.stdout.split())
                        self.assertEqual(result, 0)
                        self.assertEqual(measured, file_peak)
                        self.assertLessEqual(total, int(values["VF320_CHIME_MAX_FRAMES"]))
                        self.assertEqual(total, frames_in_file - skipped)           # nothing cut off
                        played = np.frombuffer((work / "out.pcm").read_bytes(), dtype="<i2").reshape(-1, 2)
                        self.assertEqual(len(played), total)
                        self.assertEqual(int(np.abs(played).max()), level)    # what reaches the amplifier
                        self.assertTrue((played[0] == 0).all() and (played[-1] == 0).all())


if __name__ == "__main__":
    unittest.main()
