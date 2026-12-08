#!/usr/bin/env python3
"""OmniBoot README pictures: logo, spec strip, boot flow, clean-room card and chime waveform (SVG,
each for GitHub's light and dark pages) and the boot animation (animated WebP).

    readme_omniboot.py OUTDIR

The boot animation is rendered by gen_logo.py's own frame code (the clip the loader plays), the
waveform from its synthesised chime; nothing is read from a device. Needs numpy, scipy, Pillow,
the Inter font and img2webp (libwebp).
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_logo as gl  # noqa: E402  (scripts/gen_logo.py, tools/gen_logo.py in the OmniBoot repository)
import numpy as np  # noqa: E402
from PIL import Image, ImageDraw, ImageFilter, ImageFont  # noqa: E402

FONT = "Inter, 'Segoe UI', 'Helvetica Neue', Arial, sans-serif"
ACCENT = ["#ffb347", "#ff6b6b", "#7ee08a", "#5fb6ff", "#b48cff"]
THEMES = {
    "dark": dict(text="#f2ece4", dim="#a59c92", card="#1d1a22", edge="#3a3440", ring="#f0b45a", line="#5a5262"),
    "light": dict(text="#1f1b24", dim="#6b6470", card="#f7f4ef", edge="#ddd6cc", ring="#c98a2b", line="#b8b0a6"),
}
RELEASE = "2611272209"
_F = {}


def textw(s, size, weight="Regular"):
    key = (size, weight)
    if key not in _F:
        try:
            f = ImageFont.truetype("/usr/share/fonts/inter/InterVariable.ttf", size)
            f.set_variation_by_name(weight)
        except OSError:
            f = None
        _F[key] = f
    return _F[key].getlength(s) if _F[key] else len(s) * size * 0.6


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def svg(w, h, body):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w:.0f} {h:.0f}" width="{w:.0f}" height="{h:.0f}" '
            f'font-family="{FONT}">\n' + "\n".join(body) + "\n</svg>\n")


def logo(theme):
    """The boot spinner (a ring of dots with a bright comet) and the word mark."""
    t = THEMES[theme]
    cx, cy, r = 70, 70, 34
    o = [f'<defs><radialGradient id="glow"><stop offset="0" stop-color="{t["ring"]}" stop-opacity="0.42"/>'
         f'<stop offset="1" stop-color="{t["ring"]}" stop-opacity="0"/></radialGradient></defs>',
         f'<circle cx="{cx}" cy="{cy}" r="64" fill="url(#glow)"/>']
    import math
    for i in range(16):
        a = i / 16 * 2 * math.pi - math.pi / 2
        back = (0.0 - i / 16) % 1.0
        b = max(0.0, 1 - back / 0.85) ** 2.2
        o.append(f'<circle cx="{cx + math.cos(a) * r:.1f}" cy="{cy + math.sin(a) * r:.1f}" r="{2.6 + 3.4 * b:.1f}" '
                 f'fill="{t["ring"]}" fill-opacity="{0.22 + 0.78 * b:.2f}"/>')
    o.append(f'<text x="{cx + 62}" y="{cy + 22}" font-size="64" fill="{t["text"]}" letter-spacing="-1">'
             f'<tspan font-weight="800">omni</tspan><tspan font-weight="300">boot</tspan></text>')
    return svg(560, 140, o)


SPECS = [("Release", RELEASE), ("DDR3", "1066 MHz"), ("Boots", "Linux from USB"), ("Updates", "from the stick"),
         ("Vendor drivers", "0 of 9"), ("Licence", "GPL-2.0")]


def specs(theme):
    t = THEMES[theme]
    x, h, o = 2, 34, []
    for i, (k, v) in enumerate(SPECS):
        kw, vw = 30 + textw(k, 12.5), 16 + textw(v, 12.5, "SemiBold")
        o.append(f'<rect x="{x:.0f}" y="2" width="{kw + vw:.0f}" height="{h - 4}" rx="{(h - 4) / 2}" fill="{t["card"]}" '
                 f'stroke="{t["edge"]}"/>')
        o.append(f'<circle cx="{x + 13:.0f}" cy="{h / 2}" r="3.2" fill="{ACCENT[i % 5]}"/>')
        o.append(f'<text x="{x + 22:.0f}" y="{h / 2 + 4.5}" font-size="12.5" fill="{t["dim"]}">{esc(k)}</text>')
        o.append(f'<text x="{x + kw:.0f}" y="{h / 2 + 4.5}" font-size="12.5" font-weight="600" fill="{t["text"]}">'
                 f'{esc(v)}</text>')
        x += kw + vw + 18
    return svg(x - 16, h, o)


def deepen(c, f=0.62):
    """The accent darkened, for small text on the light page."""
    r, g, b = (int(c[i:i + 2], 16) for i in (1, 3, 5))
    return f"#{int(r * f):02x}{int(g * f):02x}{int(b * f):02x}"


def node(o, t, x, y, w, h, title, sub, accent, eyebrow=None):
    o.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="16" fill="{t["card"]}" stroke="{t["edge"]}"/>')
    o.append(f'<rect x="{x}" y="{y + 16}" width="4" height="{h - 32}" rx="2" fill="{accent}"/>')
    dy = 8 if eyebrow else 0
    if eyebrow:
        o.append(f'<text x="{x + 20}" y="{y + 24}" font-size="11" font-weight="600" letter-spacing="0.6" '
                 f'fill="{deepen(accent) if t is THEMES["light"] else accent}">{esc(eyebrow.upper())}</text>')
    o.append(f'<text x="{x + 20}" y="{y + h / 2 - 3 + dy}" font-size="16" font-weight="700" fill="{t["text"]}">{esc(title)}</text>')
    o.append(f'<text x="{x + 20}" y="{y + h / 2 + 17 + dy}" font-size="12.5" fill="{t["dim"]}">{esc(sub)}</text>')


OUTCOMES = [  # condition on the stick, outcome, detail, accent
    ("vf320.boot: auto or trial", "Linux from the stick", "vmlinux.uImage + dtb.bin, display handed over live", ACCENT[3]),
    ("previous, or the active pair fails", "The fallback pair", "vmlinux.uImage.prev + dtb_prev.bin", ACCENT[4]),
    ("an update is staged", "Verify, flash, reboot", "loader, eromfs or firmware; newer versions only", ACCENT[2]),
    ("no stick, hcrtos, or a failed trial", "Flash firmware (Safe boot)", "the projector always has a way back", ACCENT[1]),
]


def flow(theme):
    t = THEMES[theme]
    w, h = 1200, 430
    o = [f'<defs><marker id="a" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto">'
         f'<path d="M0 0 L10 5 L0 10 z" fill="{t["line"]}"/></marker></defs>']
    chain = [("Power on", "Boot ROM", ACCENT[0]), ("DDR3 init", "your unit's boot header", ACCENT[0]),
             ("OmniBoot", "logo · chime · scans USB", ACCENT[0])]
    x, y, nw, nh = 10, 175, 190, 80
    for i, (ti, su, ac) in enumerate(chain):
        nx = x + i * (nw + 40)
        node(o, t, nx, y, nw, nh, ti, su, ac)
        if i:
            o.append(f'<line x1="{nx - 38}" y1="{y + nh / 2}" x2="{nx - 4}" y2="{y + nh / 2}" stroke="{t["line"]}" '
                     f'stroke-width="2" marker-end="url(#a)"/>')
    sx, sy = x + 2 * (nw + 40) + nw, y + nh / 2
    ox, ow, oh = 790, 400, 90
    for i, (cond, ti, su, ac) in enumerate(OUTCOMES):
        oy = 10 + i * 104
        ey = oy + oh / 2
        o.append(f'<path d="M{sx} {sy} C {sx + 90} {sy}, {ox - 110} {ey}, {ox - 4} {ey}" fill="none" stroke="{ac}" '
                 f'stroke-opacity="0.8" stroke-width="2" marker-end="url(#a)"/>')
        node(o, t, ox, oy, ow, oh, ti, su, ac, cond)
    return svg(w, h, o)


LIBS = ["libviddrv", "libviddrv_h264dec", "libauddrv", "libauddsp", "libusbdrv", "libusbdrv_msc", "liblnx",
        "libavsync", "libmipidrv"]


def cleanroom(theme):
    t = THEMES[theme]
    w = 1000
    o = [None,
         f'<text x="28" y="44" font-size="20" font-weight="700" fill="{t["text"]}">9 of 9 vendor driver archives replaced</text>',
         f'<text x="28" y="66" font-size="13" fill="{t["dim"]}">written from specifications and test vectors; '
         f'release {RELEASE} links none of HiChip\'s driver blobs</text>']
    x, y = 28, 92
    for i, lib in enumerate(LIBS):
        cw = 40 + textw(lib, 12.5)
        if x + cw > w - 24:
            x, y = 28, y + 34
        ac = ACCENT[i % 5]
        o.append(f'<rect x="{x:.0f}" y="{y}" width="{cw:.0f}" height="26" rx="13" fill="none" stroke="{ac}" stroke-opacity="0.8"/>')
        o.append(f'<path d="M{x + 12:.0f} {y + 13} l4 4 l8 -9" fill="none" stroke="{ac}" stroke-width="2.2" '
                 f'stroke-linecap="round" stroke-linejoin="round"/>')
        o.append(f'<text x="{x + 30:.0f}" y="{y + 17.5}" font-size="12.5" fill="{t["text"]}">{esc(lib)}</text>')
        x += cw + 10
    h = y + 26 + 24
    o[0] = f'<rect x="1" y="1" width="{w - 2}" height="{h - 2}" rx="18" fill="{t["card"]}" stroke="{t["edge"]}"/>'
    return svg(w, h, o)


def chime(theme):
    """The default chime's waveform (peak envelope of both channels), with its notes."""
    t = THEMES[theme]
    s = np.asarray(gl.chime_samples(), float)
    if s.ndim == 2:
        s = np.abs(s).max(axis=1)
    else:
        s = np.abs(s)
    n, w, h, mid = 600, 1000, 196, 112
    secs = len(s) / gl.PCM_RATE
    env = np.array([s[i * len(s) // n:(i + 1) * len(s) // n].max() for i in range(n)])
    env = env / env.max()
    pts = [(24 + (w - 48) * i / (n - 1), env[i]) for i in range(n)]
    top = " ".join(f"{x:.1f},{mid - 58 * v:.1f}" for x, v in pts)
    bot = " ".join(f"{x:.1f},{mid + 58 * v:.1f}" for x, v in reversed(pts))
    o = ['<defs><linearGradient id="g" x1="0" x2="1">' + "".join(
        f'<stop offset="{i / 4:.2f}" stop-color="{c}"/>' for i, c in enumerate(ACCENT)) + '</linearGradient></defs>',
         f'<line x1="24" y1="{mid}" x2="{w - 24}" y2="{mid}" stroke="{t["edge"]}"/>',
         f'<polygon points="{top} {bot}" fill="url(#g)" fill-opacity="0.85"/>']
    swell, chord = gl.CHIME_SWELLS[gl.CHIME_FIGURE]
    marks = [(1.0, swell[0]), (1.2, swell[1]), (1.7, swell[2]), (1.84, "chord " + " ".join(chord))]
    for k, (sec, label) in enumerate(marks):
        x = 24 + (w - 48) * sec / secs
        o.append(f'<line x1="{x:.1f}" y1="6" x2="{x:.1f}" y2="{h - 22}" stroke="{t["dim"]}" stroke-opacity="0.5" '
                 f'stroke-dasharray="3 4"/>')
        o.append(f'<text x="{x + 6:.1f}" y="{18 + 16 * (k % 2)}" font-size="12" fill="{t["dim"]}">'
                 f'{esc(label)}</text>')
    for sec in range(int(secs) + 1):
        x = 24 + (w - 48) * sec / secs
        o.append(f'<text x="{x:.1f}" y="{h - 4}" font-size="11" text-anchor="middle" fill="{t["dim"]}">{sec} s</text>')
    return svg(w, h, o)


# ---------------------------------------------------------------- the boot animation
STEPS = [("Preparing boot", 1.6), ("Checking USB", 1.2), ("Loading Linux", 1.6)]


def card(img, radius=22, pad=18):
    w, h = img.size
    m = Image.new("L", img.size, 0)
    ImageDraw.Draw(m).rounded_rectangle((0, 0, w - 1, h - 1), radius, fill=255)
    shot = img.convert("RGBA")
    shot.putalpha(m)
    out = Image.new("RGBA", (w + 2 * pad, h + 2 * pad), (0, 0, 0, 0))
    sh = Image.new("RGBA", out.size, (0, 0, 0, 0))
    ImageDraw.Draw(sh).rounded_rectangle((pad, pad + 6, pad + w, pad + h + 6), radius, fill=(0, 0, 0, 90))
    out.alpha_composite(sh.filter(ImageFilter.GaussianBlur(9)))
    out.alpha_composite(shot, (pad, pad))
    ImageDraw.Draw(out).rounded_rectangle((pad, pad, pad + w - 1, pad + h - 1), radius, outline=(150, 146, 160, 90), width=2)
    return out


def boot_animation(path):
    bg, vig = gl.make_background(), gl.vignette(0.85, 0.55)
    frames, t = [], 0.0
    for k, (status, dur) in enumerate(STEPS):
        text = gl.make_text_layer(0, "DDR3-1066", "", "", f"OmniBoot {RELEASE}", "LuxMIPS", status)
        for i in range(int(dur * gl.FPS)):
            # no fade-in: the first frame is what a still preview shows
            frames.append(gl.render_logo_frame(bg, vig, text, t, fade_val=1.0, spin_rot_speed=1.0))
            t += 1 / gl.FPS
    last = frames[-1]
    for i in range(gl.FADEOUT_NFR):
        a = (i + 1) / gl.FADEOUT_NFR
        frames.append(Image.alpha_composite(last, Image.new("RGBA", last.size, (0, 0, 0, int(255 * a * a * (3 - 2 * a))))))
    frames += [frames[-1]] * 8
    with tempfile.TemporaryDirectory() as d:
        names = []
        for i, f in enumerate(frames):
            p = os.path.join(d, f"{i:04d}.png")
            card(f.convert("RGB").resize((960, 540), Image.LANCZOS)).save(p)
            names.append(p)
        # every frame a key frame: lossy frames blended onto the previous one drift into blocks and
        # ghosts (a key frame every 2-4 frames still left rectangles around the moving glow)
        subprocess.run(["img2webp", "-loop", "0", "-kmin", "0", "-kmax", "1", "-lossy", "-q", "72", "-m", "6", "-d", str(1000 // gl.FPS),
                        *names, "-o", str(path)], check=True, stdout=subprocess.DEVNULL)


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for theme in THEMES:
        for name, fn in (("logo", logo), ("specs", specs), ("flow", flow), ("cleanroom", cleanroom), ("chime", chime)):
            (out / f"{name}-{theme}.svg").write_text(fn(theme))
    boot_animation(out / "boot.webp")


if __name__ == "__main__":
    main()
