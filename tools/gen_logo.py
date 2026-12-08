#!/usr/bin/env python3
"""
VF320 OmniBoot animated boot logo and boot chime.

  - soft drifting glows on a deep dark gradient ("amber", or the older cyan/violet "aurora")
  - Inter typography: VF320 wordmark + OmniBoot
  - dot spinner: a ring of anti-aliased dots with a rotating bright comet
  - dim build/status badge at the bottom
  - raw H.264 output for the bootloader; PCM chime with VF320_WITH_BOOT_SOUND=1

Frames are rendered with PIL (true anti-aliasing) and encoded to the same
raw Annex-B H.264 stream the bootloader's showlogo.c plays; then genbootmedia -> logo.hc.

The chime is synthesised here from the note table below: no recording, no sample, nothing
taken from anyone else's sound.  `gen_logo.py --chime OUT.pcm [FIGURE]` writes only the chime
(no video, no SDK needed; OUT.wav gives a WAV file to listen to); VF320_CHIME_FIGURE picks the
figure for the eromfs build.
"""
import os, re, subprocess, math, shutil, sys
from datetime import datetime
import numpy as np
from PIL import Image, ImageDraw, ImageFont

P   = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
AVP = os.path.join(P, "SDK_variants/hclinux-2024.02.y.2/hclinux/SOURCE/avp")
GBM = os.path.join(AVP, "build/scripts/genbootmedia")
FS1 = os.path.join(AVP, "output/images/fs-partition1-root")
M2V = os.path.join(AVP, "board/hc16xx/common/logo.h264")

W, H = 1280, 720
CX, CY = W // 2, H // 2
FPS, DUR = 25, 5.0
LOOP_DUR = 3.0
STATUS_DUR = 3.0   # loop-closed: integer spinner turns + one full aurora cycle
FADEOUT_DUR = 0.72
NFR = int(FPS * DUR)
LOOP_NFR = int(FPS * LOOP_DUR)
STATUS_NFR = int(FPS * STATUS_DUR)
FADEOUT_NFR = int(FPS * FADEOUT_DUR)
WITH_BOOT_SOUND = os.environ.get("VF320_WITH_BOOT_SOUND") == "1"

# ---------- boot chime ----------
# What the loader does with /etc/logo.pcm (apps-bootloader cmd/showlogo.c, the VF320_CHIME_*
# enum): raw 48 kHz 16-bit little-endian stereo; it skips leading samples below 64, plays at
# most 4 s from there, scales the clip so that its peak becomes the level chosen through
# vf320.chime (916 by default, never above 2300) and adds a 10 ms linear fade at both ends.
PCM_RATE = 48000            # VF320_CHIME_RATE
CHIME_LOADER_MAX_S = 4.0    # VF320_CHIME_MAX_FRAMES / rate
CHIME_LOADER_THRESHOLD = 64 # VF320_CHIME_INPUT_THRESHOLD
# The file itself peaks at the loader's own upper limit, so it is quiet even where something
# plays it without that scaling.
CHIME_PEAK = 2300           # VF320_CHIME_PEAK_MAX
# Swells (chime_swell_samples): three swelling notes, then an airy chord that rings out.
#   dawn     D3, A3, F#4 at 1.0/1.2/1.7 s, then D4 F#4 A4 C#5 E5 A5 from 1.84 s; 4.032 s in all.
#            The default since 2026-12-08, chosen by ear: the soft swelling sound and
#            the timing of the earlier chime, with notes of its own. Seeded noise for the room,
#            so the same bytes every time; needs scipy.
CHIME_SWELLS = {
    "dawn": (("D3", "A3", "F#4"), ("D4", "F#4", "A4", "C#5", "E5", "A5")),
}
CHIME_SWELL_CEIL = 0.0593   # file peak 1943 of 32767: the loader rescales the peak anyway
# Figures: length in seconds, then one (onset s, frequency Hz, level, decay s) per note.
#   ember    D5, A5, F#5: up a fifth, then down a third onto F#, which is left to ring
#            (12-08 proposal, not chosen)
#   glow     D5, G5, B5: amber's notes 2 and 3 changed: up a fourth, then a third, ends on B
#   dusk     D5, F#5, B5: amber with its last note a tone higher, on the sixth
#   amber    D5, F#5, A5: a rising D major triad, the last note left to ring
#   classic  E5, B5, E6: the notes of this script's first chime
CHIME_FIGURES = {
    "ember":   (1.60, ((0.00, 587.33, 1.00, 0.30), (0.15, 880.00, 0.80, 0.34), (0.30, 739.99, 0.85, 0.55))),
    "glow":    (1.60, ((0.00, 587.33, 1.00, 0.30), (0.15, 783.99, 0.85, 0.34), (0.30, 987.77, 0.75, 0.55))),
    "dusk":    (1.60, ((0.00, 587.33, 1.00, 0.30), (0.15, 739.99, 0.85, 0.34), (0.30, 987.77, 0.75, 0.55))),
    "amber":   (1.60, ((0.00, 587.33, 1.00, 0.30), (0.15, 739.99, 0.85, 0.34), (0.30, 880.00, 0.80, 0.55))),
    "classic": (1.20, ((0.00, 659.25, 1.00, 0.28), (0.18, 987.77, 0.75, 0.28), (0.36, 1318.51, 0.55, 0.36))),
}
CHIME_NAMES = (*CHIME_SWELLS, *CHIME_FIGURES)
CHIME_FIGURE = os.environ.get("VF320_CHIME_FIGURE", "dawn")
CHIME_PARTIALS = ((1, 1.00), (2, 0.28), (3, 0.09))  # harmonic, level: a soft struck tone
CHIME_ATTACK = 0.012        # raised-cosine attack of every note, seconds
CHIME_RELEASE = 0.25        # raised-cosine fade to exactly zero at the end, seconds
CHIME_SPREAD = 0.004        # the right channel is this much later, and
CHIME_RIGHT = 0.92          # this much quieter: a little width, no phase tricks
BOOTLOADER_REPO = os.path.join(AVP, "components/applications/apps-bootloader/source")

# Palette: "amber" (the default: warmer and easier on the eyes) or "aurora" (the
# original cyan/violet). VF320_LOGO_OUT renders everything into an isolated directory
# instead of the shared SDK output tree.
THEME = os.environ.get("VF320_LOGO_THEME", "amber")
if THEME == "aurora":
    BG_TOP, BG_BOT, BG_TINT = (0x0b, 0x0f, 0x18), (0x01, 0x02, 0x04), (15, 20, 35)
    BLOBS = ((12, 115, 215), (130, 45, 195), (20, 160, 180))
    LABEL = (134, 224, 255, 235)
else:
    BG_TOP, BG_BOT, BG_TINT = (0x14, 0x0c, 0x06), (0x03, 0x02, 0x01), (30, 19, 9)
    BLOBS = ((180, 118, 26), (158, 60, 18), (190, 146, 50))
    LABEL = (255, 214, 150, 235)
OUT = os.environ.get("VF320_LOGO_OUT")
if OUT:
    OUT = os.path.abspath(OUT)
    os.makedirs(OUT, exist_ok=True)
    FS1, M2V = OUT, os.path.join(OUT, "logo.h264")

def font(sz, idx=0):
    for p, i in [("/usr/share/fonts/inter/InterVariable.ttf", 0),
                 ("/usr/share/fonts/inter/Inter.ttc", idx),
                 ("/usr/share/fonts/TTF/DejaVuSans.ttf", 0),
                 ("/usr/share/fonts/dejavu/DejaVuSans.ttf", 0)]:
        try: return ImageFont.truetype(p, sz, index=i)
        except Exception: continue
    return ImageFont.load_default()

def git_at(repo, *a):
    try: return subprocess.check_output(["git", "-C", repo, *a], text=True).strip()
    except Exception: return ""

def git(*a):
    return git_at(P, *a)

def release_number():
    try:
        for ln in open(os.path.join(P, "CHANGELOG.md"), encoding="utf-8"):
            m = re.match(r'##\s+#(\d+):', ln)
            if m:
                return int(m.group(1))
    except Exception:
        pass
    try:
        return int(git("rev-list", "--count", "HEAD") or "0")
    except Exception:
        return 0

def version_labels():
    """User-facing versions can split later; default them to the release line."""
    rel = release_number()
    boot = os.environ.get("VF320_BOOT_VERSION") or f"B{rel}"
    fw = os.environ.get("VF320_FW_VERSION") or f"F{rel}"
    return boot, fw

def changelog_title():
    raw = "system boot"
    try:
        for ln in open(os.path.join(P, "CHANGELOG.md"), encoding="utf-8"):
            if ln.startswith("## "): raw = ln[3:].strip(); break
    except Exception: pass
    m = re.match(r'#\d+:\s*(.*)', raw)
    if m: raw = m.group(1)
    cuts = [raw.find(s) for s in (' (', '. ', '; ', ' - ', ' — ', ': ')]
    cuts = [c for c in cuts if c > 8]
    if cuts: raw = raw[:min(cuts)]
    raw = raw.strip()
    if len(raw) > 46: raw = raw[:46].rsplit(' ', 1)[0] + "…"
    return raw
# ---------- static layers ----------
def make_background():
    """Deep dark vertical gradient with a faint top-left cool tint."""
    top = np.array(BG_TOP, float)
    bot = np.array(BG_BOT, float)                # Almost black
    yy = np.linspace(0, 1, H)[:, None, None]
    grad = top * (1 - yy) + bot * yy             # H x 1 x 3
    grad = np.repeat(grad, W, axis=1)

    # subtle top-left glow
    Y, X = np.mgrid[0:H, 0:W]
    d = np.sqrt(((X - 60) / W) ** 2 + ((Y - 30) / H) ** 2)
    grad += np.array(BG_TINT) * np.clip(1 - d * 1.4, 0, 1)[..., None]
    return grad

def vignette(strength=0.85, radius_scale=0.55):
    """Radial darkening toward the edges. Softer falloff curves."""
    Y, X = np.mgrid[0:H, 0:W].astype(float)
    d = np.sqrt(((X - CX) / (W * radius_scale)) ** 2 + ((Y - CY) / (H * radius_scale * 0.9)) ** 2)
    v = np.clip(1.0 - strength * np.clip(d - 0.15, 0, 1) ** 1.8, 0.08, 1.0)[..., None]
    return v

def aurora_loop(phase, scale=0.80):
    """Soft additive glows (the theme's BLOBS) on a periodic path: phase 0..1 is one seamless loop."""
    w, h = 320, 180
    Y, X = np.mgrid[0:h, 0:w].astype(float)
    out = np.zeros((h, w, 3), float)
    a = phase * 2.0 * math.pi

    blobs = [
        (w*0.50 + math.sin(a) * w*0.28,       h*0.42 + math.cos(a + 0.45) * h*0.23, w*0.22 * scale, BLOBS[0], 0.88),
        (w*0.50 + math.sin(a + math.pi) * w*0.30, h*0.50 + math.cos(a + 2.10) * h*0.22, w*0.24 * scale, BLOBS[1], 0.75),
        (w*0.50 + math.cos(a + 0.80) * w*0.20, h*0.40 + math.sin(a + 1.70) * h*0.18, w*0.18 * scale, BLOBS[2], 0.55),
    ]
    for cx, cy, sig, col, amp in blobs:
        g = np.exp(-(((X-cx)**2 + (Y-cy)**2) / (2*sig*sig))) * amp
        out += g[..., None] * np.array(col)
    img = Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).resize((W, H), Image.BICUBIC)
    return np.asarray(img, float)

def make_text_layer(n, h, date, title, boot_ver, fw_ver, status="Preparing boot"):
    """Static RGBA text layer with subtle glow on main title."""
    img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)

    def ctext(y, s, fnt, fill, glow=False):
        bb = d.textbbox((0, 0), s, font=fnt)
        x = (W - (bb[2]-bb[0]))//2 - bb[0]
        if glow:
            d.text((x, y+2), s, font=fnt, fill=(0,0,0,100))
        d.text((x, y), s, font=fnt, fill=fill)

    ctext(CY - 144, "VF320", font(96), (255, 255, 255, 255), glow=True)
    ctext(CY - 32,  "OmniBoot", font(20), LABEL, glow=True)
    ctext(CY + 158, status, font(16), (255, 255, 255, 128), glow=True)

    ctext(H - 44,   f"{boot_ver}  ·  {fw_ver}  ·  {h}", font(14), (255, 255, 255, 90))
    return img

# ---------- spinner ----------
def spinner_layer(t, bubble_scale=0.48, ring_scale=0.85, rot_speed=0.9):
    """Perfectly beautiful spinner: 16 dots, fixed positions, smooth comet tail."""
    S = 3
    sz = int(150 * S * ring_scale)
    img = Image.new("RGBA", (sz, sz), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    c = sz // 2
    ring = 30 * S * ring_scale

    head = (t * rot_speed) % 1.0
    N = 16  # Smoother circle
    for i in range(N):
        frac = i / N
        ang = frac * 2 * math.pi - math.pi/2

        back = (head - frac) % 1.0

        bright = max(0.0, 1.0 - back / 0.85)
        bright = bright ** 2.2  # Smooth curve for comet tail

        a = int(35 + 220 * bright)

        r = (2.2 + 2.2 * bright) * S * bubble_scale

        x = c + math.cos(ang) * ring
        y = c + math.sin(ang) * ring
        d.ellipse([x-r, y-r, x+r, y+r], fill=(255, 255, 255, a))
    return img.resize((int(150 * ring_scale), int(150 * ring_scale)), Image.LANCZOS)

def chime_swell_samples(figure):
    """A swell figure as an (n, 2) int16 array (synth_soft2.py "dawn" of 2026-12-08, same bytes)."""
    from scipy.signal import fftconvolve, butter, sosfilt
    from scipy.ndimage import minimum_filter1d
    R = PCM_RATE
    N = int(4.032 * R)
    t = np.arange(N) / R

    def hz(note):
        names = {'C': -9, 'C#': -8, 'D': -7, 'D#': -6, 'E': -5, 'F': -4, 'F#': -3, 'G': -2, 'G#': -1,
                 'A': 0, 'A#': 1, 'B': 2}
        return 440 * 2 ** ((names[note[:-1]] + 12 * (int(note[-1]) - 4)) / 12)

    rise, chord = CHIME_SWELLS[figure]
    rng = np.random.default_rng(11)

    def swell(t0, att, dec):                  # raised-cosine rise, then exponential decay
        tt = np.maximum(t - t0, 0)
        a = np.where(tt < att, 0.5 - 0.5 * np.cos(np.pi * np.minimum(tt / att, 1)), 1.0)
        return np.where(t >= t0, a * np.exp(-np.maximum(tt - att, 0) / dec), 0.0)

    def voice(f, env, detune, amp, ph):       # almost a pure sine: third harmonic at -49 dB
        s = np.sin(2*np.pi*(f + detune)*t + ph) + 10 ** (-49/20) * np.sin(2*np.pi*3*(f + detune)*t + 3*ph)
        return amp * env * s

    L = np.zeros(N); Rr = np.zeros(N)
    for f0, t0, att, dec, a in zip(rise, (0.98, 1.17, 1.67), (0.12, 0.18, 0.18), (0.42, 0.40, 0.45), (1.0, 0.85, 0.75)):
        e = swell(t0, att, dec); f = hz(f0); ph = rng.uniform(0, 2*np.pi)
        L += voice(f, e, -0.05, a, ph); Rr += voice(f, e, 0.05, a, ph)
    for j, n in enumerate(chord):
        f = hz(n); e = swell(1.84 + 0.012 * j, 0.10, 0.20)
        # two slightly detuned voices per note: the slow shimmer of the chord, a little different per side
        p1, p2 = rng.uniform(0, 2*np.pi, 2)
        L += voice(f, e, -0.8, 0.42, p1) + voice(f, e, 0.8, 0.42, p2)
        Rr += voice(f, e, -0.78, 0.42, p1 + 0.06) + voice(f, e, 0.82, 0.42, p2 - 0.06)
    # warmth: the chord's root an octave down, soft; air: a quiet octave-up shimmer on the top notes
    fr = hz(chord[0]) / 2; e = swell(1.84, 0.14, 0.30); p0 = rng.uniform(0, 2*np.pi)
    L += voice(fr, e, 0.0, 0.35, p0); Rr += voice(fr, e, 0.0, 0.35, p0)
    for n in chord[-2:]:
        f = 2 * hz(n); e = swell(1.92, 0.20, 0.35); p1 = rng.uniform(0, 2*np.pi)
        L += voice(f, e, -0.5, 0.06, p1); Rr += voice(f, e, 0.5, 0.06, p1 + 0.3)
    # a small room: seeded, low-passed noise decaying with 0.42 s, one per side
    Lr = int(2.4 * R); ir = rng.standard_normal(Lr) * np.exp(-np.arange(Lr) / (0.42 * R))
    ir = sosfilt(butter(2, 3000, 'lowpass', fs=R, output='sos'), ir); ir /= np.sqrt((ir**2).sum())
    ir2 = rng.standard_normal(Lr) * np.exp(-np.arange(Lr) / (0.42 * R))
    ir2 = sosfilt(butter(2, 3000, 'lowpass', fs=R, output='sos'), ir2); ir2 /= np.sqrt((ir2**2).sum())
    Rr = 0.88 * L + 0.12 * Rr                 # nearly mono (side about -17 dB)
    L, Rr = 0.88 * L + 0.11 * fftconvolve(L, ir)[:N], 0.88 * Rr + 0.11 * fftconvolve(Rr, ir2)[:N]
    fade = np.ones(N); fl = int(0.4 * R); fade[-fl:] = np.linspace(1, 0, fl) ** 2
    L *= fade; Rr *= fade
    # level: the rising notes near -33 dBFS RMS; the few higher peaks held under the ceiling by a
    # smooth look-ahead gain (no added harmonics)
    ref = 10 ** (-33 / 20)
    seg = slice(int(1.0 * R), int(1.8 * R))
    rms = np.sqrt(((L[seg] ** 2 + Rr[seg] ** 2) / 2).mean())
    L *= ref / rms; Rr *= ref / rms
    ceil = CHIME_SWELL_CEIL
    pk = np.maximum(np.abs(L), np.abs(Rr))
    need = np.minimum(1.0, ceil / np.maximum(pk, 1e-12))
    la = int(0.005 * R)
    need = minimum_filter1d(need, size=2 * la + 1)
    k = np.hanning(2 * la + 1); k /= k.sum()
    gain = np.convolve(need, k, 'same')
    gain = np.minimum(gain, need + 1e-9)
    L *= gain; Rr *= gain
    return (np.clip(np.stack([L, Rr], 1), -ceil, ceil) * 32767).astype("<i2")

def chime_samples(figure=None):
    """The chime as an (n, 2) int16 array: left, right."""
    figure = figure or CHIME_FIGURE
    if figure in CHIME_SWELLS:
        return chime_swell_samples(figure)
    length, notes = CHIME_FIGURES[figure]
    n = int(round(PCM_RATE * length))
    t = np.arange(n, dtype=np.float64) / PCM_RATE

    def voice(delay):
        out = np.zeros(n)
        for onset, freq, level, decay in notes:
            x = t - onset - delay               # time since this note was struck
            on = x >= 0
            xs = x[on]
            attack = np.where(xs < CHIME_ATTACK, 0.5 - 0.5 * np.cos(np.pi * xs / CHIME_ATTACK), 1.0)
            tone = np.zeros_like(xs)
            for harmonic, part in CHIME_PARTIALS:   # the upper partials die away sooner
                tone += part * np.exp(-xs * harmonic / decay) * np.sin(2 * np.pi * freq * harmonic * xs)
            out[on] += level * attack * tone
        return out

    stereo = np.column_stack([voice(0.0), CHIME_RIGHT * voice(CHIME_SPREAD)])
    # Ends at exactly zero, and no DC: the constant is removed under the same window.
    window = np.ones(n)
    tail = int(round(PCM_RATE * CHIME_RELEASE))
    window[n - tail:] = 0.5 + 0.5 * np.cos(np.pi * np.arange(1, tail + 1) / tail)
    window[0] = 0.0
    stereo = (stereo - (stereo * window[:, None]).sum(axis=0) / window.sum()) * window[:, None]
    stereo *= CHIME_PEAK / np.abs(stereo).max()
    return np.rint(stereo).astype("<i2")

def make_pcm_chime(path, figure=None):
    """Stereo s16le startup chime, raw PCM for /dev/sndC0i2so."""
    chime_samples(figure).tofile(path)

def make_wav_chime(path, figure=None):
    """The same samples in a WAV file, to listen to on the laptop."""
    import wave
    with wave.open(path, "wb") as out:
        out.setnchannels(2)
        out.setsampwidth(2)
        out.setframerate(PCM_RATE)
        out.writeframes(chime_samples(figure).tobytes())

# ---------- compose ----------
def encode_h264(frames_dir, out_path, crf=23):
    cmd = ["ffmpeg", "-y", "-loglevel", "error", "-framerate", str(FPS),
           "-i", os.path.join(frames_dir, "%04d.png")]
    cmd += [
        "-an",
        "-c:v", "libx264",
        "-profile:v", "baseline",
        "-level", "3.1",
        "-pix_fmt", "yuv420p",
        "-preset", "veryfast",
        "-tune", "animation",
        "-crf", str(crf),
        "-x264-params", f"keyint={FPS}:min-keyint={FPS}:scenecut=0:repeat-headers=1:aud=1",
        "-r", str(FPS),
        "-f", "h264",
        out_path,
    ]
    subprocess.run(cmd, check=True)

def render_logo_frame(bg, vig, text, t, fade_val=None, spin_rot_speed=0.9):
    phase = (t % LOOP_DUR) / LOOP_DUR

    arr = (bg + aurora_loop(phase, 0.80) * 0.75) * vig
    frame = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB").convert("RGBA")

    frame.alpha_composite(text)

    spin_scale = 0.85
    spin_w = int(150 * spin_scale)
    spin_y = CY + 90
    sp = spinner_layer(t, bubble_scale=0.48, ring_scale=spin_scale,
                       rot_speed=spin_rot_speed)
    frame.alpha_composite(sp, (CX - spin_w // 2, spin_y - spin_w // 2))

    if fade_val is not None and fade_val < 1.0:
        black = Image.new("RGBA", (W, H), (0, 0, 0, int(255 * (1.0 - fade_val))))
        frame = Image.alpha_composite(frame, black)

    return frame

def fresh_frames_dir(frames_dir):
    """Empty frames_dir so that ffmpeg's %04d.png input holds only this clip's frames."""
    shutil.rmtree(frames_dir, ignore_errors=True)
    os.makedirs(frames_dir, exist_ok=True)

def render_full_logo(bg, vig, text, frames_dir):
    fade_in_dur = 0.12
    fade_out_dur = 0.0

    fresh_frames_dir(frames_dir)

    for i in range(NFR):
        t = i / FPS

        fade_val = 1.0
        if t < fade_in_dur:
            fade_val = min(fade_val, t / fade_in_dur)

        time_left = DUR - t
        if fade_out_dur > 0 and time_left <= fade_out_dur:
            fv = (time_left - 1.0/FPS) / max(0.001, fade_out_dur - 1.0/FPS)
            fade_val = min(fade_val, max(0.0, fv))

        frame = render_logo_frame(bg, vig, text, t, fade_val=fade_val,
                                  spin_rot_speed=0.9)

        frame.convert("RGB").save(os.path.join(frames_dir, f"{i:04d}.png"))

def render_spinner_loop(bg, vig, text, frames_dir, nframes):
    """Full brightness, spinner at 1.0 turn/s: n / FPS whole seconds close the loop seamlessly."""
    fresh_frames_dir(frames_dir)

    for i in range(nframes):
        t = i / FPS
        frame = render_logo_frame(bg, vig, text, t, fade_val=1.0,
                                  spin_rot_speed=1.0)
        frame.convert("RGB").save(os.path.join(frames_dir, f"{i:04d}.png"))

def render_logo_loop(bg, vig, text, frames_dir):
    render_spinner_loop(bg, vig, text, frames_dir, LOOP_NFR)

def render_status_clip(bg, vig, text, frames_dir):
    render_spinner_loop(bg, vig, text, frames_dir, STATUS_NFR)  # 1.0 turn/s x 3.0s = 3 full turns -> seamless loop

def render_bg_loop(bg, vig, frames_dir):
    fresh_frames_dir(frames_dir)

    for i in range(LOOP_NFR):
        phase = i / LOOP_NFR
        arr = (bg + aurora_loop(phase, 0.80) * 0.75) * vig
        frame = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB")
        frame.save(os.path.join(frames_dir, f"{i:04d}.png"))

def render_fadeout(bg, vig, frames_dir):
    fresh_frames_dir(frames_dir)

    for i in range(FADEOUT_NFR):
        phase = i / max(1, FADEOUT_NFR - 1)
        arr = (bg + aurora_loop(0.15, 0.80) * 0.75) * vig
        frame = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB").convert("RGBA")
        eased = phase * phase * (3.0 - 2.0 * phase)
        black = Image.new("RGBA", (W, H), (0, 0, 0, int(255 * eased)))
        Image.alpha_composite(frame, black).convert("RGB").save(os.path.join(frames_dir, f"{i:04d}.png"))

def write_versions(path, boot_ver, fw_ver, root_hash, bl_hash, date):
    with open(path, "w", encoding="utf-8") as fp:
        fp.write(f"bootloader={boot_ver}\n")
        fp.write(f"firmware={fw_ver}\n")
        fp.write(f"root_git={root_hash}\n")
        fp.write(f"bootloader_git={bl_hash}\n")
        fp.write(f"date={date}\n")

def main():
    n    = int(git("rev-list", "--count", "HEAD") or "0")
    h    = git("log", "-1", "--format=%h") or "nogit"
    bl_h = git_at(BOOTLOADER_REPO, "log", "-1", "--format=%h") or "nogit"
    date = datetime.now().strftime("%Y-%m-%d")
    title = changelog_title()
    boot_ver, fw_ver = version_labels()

    bg   = make_background()
    vig  = vignette(0.85, 0.55)
    text = make_text_layer(n, h, date, title, boot_ver, fw_ver, "Preparing boot")

    frames_dir = os.path.join(OUT, ".frames") if OUT else "/tmp/vf320_frames"
    render_full_logo(bg, vig, text, frames_dir)
    encode_h264(frames_dir, M2V, crf=23)

    os.makedirs(FS1, exist_ok=True)
    shutil.copyfile(M2V, os.path.join(FS1, "logo.264"))

    bg_loop = os.path.join(FS1, "boot_bg_loop.264")
    render_bg_loop(bg, vig, frames_dir)
    encode_h264(frames_dir, bg_loop, crf=24)

    logo_loop = os.path.join(FS1, "boot_loop.264")
    render_logo_loop(bg, vig, text, frames_dir)
    encode_h264(frames_dir, logo_loop, crf=24)

    status_assets = {
        "boot_status_check_usb.264": "Checking USB",
        "boot_status_loading_linux.264": "Loading Linux",
        "boot_status_starting_hcrtos.264": "Starting HCRTOS",
        "boot_status_update.264": "Applying update",
    }
    status_sizes = {}
    for name, status in status_assets.items():
        status_text = make_text_layer(n, h, date, title, boot_ver, fw_ver, status)
        out_path = os.path.join(FS1, name)
        render_status_clip(bg, vig, status_text, frames_dir)
        encode_h264(frames_dir, out_path, crf=24)
        status_sizes[name] = os.path.getsize(out_path)

    fadeout = os.path.join(FS1, "boot_fadeout.264")
    render_fadeout(bg, vig, frames_dir)
    encode_h264(frames_dir, fadeout, crf=24)

    versions_path = os.path.join(FS1, "boot_versions.txt")
    write_versions(versions_path, boot_ver, fw_ver, h, bl_h, date)

    pcm_path = os.path.join(FS1, "logo.pcm")
    pcm_sz = 0
    if WITH_BOOT_SOUND:
        make_pcm_chime(pcm_path)
        pcm_sz = os.path.getsize(pcm_path)
    else:
        try:
            os.remove(pcm_path)
        except FileNotFoundError:
            pass
    hc = os.path.join(FS1, "logo.hc")
    subprocess.run([GBM, "-i", M2V, "-o", hc], check=True, stdout=subprocess.DEVNULL)

    # genbootmedia writes the video stream's frame_rate=0; with no audio the bl's
    # boot-logo decoder runs freerun and, with frame_rate 0, displays every frame
    # ASAP -> the 4 s clip flashes by (looks static). Patch the frame_rate to FPS so
    # the decoder paces the playback. Header: magic(4) ver(2) nb(2); stream0(video)
    # codec_id(4) w(2) h(2) frame_rate(4) -> frame_rate at offset 16.
    import struct
    d = bytearray(open(hc, "rb").read())
    if d[:4] == b"hcav" and struct.unpack_from("<I", d, 8)[0] < 0x10000:
        struct.pack_into("<I", d, 16, FPS)
        open(hc, "wb").write(d)

    sz = os.path.getsize(hc)
    bg_sz = os.path.getsize(bg_loop)
    loop_sz = os.path.getsize(logo_loop)
    fade_sz = os.path.getsize(fadeout)
    status_summary = " ".join(f"{k}={v}B" for k, v in status_sizes.items())
    sound = f"PCM {pcm_sz}B" if WITH_BOOT_SOUND else "off"
    print(f"✓ OmniBoot H.264 animated logo: {boot_ver}/{fw_ver}  {h}  {date}  | {NFR}f @ {FPS}fps  bg={bg_sz}B loop={loop_sz}B fade={fade_sz}B {status_summary} sound={sound}  logo.hc={sz}B  title='{title}'")

if __name__ == "__main__":
    if len(sys.argv) in (3, 4) and sys.argv[1] == "--chime":
        figure = sys.argv[3] if len(sys.argv) == 4 else CHIME_FIGURE
        if figure not in CHIME_NAMES:
            sys.exit(f"unknown chime figure {figure!r}: {', '.join(CHIME_NAMES)}")
        wav = sys.argv[2].lower().endswith(".wav")
        (make_wav_chime if wav else make_pcm_chime)(sys.argv[2], figure)
        print(f"{sys.argv[2]}: {figure} chime, {os.path.getsize(sys.argv[2])} bytes, "
              f"{PCM_RATE} Hz 16-bit {'WAV' if wav else 'little-endian'} stereo, "
              f"peak {int(np.abs(chime_samples(figure).astype(int)).max())}")
    elif len(sys.argv) > 1:
        sys.exit(f"usage: gen_logo.py [--chime OUT.pcm|OUT.wav [{'|'.join(CHIME_NAMES)}]]")
    else:
        main()
