# OmniBoot "fastboot" 2611171200 (2026-11-17): faster boot to Linux, video plane hand-off, loader name

**Status: host-built and host-verified. NOT flashed, never run.**

| File | sha256 |
|---|---|
| `HCFOTA-boot-fastboot-ddr1200.bin` (version **2611171200**) | `885b393ecc3f6d5d3b6e5892ed733882dbd08b4fe998154de6676868e0f2e9cd` |
| `bootloader-region-1200.bin` (flash 0x0–0x80000, CH341A-ready) | `dc0346a190230a595a87f80efe976a7ec7b884485de535953985a1a1ce2458d0` |

- **Base:** the installed 2611171102 (quiet chime + update screen, DDR3-1200 from
  `images/releases/2026-11-17-loader-quiet-update/bootloader-region-1200.bin`). The prefix of that
  booted region is reused; only the hcboot size word changes.
- **Patches against it:** `src/main.c.patch`, `src/showlogo.c.patch`, `src/showlogo.h.patch`.
- **Unchanged and kept:** the chime following `vf320.chime`, the update screen, and the HCRTOS path.
- **Flash:** `scripts/vf320sh.py --ssh <ip> --fota HCFOTA-boot-fastboot-ddr1200.bin`.
- **Rollback:** CH341A with the 2611171102 region (`../2026-11-17-loader-quiet-update/bootloader-region-1200.bin`).

## Boot sequence (`timeline.png`)

**Measured before:**
- `boot_loop.264` plays blocking: 3 s (6.39 → 9.38).
- The scan always runs its full 4 s, then `status_loop_stop` waits for the clip to end (→ 15.38).
- Backlight frames: 0.6 s.
- `loading_linux` clip, 3 s, played *before* the kernel loads.
- 0.9 s fade, handoff at **20.20 s** (after `reboot`).

**Now:**
1. `bootup_show_bootmedia` starts `boot_loop.264` as a looping animation on its own task and returns
   at once.
2. `try_boot_hclinux_from_usb` scans in parallel. The `checking USB` clip is not started while the
   logo loops.
3. **The scan breaks as soon as the stick is found**, but not before **1 s** after the scan started,
   so the UART `hcrtos` override still has a window. The no-stick timeout is 5 s (only the HCRTOS
   path waits that long; it still saves ~3 s over before).
4. Found:
   - `vf320.loader` is stamped (see below);
   - the chime decision (`vf320.chime`) is read on the main task, which owns the stick;
   - then **one side task** sends the AC6955F backlight frames and plays the chime (same UART,
     so serial).
5. DTB + optional AVP + kernel load while the logo keeps looping (~0.3 s from the stick).
6. Kernel loaded → **cut the logo at the next frame** (`s_feed_abort`; no waiting for the clip end)
   → `boot_fadeout.264` (0.72 s, logo background to black).
7. If a chime is playing, wait for it (max 3.5 s); muted means no wait.
8. `showlogo_shutdown_for_linux`: release the decoder and the DIS backup frame, then **leave the video
   plane ON with a black frame** (below) → `bootm`.

**Expected:** handoff ≈ **8.5 s after `reboot`** when muted (stick mounted at 6.70 s; the time before
6.4 s is ROM, DDR, USB enumeration, LCD init and is unchanged). From a cold power-on, where the ~3.4 s
of Linux shutdown are absent, that is ≈ **5–6 s**. With the chime on, the handoff waits for it:
≈ 11.5 s after `reboot`. To always hand off early, drop the `showlogo_chime_wait(3500)` line in
`main.c`; the chime is then cut at handoff.

## Hand-off frame (what the menu adopts)

As agreed with the luxmenud intro:
- `0x18808190` bit 21 set, `0x18808164 = 0x04B01000`;
- CbCr at `0x04B3D000`, scaler table (vplane_coef, 1792 B) at `0x04B00000`;
- 640×360 tile mode 1, window 1280×720;
- the register sequence is exactly `vp_show()` from `luxmips/src/luxcast/vplane.h`.

**Content: plain black**: Y = 16 (245760 B), CbCr = 128 (122880 B), written through KSEG1. The visible
sequence is logo → 0.72 s fade to black → (plane stays on, black) → Linux; the menu dissolves from
it. The graphics (OSD) layer is off at this point (gma_ctl 0, as before), or fully transparent if the
update screen ran.

**Memory:** the buffers lie above Linux's mem=71M (Linux RAM ends at `0x04700000`) and inside the
loader's `kshm` MMZ (`0x046D6270`–`0x04BA2C70`, loader DTB). That zone is idle once the decoder is
released, so the fill is the last thing before `bootm`. UART line:
`VF320: Linux handoff: video plane ON, black 640x360 Y@0x04b01000 …`.

**Kernel check (open question):** the Linux `hc16xx-fb` driver (`drivers/video/fbdev/hc16xx-fb/hcfb.c`)
writes only GMA registers (`0x300`–`0x3b8`). It never touches the video-plane block (`0x100`–`0x1ff`)
and does no display-engine reset. The DE clock stays on (the console on the same engine works). So the
plane survives the kernel boot; **no kernel change is needed**.

## Loader name

At every Linux boot the loader writes `VFBOOT:/vf320.loader`: `OmniBoot 2611171200 · DDR3-1200`,
rewritten only when it differs.
- **Version:** a compile-time constant equal to this package's version.
- **DDR speed:** read back from the boot partition. A CRC32 of its DDR init area (0x100..0x3000) is
  compared against the vendor `hc16xx_ddr3_128M_{600,800,1066,1200,1333,1600}MHz.abs`, so a
  repackaged region never mislabels itself.

**Linux** (`linux/`, not installed):
- `vf-boot loader` copies the line to `/etc/luxmips/loader` when it changed. 14 host tests:
  `linux/test_vf_boot.py`, which also covers `chime`.
- Hook `linux/51-loader.sh` for `/etc/lux.d/`; it runs before the menu (57).
- `vf-boot` and `luxvol` here are the same as in the quiet-update release, plus `loader`.

## Verification (`verification.json`, 13 checks, `tools/package_v2.py`)

- **Region and package:**
  - the installed 1200 region carries the vendor 1200 blob (DDR CRC `27a9745a` = the loader's
    signature);
  - entry unchanged; prefix vs the installed region differs only in the size word;
  - header and payload CRCs; version 2611171200 > 2611171102;
  - one enabled entry (0x0, 0x80000); payload equals the region;
  - vs dump1's package only CRCs, version and boot payload differ.
- **Symbols vs the installed 2611171102 build:**
  - changed: `app_main`, `try_boot_hclinux_from_usb` (incl. the inlined loader stamp),
    `showlogo_raw_h264_feed_access_units`, `showlogo_status_loop_stop`,
    `showlogo_shutdown_for_linux`;
  - added: `showlogo_chime_prepare`, `showlogo_chime_async_prepared`, `showlogo_chime_pre_task`,
    `showlogo_chime_wait`, `showlogo_status_loop_running`, `vplane_coef` (+ compiler renames).
- **Memory:**

  | | 2611171102 | this build |
  |---|---|---|
  | decompressed image ends at | | `0x827f6cc4` |
  | margin below the decompressor at `0x82800000` | 41,244 B | **37,692 B** |
  | free space in the boot region | | 49,296 B |

## Not verified (needs the device)

- Real timings.
- The black plane surviving into the menu.
- The `vf320.loader` write on the stick (the loader's FAT write path is the one used for the fota
  markers).
- The chime wait.
