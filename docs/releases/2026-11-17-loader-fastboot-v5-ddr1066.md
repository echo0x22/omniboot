# OmniBoot 2611171203 (2026-11-17): DDR3-1066, chime fade instead of chime wait, smooth hand-off

**Status: host-built and host-verified. NOT flashed, never run.** Base: 2611171202 (installed). Patches
against it: `src/*.patch`.

| File | sha256 |
|---|---|
| `HCFOTA-boot-fastboot-ddr1066-v5.bin` (version **2611171203**, DDR3-1066) | `2b38905d6eb2a641f8c9ec5ac47258f333e65a1f84e6f2dfb98445bdf13765b4` |
| `bootloader-region-1066.bin` (CH341A-ready) | `35f33c572545ec5052f4ca676273bd0e5945231d25f22940612fb9f4f734dcad` |

## Changes

1. **No chime wait.** The 2611171202 boot spent 3.3 s in `showlogo_chime_wait(3500)` with the logo
   frozen.
   - A playing chime now gets at least 0.6 s; the logo keeps *animating* meanwhile, capped at 1 s.
   - The chime then fades out with a smoothstep gain over 280 ms and ends there. No click: the gain
     is applied per sample, plus the existing 10 ms tail fade.
   - Muted: no wait at all.
   - When the chime plays, its amp bring-up already sends the backlight frame (C6=1), so the
     separate backlight frames (0.6 s) only run when muted. The chime starts ~0.6 s earlier.
2. **Geometry.** The hand-off copy is shown in the **live window of the logo plane** (`0x180`/`0x184`,
   the window the logo really used), no longer a fixed 1280×720.
   - Capture is skipped (→ black) if the plane has a crop (`0x174 ≠ 0`).
   - UART logs the full logo-plane geometry once:
     `VF320: handoff geometry: ctrl=… src=… stride=… crop=… win x=… y=… scale … init …`.
   - From 2611171202's log: `disp_rect` 0,0,0,0 (no zoom) and a 1280×720 source, so the window is
     expected to be full screen. If a stretch is still visible, compare the menu's own window
     against this line; the menu can also read `0x180/0x184` from the adopted plane.
   - "VC TV_LINE_800X480_60" is the video-capture block's format, not the panel or the plane.
3. **Smooth hand-off.**
   - Cut the logo → 60 ms → copy the frame at **full brightness** (identical to what is on screen)
     → point the plane at the copy.
   - Release the decoder → show again (any blink happens on an identical picture).
   - Dim the copy **in place in 8 steps** (×232/256 each = 45 % total, ~35 ms apart, ~280 ms),
     overlapping the chime fade.
   - Let the chime end, drain, `bootm`.

## Expected timing

The 2611171202 log, relative: stick found → kernel loaded 0.3 s; the chime starts ~0.3 s later
without the backlight pre-step.
- **Chime on:** handoff ≈ found + 1.2 s (0.6 s of chime) + 0.06 + copy + 0.28 s ramp. That is
  ≈ found + 1.6 s, versus found + 3.9 s in 2611171202.
- **Muted:** ≈ found + 0.3 + 0.06 + copy + 0.28 ≈ found + 0.7 s.

## Verification

**Host test (bit-exact):** capture plus 8-step ramp, taken verbatim from `showlogo.c`, run on a
synthetic tiled 1280×720 frame with the live register values. **0 mismatches** against an
independent reference (2×2 average, then 8 × (×232/256)) over all Y and CbCr bytes; window detected
0,0 1280×720.

**`verification.json`, 15 checks:**
- **DDR blob:** the init area 0x100..0x3000 is byte-identical to the vendor 1066 blob, CRC
  `b7349d2c` → `vf320.loader` = `OmniBoot 2611171203 · DDR3-1066`.
- **Header:** prefix = golden = dump1 apart from the size word; vs the 1200 region exactly the
  DDR-differing bytes.
- **Package:**
  - header and payload CRCs; version 2611171203 > 2611171202;
  - one enabled entry at 0x0 (0x80000) whose payload equals the region;
  - vs dump1's package only CRCs, version and boot payload differ.

**Symbols vs 2611171202:**
- changed: `showlogo_handoff_plane_show` 348 → 704 (live window), `showlogo_play_pcm_chime`
  3016 → 3268 (fade), `showlogo_shutdown_for_linux` 1400 → 1868 (copy/ramp/order),
  `try_boot_hclinux_from_usb` 4532 → 4544;
- added: `showlogo_chime_fade_out` + state variables.

**Memory:** the decompressed image ends `0x827f77c4`, **34,876 B** below the running decompressor; the
boot region has 47,792 B free.
