# OmniBoot 2611171204 (2026-11-17): DDR3-1066, update screen fixed (1:1), update-screen preview

**Status: host-built and host-verified. NOT flashed, never run.** Base: 2611171203 (`../2026-11-17-loader-fastboot-v5-ddr1066`),
which is unchanged apart from the update screen. Patches against it: `src/*.patch`.

| File | sha256 |
|---|---|
| `HCFOTA-boot-fastboot-ddr1066-v6.bin` (version **2611171204**, DDR3-1066) | `77c8da311d6a5dbc254c2eecd0e19e84643eb59bbc6097db5c2c8cca6916263d` |
| `bootloader-region-1066.bin` (CH341A-ready) | `cf022cf1a3892215fd8428b339a29f4c2ff8e6ed991bc62683df490f589213ab` |

## Why the update screen was "too stretched, past the edges"

The update screen is drawn on the **OSD (GMA layer, `/dev/fb0`)**, a 1280×720 ARGB canvas.

- **The bug.** `init_progress_bar()` (the vendor template, marked "to do later...") sets the GMA
  scaler from the DT node `/hcrtos/boot-fb0`: `scale = <1280 720 1920 1080>`.
  - The UART log of every stick update shows it: `scale_param(1280, 720, 1920, 1080,)`
    (`images/releases/2026-11-16-boot-chime-amber/stickfota-r2/uart-fota-C-boot.log`).
- **What the wall shows.** The screen is 1280×720 (panel timing 1280×720@60, logo plane window
  0..1279 × 0..719). So the OSD came out **1.5×** from the top-left corner, and only the canvas
  area x 0..853, y 240..719 was visible:
  - the wordmark was cut at the top;
  - the bar and status line were shifted right and ran off the right edge.
  - See `render/guide_v1203_progress37.png`.
- **The vendor's own UIs never use that DT value.**
  - `liblvgl` `fbdev.c` uses it only with a `scale-enable` property, which this DT lacks.
  - `osdlogo.c` and `tv_sys.c` scale to the DIS screen area. The vendor app logged that area as
    `h_mul: 1280, v_mul:720` on this unit
    (`uart_captures/boot_capture_20260626_211835_115200_confirm.txt`).
- **Linux had the same bug and fixed it** in its fb node: `scale = <1280 720 1280 720>`, with the
  comment "fixes the old 1.5x upscale crop".
- **Not the cause:** `disp_rect`/zoom (0,0,0,0) and the "VC TV_LINE_800X480_60" format (the
  capture block, not the panel).

The July/dump1 loader had the same 1.5× scale. Its bar was a full-width fill, so the overflow never
showed.

## Changes

1. **OSD scaled 1:1** (`vf_fit_scale()`). `h_div = h_mul = xres`, `v_div = v_mul = yres`, the DT
   value is ignored. The DIS screen area is read and logged only, as evidence:
   `VF320 update UI: osd 1280x720 1:1 (DT scale ignored), DIS screen WxH`.
2. **OSD switched off** when the boot goes on after the update screen ("failed" / "already
   installed" / preview).
   - The screen is cleared to transparent, then `FBIOBLANK FB_BLANK_NORMAL`.
   - This is the normal-boot state: `boot-fb0` has no `default-on`, so the GMA is off at probe.
   - It keeps the GMA from scanning a loader heap buffer after `bootm`, before Linux's fb probe.
3. **`VFBOOT:/vf320.preview-update`** (one-shot; the loader deletes the marker first).
   - During the stick scan, the update screen comes up over the boot logo for ~5 s: the real
     setup, scale and drawing code, the bar running to 100 % ("Updating · do not power off"),
     then "Update complete · restarting".
   - Then the OSD is cleared and switched off, the scan gets a fresh 5 s window, and the boot
     continues normally (logo, chime, handoff, Linux).
   - Nothing is flashed. Skipped if an update already owns the screen.
   - UART: `VF320: /media/sda1/vf320.preview-update -> update screen preview, 5000 ms, nothing flashed`
     … `VF320 update UI: preview done`.

## Device check after flashing

A real update's screen is drawn by the loader **installed at that time**, so the 2611171204
flash itself still shows 2611171203's 1.5× screen.

1. On Linux:
   ```sh
   touch /mnt/vfboot/vf320.preview-update && sync
   ```
   Do it together with `vf-boot fota … --reboot`. 2611171203 ignores the marker and flashes;
   2611171204 then shows the preview on the boot after the reset and deletes the marker.
2. Expected: the screen as in `render/guide_v1204_progress37.png`.
   - Centred, about 1/3 of the screen high; content box x 360..936, y 218..441 (≥ 218 px from
     every edge).
   - UART: `osd 1280x720 1:1`.

## Verification

**Host render (`src/render_update_ui.c`)** uses the exact loader drawing code. It models:
- the GMA scaler from the top-left (`sx = x·h_div/h_mul`, as in `hc16xx_fb.c`);
- the clip to the 1280×720 output;
- the panel's row flip.

All 6 states (start, 37 %, 86 %, done, failed, same):
- at 1:1, content lies inside the 5 % safe area (64..1215 × 36..683); the tightest margin is 218 px;
- the exit status fails on any violation;
- `render/sheet_v1203_vs_v1204.png` compares each state on the wall, 1203 against 1204.

**`verification.json`, 16 checks:**
- **DDR blob:** the init area is byte-identical to the vendor 1066 blob, CRC `b7349d2c`.
- **Prefix:**
  - vs 2611171203's region and vs dump1: only the size word differs;
  - entry 0xa2800000.
- **Package:**
  - header and payload CRCs; version 2611171204 > 2611171203;
  - one enabled entry at 0x0 (0x80000) whose payload equals the region;
  - vs dump1's package only CRCs, version and boot payload differ.

**Symbols vs 2611171203:**
- changed: `init_progress_bar` 2120 → 2272, `try_boot_hclinux_from_usb` 4544 → 4692;
- inlining shifts in `upgrade_progress_exit`, `upgrade_progress_report`, `vf_anim_task`;
- added: `upgrade_progress_preview`, `vf_osd_off`, plus out-of-lined `exit_progress_bar`,
  `vf_ui_clear_transparent`, `vf_ui_draw_progress`.

**Memory:** the decompressed image ends `0x827f7c24`, **33,756 B** below the running decompressor;
the boot region has 47,568 B free. The build has 0 warnings.
