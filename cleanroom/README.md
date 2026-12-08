# Clean-room VF320 driver libraries

Nine open-source static archives built against the HCRTOS SDK headers to replace HiChip's proprietary binary driver blobs. OmniBoot **2611272209** runs on hardware linked against all nine with zero vendor driver binaries: Linux boots from USB, the boot clips play upright, and the chime sounds cleanly.

| Subsystem | Scope |
|---|---|
| **USB & mass storage** | Polled host controller, hub enumeration, bulk-only SCSI, block device registration. |
| **Audio & A/V sync** | Boot-chime playback path, sample-rate conversion, and audio/video clock control. |
| **Display** | VF320 panel and PQ initialisation; the MIPI DSI driver (`libmipidrv`) is included, but the VF320 has no DSI panel, so it is checked only by host tests and an emulated comparison with HiChip's library. |
| **H.264 decode** | Hardware decoder submission, completion, reference handling, and display hand-off for boot animations (host tests also cover two-frame 720p I/P queueing and EOS). |
| **RTOS compatibility** | Linux-style kernel shims required by the driver archives. |

## Build & host tests

Run from the repository root with `SDK` pointing at a configured HCRTOS SDK checkout (`SDK_OUT` holds the configured headers; override `CROSS` if your toolchain prefix differs):

```sh
SDK=/absolute/path/to/hclinux/SOURCE/avp
make -C cleanroom -j2 SDK="$SDK" SDK_OUT="$SDK/output-bl"
make -C cleanroom test SDK="$SDK" VEC_DIR="$PWD/cleanroom/tests/display-vectors"
```

Each library writes its archive under its own `build/` directory. Host tests run against a simulated USB bus, register file, and recorded VF320 display register traces. Provenance is documented in each library's `SOURCES.md`; the audio resampler uses WebRTC code under its [BSD licence](libauddsp/third_party/webrtc/LICENSE). Those files refer to WebRTC's separate `PATENTS` grant, which is not included here; [a note](libauddsp/third_party/webrtc/PATENTS-NOT-INCLUDED.md) says where to get it.

## Full-link verification

Verify that the loader links cleanly against all nine open archives (with the two unused SDK libraries replaced by empty stubs) and inspect the generated linker map. The script relinks objects of an earlier SDK build of the loader, so `$SDK/$O/build/apps-bootloader/built-in.o` must exist: build the loader once as in [docs/BUILD.md](../docs/BUILD.md), or run `make O=output-bl apps-bootloader-rebuild` in `$SDK`:

```sh
checkdir=$(mktemp -d)
SDK="$SDK" O=output-bl cleanroom/tools/linktest.sh "$checkdir" vf320 all-open
```

## Building a flashable loader with these archives

The SDK links the loader against `components/prebuilts/boot/sysroot/usr/lib/`. Keep a copy of
that directory, put the nine archives built here in place of HiChip's (`libauddsp.a` lives in
`aplugin/`), then build and package as in [docs/BUILD.md](../docs/BUILD.md):

```sh
L="$SDK/components/prebuilts/boot/sysroot/usr/lib"
for l in lnx usbdrv usbdrv_msc avsync mipidrv auddrv viddrv viddrv_h264dec; do
	cp "cleanroom/lib$l/build/lib$l.a" "$L/"
done
cp cleanroom/libauddsp/build/libauddsp.a "$L/aplugin/"
```

Set `VF320_LOADER_VERSION` in `source/main.c` to the version of the package you build (it
must be newer than the installed one). `libglist` and `libswxf` contribute no member to the
loader; release 2611272209 drops them from the link with
`ldlibs-y := $(filter-out -lglist -lswxf,$(ldlibs-y))` in `source/Makefile`, which leaves the
image unchanged. Built from this tree, the nine archives are byte-identical to those of release
2611272209, and relinked with that release's SDK objects they give its `hcboot.uncompress.bin`
byte for byte.

## Scope and known gaps

The libraries implement what the VF320 loader uses, not everything HiChip's archives contain:

- **Display:** the VF320 panel path only (HC16xx chip word, VF320 device tree). HDMI TX is not
  implemented (`llav_hdmi_init` says so; the VF320 loader has it disabled). Video frames are
  shown only as 1280x720 tile-mode-1 pictures at 1:1; the loader's `boot_logo_zoom` rectangle is
  not applied to video. HiChip's hidden display licensing module is deliberately not reproduced.
- **H.264:** the boot-clip path (progressive frames only, one decoder pool). Rotation 180 and the
  mirror modes use the secondary scaler; rotation 90/270 is not supported (the rotation is
  ignored). Where the clean-room spec (`libviddrv_h264dec_playback.md` section 10) leaves a
  choice, the library makes these:
  - *When a copy is made (10.1):* as HiChip's library, per picture from the packet header's
    rotation and mirror fields; `VIDDEC_INIT`'s `rotate_type`/`mirror_type` alone make no copy
    when `rotate_by_cfg` is 0 (the loader's case). With `rotate_by_cfg` = 1 the library uses
    the INIT fields, a case the spec does not cover.
  - *Mirror type 2, up-down (10.2, "may be fixed"):* the library flips top to bottom (the
    orientation word XOR `0x18000000`, so rotation 0 + up-down gives `0x18000000` and rotation
    180 + up-down gives `0x10000000`). HiChip's library adds nothing for mirror type 2 (an
    unchanged copy, or a plain 180-degree one).

  Both choices give the same picture on the VF320: the loader passes rotation 180 and left-right
  mirror in `VIDDEC_INIT` and in every packet header (orientation word `0x18000000`).
- **Audio:** the playback output path (I2SO, S/PDIF). The capture side is not provided, and
  `/dev/auddec` and `/dev/audsink` are stubs (the loader opens none of them); the EQ/PBE effects
  are weak stubs. The chime ends with one `audio under run` console line that HiChip's library does not print.
- **USB:** host mode only, polled PIO (no HSDMA), mass storage over bulk-only SCSI without
  Linux's `unusual_devs` quirk table.
- **liblnx:** only the services the SDK kernel and these archives call. The Linux device model,
  devres, IDR, gpiolib and the other unused parts are not provided; a caller that needs them
  fails at link time.

Not covered by the host tests or the loader emulator, and so checked only by the boots of
release 2611272209 on the VF320: pixels on screen, USB devices and the stick's file system,
the chime's sound and the Linux hand-off.
