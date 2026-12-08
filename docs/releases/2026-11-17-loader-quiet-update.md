# Loader "quiet-update" (2026-11-17): quieter chime that follows the system volume, new update screen

**Status: host-built and host-verified. NOT flashed, never run.** Base: the installed loader dump1
(HCFOTA `2611162200`, `images/releases/2026-11-16-boot-chime-amber/dump1/`). Its as-built sources
equal the shared SDK sources, and the shared SDK was not modified: the changes were overlaid in an
isolated SDK copy (`tools/build-loader.sh`, `scratchpad/loader-20261117/build/`).

| File | Version | sha256 |
|---|---|---|
| `HCFOTA-boot-quiet-update-ddr1066.bin` | 2611171100 | `060bd8b889216c984f4b6c2eb61d0e05293838f5de382ba8d925d7ec9a3837fb` |
| `HCFOTA-boot-quiet-update-ddr1333.bin` | 2611171101 | `1e367f908fc5d0ced597247ba85e244dbffb51120633cc5df5fb58f425f88858` |
| `bootloader-region-1066.bin` (flash 0x0–0x80000, CH341A-ready) | | `fc45f0e55bbf90c3c5dedf02c40e5fcce5d81e1ff2d7f24a233aa734fc7b4dfa` |
| `bootloader-region-1333.bin` | | `eebd29c8d8ce58bd7b1eb4e59f0058c259d97b7df02810eb3015a612ce6abf69` |

Both packages carry the same loader. They differ only in the 23 DDR3 timing bytes (1066 = the
golden/dump1 blob, 1333 = `hc16xx_ddr3_128M_1333MHz.abs`, same positions as
`images/releases/2026-11-17-ddr1333/`).

**Version order:** if 1066 (…1100) is flashed first, 1333 (…1101) can still follow; the reverse needs
a rebuild with a newer version (payload unchanged, `build_hcfota_from_template.py`). Flash with
`scripts/vf320sh.py --ssh <ip> --fota <package>` (`docs/upgrade/STICK_FOTA_2026-11-16.md`).
Rollback: `images/releases/2026-11-16-boot-chime-amber/dump1/bootloader-region-0x0-0x80000.bin`
(CH341A at flash 0x0).

**Note:** the update screen shown while flashing *this* package is drawn by the installed dump1. The
new screen appears on the next update after this one.

## 1. Chime

- **Default is 8 dB quieter:** peak 2300 → **916** (`cmd/showlogo.c`).
- **It follows the Linux system volume.** Before any chime starts, the loader reads `vf320.chime` from
  the stick (`/media/sda1…` in the loader, `VFBOOT:/vf320.chime` in Linux):
  - `mute` or level `0`: no chime, and the amp is not touched at all;
  - a luxvol level 1..30: `peak = 916 · 10^((dB[L] − dB[16]) / 20)`, using luxvol's own dB table and
    anchored at its default level 16;
  - capped at the old 2300, never louder than before: levels 15 → 671, 16 → 916, 17 → 1264,
    18 → 1745, ≥ 19 → 2300; levels ≤ 8 are practically silent;
  - missing or malformed file: 916.
- **Timing (no trade-off needed):** every chime starts when the stick is already mounted.
  - Linux path: `main.c` plays the chime after the 4 s USB scan has found the stick
    (`try_boot_hclinux_from_usb`, "into-OS chime").
  - HCRTOS path: `bootup_hcrtos` runs after that scan.
  - Legacy `HCFOTA.bin` update-done chime: runs from the stick's mount notifier.

  The file is read on the caller's task before the chime task starts, so no stick I/O races the
  kernel load.
- **Linux side** (`linux/`, ready to install, not installed):
  - `vf-boot chime [LEVEL|mute|default]` writes `vf320.chime` atomically (tmp, sync, mv, sync,
    readback), and only when the value changes. `vf-boot status` now also prints `chime=…`.
    13 host tests: `linux/test_vf_boot.py`, i.e. the existing suite plus 5 for `chime`.
  - `luxvol`: the CLI (`luxvol N|±N|mute|unmute`) syncs at once. The daemon syncs 3 s after the last
    VOL/MUTE key, and every 30 s re-reads the state file and syncs if it changed, which catches games
    changing the volume through `luxvol.h`. New `luxvol --chime-sync`. Static MIPS binary
    `linux/luxvol` (sha256 `6e5412da…5fa7`), source `linux/luxvol.c`, patch `linux/luxvol.patch`.
    `luxvol.h` is unchanged.
  - Install: copy `linux/vf-boot` and `linux/luxvol` to `/usr/local/bin/`, then restart the daemon
    (`pidof luxvol`, kill, `setsid /usr/local/bin/luxvol --daemon &`) or reboot.
  - **Heads-up:** the volume is muted tonight (`/var/lib/luxmips/volume` = `15 1`). Right after the
    install the stick gets `vf320.chime` = `mute`, so the next boots are silent until the user
    unmutes. At level 15 the chime would be peak 671, about 10.7 dB below today's 2300.
- **Linux's own intro already follows luxvol.** `rcS` runs `/etc/lux.d` in order:
  - `54-audio.sh` loads snd-vf320 and runs `luxvol --apply` synchronously;
  - then `55-splash.sh` plays `intro.wav` via `vf-play` without `-v`, so the level is the driver
    `peak` plus the ALSA volume luxvol just set;
  - mute = ALSA volume 0 = a silent intro. Nothing to change.

## 2. Update screen

**Old (dump1):** `render/old_progress37.png`, i.e. the July code compiled verbatim and shown the way
the panel shows it.
- The text is **mirrored left-right** and the bar fills from the right. The DT has `rotate = 180` *and*
  `h_flip = 1`. The vendor rule (liblvgl `hc-porting/fbdev.c:1710`) makes rotate=180 toggle both
  flips, which nets out to a vertical flip only (the same as Linux, see luxvol's `719 - y`). The July
  code mirrored both axes.
- Blocky 5×7 pixel font.
- Black screen until hcfota's first progress event (it re-reads the whole package first).
- No result: success resets after 200 ms; failure leaves a frozen bar over the boot.

**New:** `render/new_*.png`, `render/sheet.png`, `render/old-vs-new.png`.
- **Look:** the boot splash's warm glow on plane black, with ordered dithering so the dark gradient
  has no bands. Then the "VF320" wordmark in Ink, "Updating · do not power off" in Lux, a 4 px capsule
  bar (Amber → Lux) with a soft glowing head, and tabular percent digits in Dim.
- **Text:** pre-rendered Inter (the splash font) as 4-bit RLE masks, 12.5 KB in total
  (`tools/gen_update_art.py` → `src/vf320_update_art.h`).
- **Progress:** hcfota reports only every ~12 %. A small task (40 ms) eases the bar towards the last
  real report and sweeps a sheen over the fill; it never shows more than was reported.
- **Screen comes up immediately:** `vf320_stick_fota` calls `upgrade_progress_begin()` right after the
  AV shutdown.
- **Results:**
  - "Update complete · restarting" (1.5 s, then reset);
  - "Update failed · starting the current system" with the error code (4 s, then the plane goes
    transparent and the boot animation shows again);
  - "Already installed · nothing changed" (version refused, 2.5 s).
- **Legacy `HCFOTA.bin` path:** shows the result before its chime. It stays lazily initialised, so a
  stale `HCFOTA.bin` refused by version adds no pause to every boot.
- **Robustness:**
  - integer only;
  - draws only for rotate 0/180 at 1280×720×32, otherwise the vendor bar;
  - falls back to drawing in the callback if the task cannot be created;
  - the task is stopped (≤ 0.5 s) before the result is drawn;
  - UART logs `VF320 update UI: rotate=… h_flip=… -> fx=… fy=…`.
- **Code:** `src/vf320_update_ui.c` (drawing core, shared with the host renderer
  `tools/render_update_ui.c`), glue in `src/upgrade_progress.c.as-built`.

## 3. Verification (`verification.json`, 29 checks, `tools/package_release.py`)

- **DDR blobs:** the vendor 1066/1333 `.abs` differ in exactly the 23 documented bytes.
- **Regions:** = golden prefix + `hcboot.bin` + 0xFF.
  - vs dump1's region, the prefix differs **only in the size word at 0x20**; the entry is unchanged
    (0xa2800000);
  - 1333 = 1066 + exactly the 23 DDR bytes;
  - vs tonight's ddr1333 region, the prefix differs only in the size word.
- **Packages:**
  - header CRC (what the loader and `vf-boot fota` check) and payload CRC verified;
  - versions > 2611170500; no compression; version check on; persistentmem kept;
  - exactly one enabled entry (flash 0x0, 0x80000 bytes, erase 0x80000), whose payload equals the
    region;
  - same entry table and length as dump1's package; byte diff vs dump1's package limited to the
    CRCs, the version and the boot payload.
- **Symbols vs dump1** (sizes, addresses ignored):
  - changed: `init_progress_bar`, `fill_progress_bar`, `upgrade_progress_exit`,
    `upgrade_progress_report`, `showlogo_chime_blocking`, `showlogo_start_pcm_chime`,
    `showlogo_play_pcm_chime`, `usb_mmc_upgrade_entry`, `vf320_stick_fota`;
  - removed: the July UI (`vf320_blit`, `vf320_glyphs`, …);
  - added: `vf_*`, `ART_*`, `showlogo_chime_choose_peak`, `vf320_chime_level_peak`,
    `upgrade_progress_begin`, `upgrade_progress_show_result`, `strtol`;
  - everything else is renumbered statics of the same size.
- **Memory layout** (the decompressed loader must end below the running decompressor at
  `0x82800000`, which the linker does not check):

  | | dump1 | new |
  |---|---|---|
  | decompressed image ends at | | `0x827f5ee4` |
  | margin below `0x82800000` | 56,796 B | **41,244 B** |
  | free space in the boot region | 57,392 B | 50,192 B |

- **Host tests:**
  - the UI core compiles `-Wall -Wextra -Werror` and runs clean under ASan/UBSan;
  - the `vf320.chime` parser passes 13 cases (missing, mute, 0, 15, 16, 19, 30, 31, -3, junk,
    CRLF, …);
  - the luxvol `chime_sync` test runs against a fake `vf-boot` (only on change, retry after failure);
  - `vf-boot`: 13 tests.
- **Loader build:** 0 undefined symbols, SPO/I2SO registration verified (`build/manifest.json`).

## Not verified (needs the device)

- The new update screen on the real panel. The flip rule is derived from the vendor code and the
  Linux framebuffer; the UART line above confirms what was used.
- Animation smoothness while SPI flash is written.
- The chime level by ear.

## Added later (2026-11-17 01:20)
- `HCFOTA-boot-quiet-update-ddr1200.bin` (version 2611171102): the 1066 region with the whole vendor
  `hc16xx_ddr3_128M_1200MHz.abs` swapped in (bytes 0x00-0x20 and 0x80-0x3000 of the blob; our boot
  header 0x20-0x80 kept). NOTE: the vendor 1200/600 blobs are a different ddrinit build (~7 KB of
  code differs from the 1066/1333 ones), untested on this board. Region: `bootloader-region-1200.bin`.
- `HCFOTA-boot-quiet-update-ddr1066-after1200.bin` (version 2611171103): the 1066 package re-versioned
  so it can be flashed after the 1200 one.
