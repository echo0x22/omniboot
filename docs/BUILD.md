# Building the loader

**This repository is the complete source of the loader program, and it is not enough to
build it.** The loader is linked against HiChip's prebuilt libraries, against the HCRTOS
kernel and other SDK components, and it is built by the SDK's build system with the SDK's
toolchain. You need HiChip's SDK, which is not included. Open replacements for the prebuilt
driver libraries are in `cleanroom/`; `cleanroom/README.md` says how to build the loader with
them (release 2611272209 is built that way). The steps below build it with HiChip's archives.

## 1. What the loader is made of

From the link map of release 2611231902:

| Linked in | Comes from | In this repository |
|---|---|---|
| the loader application (`main.c`, `cmd/`, `common/`, `lib/`, `boot-compressed/`) | SDK `components/applications/apps-bootloader/source/` | **yes, all of it:** `source/` |
| `libkernel.a`: the HCRTOS kernel (FreeRTOS, drivers, file systems, the device tree) | built by the SDK from `components/kernel/source/` | the five files we changed and the one we added, in `overlay/`; the rest only in the SDK |
| the board's device tree, compiled into `libkernel.a` | SDK `board/hc16xx/common/dts/` | **yes:** `overlay/board/...` |
| `libhcfota.a`: the updater | built by the SDK from `components/hcfota/source/` | no |
| `libc.a`, `libm.a` (newlib), `libz.a` (zlib 1.2.11) | built by the SDK from `components/newlib/source/` and `dl/zlib/` | no |
| `libviddrv.a`, `libviddrv_h264dec.a`, `libauddrv.a`, `libauddsp.a`, `libusbdrv.a`, `libusbdrv_msc.a`, `liblnx.a`, `libavsync.a` | **binaries only**, SDK `components/prebuilts/boot/sysroot/usr/lib/` | no, and no source exists in the SDK; clean-room replacements in `cleanroom/` |
| `libgcc.a` | the toolchain | no |

## 2. The SDK, the toolchain, the host

- SDK release `hclinux-2024.02.y.2`; the loader is built in its HCRTOS tree,
  `hclinux/SOURCE/avp`, called "SDK" below. It is a tree of git repositories. The files here
  were built on the commits HiChip tagged `tag-hclinux-2024.02.y.2`; `FILES.tsv` names the
  repository and commit for every file. The kernel repository has one nested repository,
  `include/uapi/hcuapi`, which must be checked out too.
- `build/Makefile.in` hard-codes the cross compiler:
  `/opt/mips32-mti-elf/2019.09-03-2/bin/mips-mti-elf-` (GCC 7.4.0).
- The build wants `dl/dtc/dtc-1.6.0.tar.xz` and `dl/zlib/zlib-1.2.11.tar.xz` in the SDK
  directory. In the trial build below they were copied in beforehand; whether the SDK would
  fetch them itself was not tried.
- Three of the overlay files (`build/Makefile.rules`, `components/dtc/dtc.mk`,
  `build/tools/fdt/Makefile`) differ from the vendor's only so that the SDK builds with a
  current host compiler and with the warnings our code and the vendor's produce. The third
  belongs to the SDK's host packaging tools and is not used by the loader build itself.
  `CMAKE_POLICY_VERSION_MINIMUM=3.5` is needed with a current CMake.

## 3. Put the source into the SDK

```sh
scripts/install-into-sdk.py --check "$SDK"
scripts/install-into-sdk.py "$SDK"
```

or by hand:

```sh
cp -a source/.  "$SDK"/components/applications/apps-bootloader/source/
cp -a overlay/. "$SDK"/
(cd "$SDK" && sha256sum -c --quiet /path/to/omniboot/sdk.sha256)
```

The script does the same two copies, but looks first: for each of the 101 files it tells
whether the SDK's copy is the vendor's tagged version, already ours, or something else, and
refuses to copy over "something else" (a different SDK release, or your own edits) unless
you pass `--force`. Afterwards it verifies every file against `FILES.tsv`.

Not everything we changed in our SDK tree is here. `overlay/` holds what the loader is
built from; changes to the projector application and to drivers the loader does not use are
left out.

## 4. The device tree

The loader carries the board's device tree inside its own image, compiled from
`board/hc16xx/common/dts/hc16xx-db-d3100-v10.dts`. The file the SDK ships under that name
describes HiChip's reference board, not the VF320. The file in `overlay/` replaces it. It is
the tree of the factory loader of a retail VF320, decompiled, plus:

- two lines at the top, `#define HCRTOS_SYSMEM_OFFSET (0)` and
  `#define HCRTOS_BOOTMEM_OFFSET (0x26d0000)`. The loader's build takes its load address
  from the second, which the flat factory tree does not define; it equals the first cell of
  the tree's own `memory-mapping/bootmem` `reg` property and gives the load address
  `0x826d0000`;
- `uart@0` set to `okay` (the factory tree has it `disabled`), which turns the console on;
- comments.

Compiled, it differs from the tree inside the factory loader in that one `uart@0` property
and nothing else. This was checked on 23 November 2026 by decompiling the tree inside the
released boot region and the one inside our factory dump.

The partition table, the panel pins and timings, the key codes and the memory layout all
come from this tree. **Compare it with your own unit's before you flash**:

```sh
tools/extract_loader_dtb.py my-dump.bin mine.dtb --dts mine.dts
dtc -I dtb -O dts "$SDK"/output/images/dtb.bin | diff - mine.dts     # after the build
```

The only difference should be the `uart@0` status. A unit of another board revision needs
its own tree: decompile it, add the two defines, enable `uart@0`, and use that file.
`extract_loader_dtb.py` was written for this repository and tried on two images only.

## 5. Configure and build

```sh
cd "$SDK"
make O=output-bl vf320_omniboot_bl_defconfig
CMAKE_POLICY_VERSION_MINIMUM=3.5 make O=output-bl -j8
```

`configs/vf320_omniboot_bl_defconfig` (from `overlay/`) is the complete `.config` release
2611231902 was built with. It started from the vendor's
`hichip_hc16xx_db_d3100_v10_projector_cast_bl_defconfig`; among the differences are the
dual-boot mode, USB host and mass storage, the H.264 decoder, the audio outputs, the LCD
driver and the update screen.

The images are written to `output/images/` whatever `O=` says (the SDK hard-codes that
directory): `hcboot.bin` (the compressed loader), `hcboot.out` (its ELF),
`hcboot.uncompress.bin` and `hcboot.uncompress.out`. If you also build the HCRTOS firmware
in the same tree, mind that both write there.

The loader links the HCRTOS kernel. If the tree was built before with a firmware
configuration, rebuild the kernel for the loader configuration (`make O=output-bl
kernel-rebuild`), or use a fresh `O=` directory as above.

### What was verified

The 26 November host build used the SDK tag and its submodule commits, the two
downloaded source archives, and the exported OmniBoot tree. The installer verified
101 SDK files. The generated configuration and board DTB matched release 2611231902
byte for byte.

The uncompressed ELF matched all 4,752 named function and object symbols in the
archived ELF by name, type, size and multiplicity. Both entry points matched the
release (0x826d0000 uncompressed and 0x82800000 compressed). The compressed loader
was 447,376 bytes, compared with 447,776 in the release. This comparison establishes
source-build compatibility. The byte-for-byte package check below uses the archived
loader as input. Hardware observations in the release notes refer to that archived build.

## 6. Before you package: the version

`VF320_LOADER_VERSION` in `source/main.c` is what the loader reports in `vf320.loader`. Set
it to the version you will give the update package. The updater only accepts a package whose
version is greater than the one stored on the unit, so every build you intend to flash needs
a new, larger number. We use the date and time, `YYMMDDhhmm`.

## 7. The boot-region image

`hcboot.bin` starts with code. The SoC's boot ROM expects a 0x3000-byte header in front of
it: a magic number at 0x10, the loader's size at 0x20, the load address at 0x24, the flash
address it is copied from at 0x28 (`0xafc03000`), the entry at 0x2c, clock and port settings,
and the DDR3 init program. Flashing `hcboot.bin` alone at offset 0 bricks the projector.

```sh
tools/make_boot_region.py --header-from my-dump.bin \
    --hcboot "$SDK"/output/images/hcboot.bin --elf "$SDK"/output/images/hcboot.out \
    --uncompressed "$SDK"/output/images/hcboot.uncompress.bin --out bootloader-region.bin
```

The header is taken from an image that boots on your unit, so the DDR program is the one
your unit already runs. The tool sets the size, load address and entry, appends the loader
and pads with 0xFF to 0x80000 bytes. It refuses a loader whose decompressed image would
reach the address the compressed one runs at (16 KiB are kept free; the linker also checks the boundary; release 2611231902 has 79,420 bytes left).

Using the DDR3-1066 header from the previous release and the archived 2611231902 loader,
the tool reproduces the 524,288-byte boot region. Its SHA-256 is
`3c1f081b0f114aafce8de3c5bd13a56a1cc82ac1aee1fec3d4d79827c90347d0`.

`bootloader-region.bin` is what a programmer writes at flash offset 0.

### DDR speed

The 0x3000 header contains one of the SDK's DDR3 init blobs
(`board/hc16xx/common/ddrinit/hc16xx_ddr3_128M_*MHz.abs`). The factory uses 1066 MHz. We
tried 1200 (stable when idle, hung under video and Wi-Fi load) and 1333 (bit errors)
and went back to 1066. A memory test with an idle CPU does not validate a DDR speed.

## 8. The update package

`tools/build_hcfota_from_template.py` does not create a package from nothing. It repacks an
existing HCFOTA package for the same product and flash layout (the "template": we
started from a stock update of the unit's firmware), keeping its entry table and adding one
entry that writes the boot region at flash offset 0:

```sh
tools/build_hcfota_from_template.py TEMPLATE.bin bootloader-region.bin OUT.bin VERSION \
    --no-fw --boot bootloader-region.bin --boot-erase 0x80000
tools/hcfota_tool.py info OUT.bin
```

With `--no-fw` the firmware entry of the template stays in the file but is disabled; the
second argument is then only a placeholder. `hcfota_tool.py info` must show exactly one
enabled entry, at flash offset 0, length and erase length 0x80000, and both CRCs good.

Using the original template and boot region for 2611231902 reproduces the released
9,110,567-byte package byte for byte. SHA-256
`d9e1fad2ece5566eb2d7bec3ea8e1ae3a6142b824a2768fcf5042201392a783b`.

The SDK has its own package generator for full firmware builds; that route was not used for
the loader here.

## 9. The boot clips and the chime

They are not in the loader's region. The loader reads them from the read-only file system in
the `eromfs` flash partition (0xA6000), mounted at `/etc`:

| File | Use |
|---|---|
| `boot_loop.264` | the looping animation |
| `boot_status_check_usb.264` | shown during the scan when no animation is looping yet |
| `boot_status_starting_hcrtos.264` | on the HCRTOS path |
| `boot_fadeout.264` | 0.72 s to black before the next system |
| `logo.264`, `logo.hc` | fallbacks when `boot_loop.264` is missing |
| `logo.pcm` | the chime |

The clips are raw Annex-B H.264 (baseline, 1280x720, 25 frames per second, every clip
starting with SPS/PPS and an IDR frame). `tools/gen_logo.py` renders the ones we use;
it expects the SDK under `SDK_variants/hclinux-2024.02.y.2/hclinux/SOURCE/avp` next to the
`tools` directory for the SDK's `genbootmedia`, and `VF320_LOGO_OUT=DIR` makes it write into
`DIR`. Packing the directory into a romfs image and into an update package
(`build_hcfota_from_template.py --eromfs`) is the same as for the vendor's firmware.

A factory eromfs has none of the `.264` clips. From the code, the loader then plays the
vendor's `logo.hc` once and skips the chime when `logo.pcm` cannot be opened. That
combination was not tried on the projector.

### The chime

`logo.pcm` is raw audio: 48 kHz, 16-bit little endian, stereo, no header. The loader
(`source/cmd/showlogo.c`, the `VF320_CHIME_*` constants) skips leading samples quieter than
64, plays at most four seconds from there, scales the clip so that its peak becomes the
level chosen through `vf320.chime` (916 by default, never more than 2300 of 32767), and
adds a 10 ms linear fade at both ends.

`tools/gen_logo.py` synthesises the chime from a table of notes in the script; nothing is
recorded or sampled.

```sh
tools/gen_logo.py --chime logo.pcm                 # only the chime; needs numpy and Pillow, no SDK
VF320_CHIME_FIGURE=classic tools/gen_logo.py --chime logo.pcm
ffplay -f s16le -ar 48000 -ch_layout stereo logo.pcm      # listen on the PC (it is quiet: turn up)
```

- `amber` (default): D5, F#5, A5, a rising D major triad, each note a soft struck tone
  (fundamental plus two weak harmonics, 12 ms attack, exponential decay), the last one left
  to ring; 1.6 s.
- `classic`: E5, B5, E6; 1.2 s.
- Both peak at 2300, start and end at zero, have no DC offset, and put the right channel
  4 ms after the left and slightly quieter.

`tools/tests/test_boot_chime.py` checks these properties and runs the loader's own window and
scaling code on the generated file. A full run of `gen_logo.py` writes `logo.pcm` next to
the clips only with `VF320_WITH_BOOT_SOUND=1`.

The chime in this form has not been played on the projector yet. Our test unit
still has an older chime in its eromfs.
