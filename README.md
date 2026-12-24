<div align="center">

<picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/logo-dark.svg"><img src="docs/media/logo-light.svg" alt="omniboot" width="400"></picture>

### An open bootloader for the VF320 projector

Boots mainline Linux from a USB stick, falls back to the flash firmware when anything is wrong,<br>
plays the boot animation and chime, and installs updates staged on the stick.

<picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/specs-dark.svg"><img src="docs/media/specs-light.svg" alt="Release 2611272209 · DDR3 1066 MHz · boots Linux from USB · updates from the stick · 0 of 9 vendor driver archives · GPL-2.0"></picture>

<img src="docs/media/boot.webp" width="880" alt="The boot screen: VF320, OmniBoot, a spinner and the steps Preparing boot, Checking USB, Loading Linux, then a fade to black">

<sub>The boot clip, rendered by the same code (`tools/gen_logo.py`) that makes the one in flash.</sub>

**[Build](docs/BUILD.md)** · **[Flashing & recovery](docs/FLASHING.md)** · **[Boot contract](docs/BOOT_CONTRACT.md)** · **[Clean-room drivers](cleanroom/README.md)** · **[LuxMIPS](https://github.com/echo0x22/luxmips)**

</div>

---

## What it is

The VF320's factory loader starts only HiChip's own RTOS. **OmniBoot** is built on HiChip's
`apps-bootloader` (`hcboot`) and keeps everything that makes the box safe to use, while adding what a
second operating system needs. It reads a one-word file on the USB stick to choose what to start, keeps
a fallback kernel, arms a one-shot trial for new kernels, hands the lit display straight to Linux with no
flicker, and applies loader and firmware updates that Linux has left on the stick. When the stick is
missing, broken or says so, the projector simply starts its flash firmware.

This repository publishes the **complete loader source** (`source/`, 90 files), the minimal SDK overlay
(`overlay/`, 11 files) and open replacements for **all nine** proprietary driver archives the loader links
(`cleanroom/`).

## How a boot goes

<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/flow-dark.svg"><img src="docs/media/flow-light.svg" alt="Power on, DDR3 init, OmniBoot; then Linux from the stick, the fallback pair, an update, or the flash firmware"></picture></p>

The stick's side of this (file names, who writes what) is the [USB stick contract](#usb-stick-contract-vfboot);
LuxMIPS manages it with `vf-boot`.

## Boot chime

<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/chime-dark.svg"><img src="docs/media/chime-light.svg" alt="Waveform of the boot chime: three swelling notes D3, A3, F#4, then a D major chord that rings out over 4 seconds"></picture></p>

The chime is synthesised by `tools/gen_logo.py` from a note table — no recording, no sample. Three
swelling notes lead into an airy D-major chord; the loader scales it to the level set in `vf320.chime`
(or mutes it), and `gen_logo.py --chime OUT.wav` writes it to listen to.

## Clean-room drivers

<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/media/cleanroom-dark.svg"><img src="docs/media/cleanroom-light.svg" alt="All nine vendor driver archives replaced: libviddrv, libviddrv_h264dec, libauddrv, libauddsp, libusbdrv, libusbdrv_msc, liblnx, libavsync, libmipidrv"></picture></p>

Release **2611272209** boots Linux, plays the boot clip upright and sounds the chime linked only against
these archives. They were written from specifications and test vectors kept apart from the
reverse-engineering notes; [cleanroom/README.md](cleanroom/README.md) describes the process, the scope and
the known gaps.

## What you still need

**You still need HiChip's SDK (`hclinux-2024.02.y.2`, `SOURCE/avp`) to compile it.** The loader is not standalone — it links against:

- **Open driver replacements (`cleanroom/`)** for all nine proprietary SDK driver archives the loader uses (`libviddrv`, `libviddrv_h264dec`, `libauddrv`, `libauddsp`, `libusbdrv`, `libusbdrv_msc`, `liblnx` with the Linux-style RTOS shims, `libavsync`, `libmipidrv`). The two other prebuilt archives on the SDK's link line, `libglist` and `libswxf`, contribute nothing to the loader (release 2611272209 leaves them out of the link). The daily-driver loader **2611272209** runs on hardware linked exclusively against these clean-room archives — booting Linux, playing upright boot clips, and sounding the chime with zero vendor driver blobs.
- **SDK-built system libraries:** `libkernel` (HCRTOS kernel, with 6 files patched/added via `overlay/`), `libhcfota`, newlib, and zlib.
- **SDK build system and toolchain** (MIPS MTI bare-metal GCC 7.4.0).

No binaries, firmware dumps, DDR init blobs, or boot clips are checked into Git. There are no prebuilt OmniBoot update packages either: a package carries the DDR3 boot header from your own flash dump, so you build and pack it yourself ([docs/BUILD.md](docs/BUILD.md)).

---

## Flashing (and how to avoid bricking)

Read [docs/FLASHING.md](docs/FLASHING.md) first. The hard rules:

1. **Single copy in SPI NOR:** power loss or a broken loader bricks the unit until you rewrite flash externally. Keep a CH341A programmer, SOIC-8 clip, and verified 16 MiB dump on your desk.
2. **Normal updates (from Linux):** stage via `vf-boot fota PACKAGE --reboot` (requires OmniBoot 2611162100+; package version must be strictly newer).
3. **First-time install (from factory loader):** flash via UltraUpgrade over Wi-Fi or write the boot region at offset `0x0` with a programmer.
4. **Never write at or above `0x80000`** in a loader update — `0x96000` holds per-unit calibration data.

## Verification & known limits

The optional [Linux handoff patch](patches/clean10b-tail-overlap.patch) starts the video fade
during the end of the existing chime. In a timing model it shortened the normal handoff
from 4600 to 3924 ms while preserving all audio samples and 18 video frames.
Hardware timing and audible playback with this patch remain unverified. The release
sources and build hashes are unchanged. Run `python3 tests/test_clean10b_fade.py`
with a host C compiler and GNU patch to compare both schedules in a temporary directory.

Release **2611231902** (variant C, DDR3-1066, HDMI-TX and MIPI disabled in loader) and its clean-room successor **2611272209** run on the VF320 and boot Linux daily.

**Verified on hardware:**
- Linux boot from USB (`vmlinux.uImage` + `dtb.bin`) and flash fallback (`vf320.boot = hcrtos`);
- Stick FOTA: valid package flashes and reboots (used for both loader updates and SPI firmware slot updates such as LuxMIPS Safe Mode R18); bad CRC ignored; equal/older version refused;
- `vf320.loader`, `vf320.chime` (level/mute), update-screen preview, and one-shot memory dumps;
- Seamless display hand-over (boot animation → chime → fade to black → LuxMenu).

**Verified in host tests (`tests/`), not yet exercised on hardware:**
- Typing `hcrtos` on UART during the USB scan to force flash boot;
- Failed-trial recovery via `vf320.trial`, automatic fallback to `.prev` kernel/DTB, and corrupt-DTB rejection;
- The default `dawn` chime from `tools/gen_logo.py` (the unit still plays the earlier chime).

**Known limits:**
- **DDR3 ceiling:** 1200 MHz hung under video + Wi-Fi load; 1333 MHz flipped bits. Stick to **1066 MHz**.
- **No post-hand-over watchdog:** if Linux hangs after entry, recovery is `trial` mode + power cycle.
- **FAT dirty bit:** the loader's FAT driver leaves `VFBOOT` marked dirty; Linux logs a benign warning on mount.
- **Legacy `avp.uImage` path:** retained from early dual-boot tests; unused by current LuxMIPS.
- **Headroom:** the uncompressed loader must end below the decompressor at `0x82800000`. With HiChip's driver archives (2611231902) it ends 79,420 bytes below it, with the clean-room archives (2611272209) 561,140 bytes below it. Checked automatically at link and pack time.

## USB stick contract (`VFBOOT`)

OmniBoot checks the root of the FAT partition on USB/SD ([docs/BOOT_CONTRACT.md](docs/BOOT_CONTRACT.md)). When LuxMIPS boots with the stick guard (`luxstick`), Linux mounts this partition through `/dev/lux/boot` so `vf-boot` keeps working across stick unplugs.

| File | Writer | Purpose |
|---|---|---|
| `vmlinux.uImage`, `dtb.bin` | User / Linux | Active kernel & DTB |
| `vmlinux.uImage.prev`, `dtb_prev.bin` | Linux | Fallback pair if the active pair fails to load |
| `vf320.boot` | User / Linux | One word: `auto`, `hcrtos`, `previous`, or `trial` |
| `vf320.trial` | Loader | Armed before a `trial` boot; forces flash boot until `vf-boot commit` removes it |
| `vf320-fota.bin`, `vf320.fota` | Linux | Staged update + `<size> <crc32>` request |
| `vf320.fota.run` / `.ok` / `.fail` | Loader | Stick FOTA status marker |
| `vf320.chime` | Linux | `mute` or boot-chime volume `0..30` (also read by LuxMIPS Safe Mode R18+ for its initial volume) |
| `vf320.loader` | Loader | Reports `OmniBoot <version> · DDR3-<MHz>` to Linux |
| `vf320.preview-update` | User | Previews the update screen for 5 s without writing flash |
| `vf320.dump` → `vf320.dump.out` | User → Loader | One-shot memory dump for reverse engineering |
| `HCFOTA.bin` | User | Vendor auto-flash path (flashes on **every** boot if version is newer) |

---

## For developers

<details>
<summary><b>Repository layout</b></summary>

| Path | Contents |
|---|---|
| `source/` | Loader application (90 files) → `components/applications/apps-bootloader/source/` in the SDK |
| `overlay/` | 11 SDK files: 6 kernel files (incl. `onlyspi.c` panel fix), 3 build files, board DTB, defconfig |
| `cleanroom/` | Open-source replacements for the nine vendor driver archives + host test suite |
| `FILES.tsv` | File provenance table (SDK path, origin, modification status, licence, SHA-256) |
| `sdk.sha256` | Checksum list (`sha256sum -c`) relative to the SDK root |
| `scripts/install-into-sdk.py` | Verifies the target SDK checkout, installs `source/` + `overlay/`, and checks hashes |
| `tools/` | `make_boot_region.py`, `build_hcfota_from_template.py`, `hcfota_tool.py`, `gen_logo.py`, `extract_loader_dtb.py`, stick boot selector |
| `tests/` | Host test suite exercising boot selection, stick FOTA, flash contention, and hand-over |
| `docs/` | Stick contract, build verification, flashing & unbricking, release notes |

Of the 102 files listed in `FILES.tsv` (`source/`, `overlay/`, and `tests/libfdt/`), 95 come from HiChip's SDK (77 untouched, 18 modified), 1 is the unit's recovered DTB (modified), and 6 are original. See [NOTICE.md](NOTICE.md).

</details>

<details>
<summary><b>Target hardware</b></summary>

- **Board:** VF320 (`"VF320 D3100+5G TypeC"`, sold under Vamvo and similar brands)
- **SoC:** HiChip D3100 (`HC16D3100V10`) — MIPS32 74Kc main core + 24KE second core
- **Memory & flash:** 128 MiB DDR3 (Winbond `W631GG6KB`), 16 MiB SPI NOR (Puya `PY25Q128HA`)
- **Panel & audio:** 1280×720 LVDS panel (GPIO-driven); backlight and speaker amp controlled via the AC6955F companion chip on UART1
- **Debug UART:** UART0 (115200 8N1) muxed onto the HDMI-in DDC pins (reached via an HDMI breakout)

Register addresses, GPIO pins, and the DTB in `overlay/` are specific to this board — compare `overlay/` against your own dump (`tools/extract_loader_dtb.py`) before trusting it on another unit.

</details>

### Building

Requires HiChip SDK `tag-hclinux-2024.02.y.2` (`SOURCE/avp`), `zlib 1.2.11` and `dtc 1.6.0` under `dl/`, MIPS MTI bare-metal GCC 7.4.0 at `/opt/mips32-mti-elf/2019.09-03-2/`, and a `0x3000`-byte DDR3 boot header from your own flash dump. Full details and exact SDK base commits are in [docs/BUILD.md](docs/BUILD.md).

```sh
git clone https://github.com/echo0x22/omniboot && cd omniboot
SDK=/path/to/hclinux/SOURCE/avp

scripts/install-into-sdk.py --check "$SDK"
scripts/install-into-sdk.py "$SDK"

cd "$SDK"
make O=output-bl vf320_omniboot_bl_defconfig
CMAKE_POLICY_VERSION_MINIMUM=3.5 make O=output-bl -j8
ls output/images/hcboot.bin output/images/hcboot.out output/images/hcboot.uncompress.bin
```

This links HiChip's prebuilt driver archives. To build with the clean-room archives instead (as release 2611272209 was), put them into the SDK first: see [cleanroom/README.md](cleanroom/README.md).

`hcboot.bin` is **not directly flashable**. Wrap it with your boot header (`tools/make_boot_region.py`) and pack an HCFOTA update (`tools/build_hcfota_from_template.py`) — see [docs/BUILD.md](docs/BUILD.md).

<details>
<summary><b>Host tests</b></summary>

```sh
tests/run.sh          # test exported source/
tests/run.sh "$SDK"   # test directly inside an SDK tree
```

</details>

The pictures on this page come from `tools/readme_omniboot.py docs/media` (with `tools/gen_logo.py`).

## Licence

GPL-2.0-only for all original code ([LICENSE](LICENSE)). Files carrying their own licence headers keep them; [NOTICE.md](NOTICE.md) explains the publication basis for unmodified/modified HiChip SDK files.
