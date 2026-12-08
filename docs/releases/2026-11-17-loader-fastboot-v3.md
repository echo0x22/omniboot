# OmniBoot fastboot v3 = 2611171201 (2026-11-17): logo's last frame stays on at hand-off

**Status: host-built and host-verified. NOT flashed, never run.** Base: the installed 2611171200
(`../2026-11-17-loader-fastboot/`). Everything else is unchanged (quiet chime following
`vf320.chime`, update screen, fast scan, `vf320.loader`, HCRTOS path). Patches: `src/*.patch`.

| File | sha256 |
|---|---|
| `HCFOTA-boot-fastboot-ddr1200-v3.bin` (version **2611171201**, DDR3-1200) | `9421e58cc61316070d3c09dafe3c63e6e3ecf8df8c9be50eab0f3badf918265b` |
| `bootloader-region-1200.bin` (CH341A-ready) | `364be2bcab3e93369c5bda32dc88a5c6220fa6182928d48215eb4ae1e0dd0e5d` |

## Change: no fade to black

1. Kernel loaded: cut the logo loop at the next frame, wait 60 ms for that frame to reach the plane.
   The 0.72 s fade-out clip is gone.
2. `showlogo_shutdown_for_linux`, while the decoder still holds that frame:
   - check that the plane is on, in tile mode 1, 1280×720, stride 80, with sane addresses;
   - read the frame it scans (active Y `0x964`, C `0x16c`) through KSEG1;
   - 2×2-average it to 640×360 and dim it to 45 % (Y → 16 + (Y−16)·115/256, CbCr towards 128 by
     the same factor);
   - write it into the menu's buffers: Y `0x04B01000`, CbCr `0x04B3D000`, coefficients `0x04B00000`.

   The plane scans the decoder's vertically flipped scaler copy (already in panel order), so the
   straight copy is bottom-up exactly like luxmenu's `plane_put_y/c`. Then `vp_show` points the
   plane at the copy.
3. The decoder is released (same calls as 2611171200) and `vp_show` runs once more, in case the
   release closed MAIN. The plane stays on into Linux.
4. If any check fails, the buffers stay black: the same behaviour as 2611171200.

**UART:**
- `VF320: Linux handoff: video plane ON, dimmed logo frame 640x360 …` (or `black`);
- `… handoff for Linux done (DIS kept on), ctrl=…`.

**Geometry:** it is the logo's own last frame, unscaled in position (the plane shows 640×360 at full
screen). So the lens and spectrum appear exactly where the logo clip draws them. Whether that matches
the menu's lens at (640,262), r = 74, depends on the clip in eromfs, not on the loader.

**Timing:**
- the fade (0.72 s) is replaced by 60 ms of wait plus the copy (~350k uncached word reads, an
  estimated 30–60 ms);
- expected handoff ≈ 0.6 s earlier than 2611171200's 9.19 s after `reboot`.

**Possible artefact:** between the decoder release (which may close MAIN) and the second `vp_show`,
the panel can show black for about one frame. If that blink is visible, the next step is to release
the decoder with `closevp = 0`.

## Verification

**Host test (bit-exact):** the capture function, taken verbatim from `showlogo.c`, was run on a host
buffer against a synthetic tiled 1280×720 frame. De-tiling its output and comparing it with an
independent reference (2×2 average + the same dimming) gave **0 mismatches** over all 640×360 luma
and 640×180 chroma bytes.

**`verification.json`, 13 checks (`src/package_v3.py`):**
- the installed 1200 region carries the vendor 1200 blob (CRC `27a9745a`);
- entry unchanged; the prefix differs from the installed region only in the size word;
- header and payload CRCs; version 2611171201 > 2611171200;
- one enabled entry (0x0, 0x80000), whose payload equals the region;
- vs dump1's package only CRCs, version and boot payload differ.

**Symbols vs 2611171200:**
- `showlogo_shutdown_for_linux` 588 → 1400 (capture inlined);
- `try_boot_hclinux_from_usb` 4552 → 4532 (no fade call);
- `app_main` 960 → 1008 (inlining);
- added `showlogo_handoff_plane_show`, `vf_ho_toff`.

**Memory:**
- decompressed image ends `0x827f7204`: **36,348 B** below the running decompressor at `0x82800000`
  (was 37,692 B);
- 49,168 B free in the boot region.

The `vf320.loader` line now reads `OmniBoot 2611171201 · DDR3-1200`.
