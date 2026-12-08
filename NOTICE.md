# Notice

## Whose files these are

`FILES.tsv` lists every file under `source/`, `overlay/` and `tests/libfdt/` with its origin.

- **95 files come from HiChip's SDK** (release `hclinux-2024.02.y.2`, the repositories and
  commits named in `FILES.tsv`). 77 are unchanged; 18 contain our changes.
  - 40 of them carry a licence statement of their upstream authors, and keep it. Among them:
    five U-Boot files under `GPL-2.0+` (`source/common/image.c`, `source/include/image.h`,
    `bootm.h`, `bootstage.h`, `display_options.h`), the LZO decompressor and the MIPS boot
    code taken from Linux (GPL), zlib's inflate (zlib licence), the LZMA SDK (public
    domain), libfdt (GPL or BSD).
  - **55 carry no licence statement of their own.** They are HiChip's code, small build
    files, or code whose header is missing: `source/common/bootm.c`, `bootm_os.c` and
    `image-fdt.c` have no header but the structure and function names of U-Boot's files of
    the same names.
- **The device tree** (`overlay/board/.../hc16xx-db-d3100-v10.dts`) was read out of the
  factory loader of a retail VF320 projector, decompiled, and changed by us.
- **Six files are ours alone** (`vf320_*` in `source/`, `onlyspi.c` in `overlay/`), and so are the project tools and documentation.
- **The clean-room driver libraries in `cleanroom/`** are ours, under GPL-2.0-only. They were written from behaviour specifications and test vectors of HiChip's libraries, from public standards (USB, SCSI, H.264) and from GPL Linux code; each library's `SOURCES.md` lists what was used. Two of those inputs are Linux files under GPL-2.0: the sort algorithm of Linux `lib/sort.c` (`cleanroom/liblnx/src/sort.c`) and hardware facts from HiChip's own MUSB glue `drivers/usb/musb/hc16xx.c` (`cleanroom/libusbdrv/`). The WebRTC resampler files in `cleanroom/libauddsp/third_party/webrtc` are unmodified and keep their BSD-3-Clause licence (`LICENSE` there); their headers also refer to WebRTC's `PATENTS` and `AUTHORS` files, which are part of the WebRTC source tree.

## Licence

Our own work, including our changes inside HiChip's files, is under GPL-2.0-only (`LICENSE`).
Files with their own licence statement stay under that statement. We have not added, removed
or changed a licence header in any vendor file.

## Why HiChip's files without a licence statement are published here

The loader `hcboot` is one program. HiChip builds it from this tree and it ships inside
products; we got it in a projector we bought. That program contains the GPL-2.0+
U-Boot code and the GPL code from LZO and Linux listed above, linked together with
everything else in `source/` and with the kernel files in `overlay/`. The GPL allows such a
program to be distributed only under the GPL as a whole, and gives whoever receives it a
right to its complete source, including the scripts that control its compilation. On that
reading the 55 files are part of a GPL-covered work, and we publish them, with our changes,
under GPL-2.0.

**This is our position, not a grant from HiChip.** The SDK the files were taken from has no
licence file. HiChip has not confirmed this reading and may dispute it. If you use these
files, you rely on the same argument we do.

What we do not publish, although the SDK's default build links them: the SDK's prebuilt
libraries. We have no source for them and do not distribute the binaries. The clean-room build
(`cleanroom/README.md`) links none of them.

## Other people's work in our files

- `source/cmd/vf320_update_art.h` holds bitmaps of a few words and digits rendered with the
  Inter typeface (Rasmus Andersson and contributors, SIL Open Font License 1.1). The font
  itself is not included.
- `overlay/.../drivers/lcd/display/onlyspi.c` and the hardware sequences in `source/` (panel
  standby pin, AC6955F amplifier and backlight commands, display registers) describe how the
  VF320 behaves. They were worked out by observing our own projector and by
  disassembling its factory firmware, as the comments in those files say.

## Names

HiChip, Vamvo, JieLi and other names belong to their owners. This project is not affiliated
with, endorsed by or supported by any of them.

## No warranty

Flashing a boot loader can permanently disable the device. You do it at your own risk; see
`docs/FLASHING.md` and sections 11 and 12 of `LICENSE`.
