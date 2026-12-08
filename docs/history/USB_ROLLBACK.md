# USB Linux pairs and rollback

The 2026-10-10 candidate selects one USB/SD partition and keeps all Linux slot
files on it. The runtime changes are in `fixes/dualboot-linux/main.c` and the
byte-identical actual build source at
`SDK-rtos/components/applications/apps-bootloader/source/main.c`. The
`clean_dev/bootloader/source/main.c` mirror has the same selection and validation
changes but retains its existing scan-time override and extra stage logging.
The actual SDK is the `SDK-rtos` symlink target; the clean mirror is not the build
source. No boot animation, chime, backlight helper or display shutdown helper was
changed in this fix.

| Slot | Kernel | Required matching tree |
| --- | --- | --- |
| Current | `vmlinux.uImage` | `dtb.bin` |
| Previous | `vmlinux.uImage.prev` | `dtb_prev.bin` |

## Optional USB boot control

A USB/SD partition may contain one root-level text file named `vf320.boot`.
The file is optional; leaving it absent keeps the normal
current -> previous -> HCRTOS order. It accepts exactly one of these lowercase
values:

| Value | Behavior |
| --- | --- |
| `auto` | Use the normal current -> previous -> HCRTOS order. |
| `hcrtos` | Skip USB Linux and continue into the normal HCRTOS path. |
| `previous` | Use only `vmlinux.uImage.prev` + `dtb_prev.bin` from this partition, then HCRTOS. The current pair is never tried. |
| `trial` | Require the complete current pair on this partition, arm `vf320.trial`, then try the current pair. The marker forces HCRTOS on the next boot until the host selector removes it. |

The keyword may have no line terminator, one LF, or one CRLF. Extra whitespace,
extra lines, uppercase spelling, unknown values, directories, read failures and
files over 16 bytes are ignored as malformed and therefore behave like an
absent file. The parser reads no more than 16 bytes and completes interrupted or
partial reads before accepting a value.

On each scan poll, an exact UART recovery line is checked first, then any
`vf320.trial` marker, then boot-control files and automatic pair discovery. The
first recognized control in notifier order and then the conventional mountpoint
order wins. `previous` stays bound to that control file's partition and waits
within the existing scan window for its complete previous pair; it cannot borrow
a file from another partition or fall forward to the current pair. `trial` is
likewise bound to the complete current pair on its control partition. `hcrtos`
returns as soon as its control file is recognized. The bootloader writes no
choice to SPI or standby MMIO. `trial` is the deliberate exception to otherwise
read-only USB selection: it creates the root-level `vf320.trial` marker on the
selected partition before the Linux jump.

## One-shot `trial` lifecycle

Use the guarded host selector rather than editing either control file by hand:

```sh
scripts/vf320_boot_select.sh --disk /dev/sdX trial
```

The selector first confirms that `/dev/sdX` is a USB disk whose partition 1 is
the mounted vfat volume labelled `VFBOOT`, and that the current kernel/DTB pair
is complete. It publishes `trial\n` through a temporary file, syncs it, checks
the mount source again, moves it to `vf320.boot`, syncs the mount and reads the
mode back. Only after that succeeds does it remove an old `vf320.trial` and sync
again. Selecting `trial` therefore rearms a prior trial. Selecting `auto`,
`hcrtos`, or `previous` follows the same publish/readback-before-marker-removal
order.

When the loader sees `trial` and its complete current pair, it creates
`vf320.trial` with `O_EXCL`, writes exactly `armed\n`, fsyncs and closes it, then
reopens it and requires an exact readback plus EOF. It proceeds toward Linux
only after every step succeeds. Any create, write, fsync, close, reopen, readback
or EOF-check failure stays on the HCRTOS path. The loader never renames or
removes the marker.

Marker handling is intentionally fail-closed. On every later boot, existence of
`vf320.trial` on any scanned USB/SD partition forces HCRTOS before a Linux pair
is selected, regardless of the marker's type, length or contents. An empty or
partially written marker after power loss therefore still protects the next
boot. The `trial` value remains in `vf320.boot`; marker existence has higher
priority.

After Linux has been validated, commit normal booting from Linux or another host
environment with:

```sh
scripts/vf320_boot_select.sh --disk /dev/sdX auto
```

That command publishes and verifies `auto` before removing the marker. If Linux
panics or hangs before this commit, the marker remains. A hung kernel is already
past the bootloader and cannot return by itself: power-cycle the projector or
perform an intentional host reset to start the next boot, at which point the
marker selects HCRTOS. The approved reset helper is
`scripts/vf320sh.py --uart --reset`; it deliberately pulses the host adapter's
DTR/RTS and should be used only when a reboot is intended. A panic that already
reboots needs no additional reset.

If the current `bootm` attempt returns to the loader instead of hanging or
resetting, the existing same-partition loop may still try the previous pair
before falling back to HCRTOS. The marker remains throughout and forces HCRTOS
on the next boot.

## UART HCRTOS override

During the existing four-second USB scan, `/dev/uart0` is opened read-only and
nonblocking. One complete, lowercase line with these exact seven bytes selects
HCRTOS immediately, even if a Linux pair was already discovered:

```text
hcrtos\n
```

The terminator is one LF byte (`0x0a`). CRLF, bare CR, uppercase text, leading
or trailing spaces, extra characters and an incomplete line do not match. Input
may arrive in byte-sized chunks; a malformed line is discarded through its LF,
and the next line can match. Failure to open UART0 preserves ordinary USB
selection.

The override is sampled only while the bootloader is scanning USB. It cannot
interrupt a kernel after handoff. For a hung Linux system, first power-cycle or
perform the intentional host reset, then transmit the exact LF-terminated token
during the scan window. UART recovery still depends on working host-to-projector
RX; `trial` is the persistent recovery path when UART RX is unavailable.

During the existing scan window, the first complete current pair is selected
from notifier mounts and then conventional `/media/*` mountpoints. If no current
pair exists, the first complete previous pair may select the partition. Both
files must be regular files. Once selected, the bootloader tries current then
previous **only on that partition**; it does not search other partitions after
load/validation failure. An incomplete pair on an earlier mount cannot borrow a
tree from a later mount or hide a complete pair there.

Each attempt reads its own tree before loading its kernel. A missing, unreadable,
short, oversized or invalid tree skips that slot. `dtb_prev.bin` is mandatory for
the previous kernel: the current `dtb.bin` and legacy `dtb.bin.prev` are never
substituted. The installer must save the old kernel/tree together under exactly
the names above before replacing either current file. At investigation time,
`luxmips/prism/device/usr/local/bin/prism` blindly appended `.prev` to every
filename; that produced `dtb.bin.prev`. The companion Prism fix now requires a
complete kernel/DTB package, stages and verifies both files, and publishes each
slot with its kernel last under the names above. See
[`luxmips/prism/tests/README.md`](../../../luxmips/prism/tests/README.md) for
readback and rename-failure regressions. This ordering does not make FAT
two-file updates atomic under arbitrary power loss.
The bootloader cannot prove that two correctly named files were built together;
packaging manifests and coordinated installation must supply that guarantee.

DTB reads are limited to 65,536 bytes, handle interrupted/partial reads and reject
EOF before the stat-reported length. The tree must have a complete v17 header
(the current dtc output), complete-tree magic, compatible version, and a total
size within the file. Structure/string/reservation blocks must be aligned where
required, bounded and non-overlapping; the reservation list needs a bounded zero
terminator. These checks precede `sysdata_update_dt()` and cache flush. This is
header/layout validation, not a complete semantic device-tree validator. The
SDK's own `fdt_check_header()` alone only checks magic/version.

The optional shared `avp.uImage` is also read only from the selected partition.
A failed AVP load never invokes `bootm` using a stale image. AVP is started at most
once; it is **not** independently rolled back with the Linux pair. If AVP was
started, its potentially referenced DTB allocation is retained until OS handoff.
For the mainline path without AVP, a returned failure restores the old mailbox
values and releases the 64 KiB tree before returning to the normal HCRTOS path.

## What rollback covers

Missing files, rejected DTB headers, read/load failures and **returned** `bootm`
failures advance to the next pair, then return to the existing HCRTOS boot path.
The SDK validates uImage magic and CRC inside `bootm`. A CRC-valid image that
fails decompression, or a kernel jump that returns, can request `BOOTM_ERR_RESET`
inside `common/bootm.c` / `common/bootm_os.c`; execution then resets before this
fallback code runs. A hung kernel cannot be recovered while it is still running;
it needs a power cycle or intentional host reset. Without an armed trial,
pulling the USB stick allows the existing SPI HCRTOS selection on next boot.
With an armed trial, the retained `vf320.trial` marker forces HCRTOS on that next
boot even while USB remains inserted. This is a one-shot, fail-closed recovery
marker, not a boot-attempt counter, watchdog or automatic runtime health check;
Linux explicitly commits `auto` after validation.

The shared SDK `mtdloaduImage()` loader reads the uImage header and trusts its
declared payload size for `realloc()` and the following read before `bootm`
validates magic and CRC. It does not first bound that size against the regular
file length or a configured maximum. A corrupt or hostile kernel/AVP header can
therefore request a very large allocation before being rejected, or make the
subsequent read fail. This pre-existing loader issue is outside the scoped USB
choice change; use only coordinated, verified kernel/AVP artifacts. The control
file and DTB loaders added here are independently bounded.

## Host verification and build

Run the focused regression suite from the repository root:

```sh
python3 -m unittest discover -s fixes/dualboot-linux/tests -v
HOST_CFLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  python3 -m unittest discover -s fixes/dualboot-linux/tests -v
```

The harness compiles the actual USB selection and validation functions, reads
real temporary fixture files and uses the exact SDK header checker. It stubs
scheduler/MMIO, media-path mapping, sysdata access, the uImage loader and OS
jumps. It verifies pair selection, invalid/short/failed DTB handling, previous
DTB identity, bounded boot-control parsing and precedence, returned failures,
allocation/mailbox cleanup and the optional AVP lifetime. It does not execute a
real MIPS kernel or prove hardware handoff.
Pre-change copies, failing-test records and test/build logs are under
`scratchpad/upgrade-20261010/dualboot/`.

The SDK hardcodes `IMAGES_DIR` to `output/images` even with `O=output-bl`.
Coordinate the SDK make slot with HCRTOS work and pass explicit image/data paths:

```sh
SDK=$(readlink -f SDK-rtos)
make -C "$SDK" O=output-bl \
  IMAGES_DIR="$SDK/output-bl/images" \
  DATA_DIR="$SDK/output-bl/images/user_data" \
  -j8 apps-bootloader-rebuild
```

The existing `output-bl/.config` selects `hcboot`, USB dualboot, and LZMA
self-compression. The pre-build hook updates the shared bootloader `entry.ld`;
`O=` alone is not full source isolation. Build outputs are review candidates.
No host test or successful build constitutes live validation or authorization
to deploy a boot-chain change.

## Historical 2026-10-10 pair-only host candidate result

The isolated incremental SDK build completed successfully. The review bundle is
`images/bootloader/2026-10-10-dualboot-pairs/`: compressed and uncompressed
binaries/ELFs/maps, complete bootloader application source archive, exact config,
USB patch, logs, library hashes and `manifest.json` / `SHA256SUMS`.

- `hcboot.bin`: 447,312 bytes; SHA-256
  `c4434c402f23e497ac266da2c867061843f1ce3fa5359226a000a6f6a98f3ecd`.
- Both ELFs are little-endian MIPS32 o32; compressed entry `0x827f0000`,
  uncompressed entry `0x826d0000`. The LZMA stream expands exactly to the saved
  uncompressed binary.
- 20 host regressions pass on canonical, actual SDK and clean mirror sources;
  AddressSanitizer/UndefinedBehaviorSanitizer also pass on canonical source.
- Shared `output/images/hcboot*` artifacts, `output-bl/.config` and `entry.ld`
  retained their pre-build hashes. The build used existing SDK staging libraries.
- Existing `vf320_ultra.c` `%x`/`uint32_t` warnings and SDK make/link warnings
  remain; the changed `main.c` compiled without warnings.

For this historical pair-only build/review step, no device, USB-media or flash
write and no live boot test were performed. This statement describes that
candidate's evidence at the time; it is not a claim about later deployment.

## Historical 2026-10-10 boot-control host candidate result

The second isolated incremental build completed successfully. Its raw review
bundle is `images/bootloader/2026-10-10-dualboot-control/`; it does not replace
the earlier pair-only bundle. It contains compressed and uncompressed binaries,
ELFs and maps, the complete bootloader application source archive, exact config,
the incremental USB-control patch, host tests, build/test logs, manifest and
checksums. It deliberately contains no active `vf320.boot` file and no full-SPI
image.

- `hcboot.bin`: 447,792 bytes; SHA-256
  `f2494575b1f24f3733fddac00732897e4fd2a2ffb36f35e99f4d1634268466d1`.
- The compressed ELF entry is `0x827f0000`; the uncompressed ELF entry is
  `0x826d0000`. The LZMA stream expands exactly to the saved 1,171,008-byte
  uncompressed binary.
- All 28 host regressions pass independently on canonical, actual SDK and clean
  mirror sources. AddressSanitizer/UndefinedBehaviorSanitizer also pass on the
  canonical source.
- Canonical and actual SDK `main.c` remain byte-identical. The clean mirror keeps
  only its existing scan-time override and extra stage-log placements.
- Shared `output/images/hcboot*` artifacts, `output-bl/.config` and `entry.ld`
  retained their pre-build hashes. The incremental build used the existing SDK
  staging libraries.

This was a host-built raw bootloader candidate. For that build/review step, no
device, USB-media or flash write and no live HCRTOS/Linux boot-choice test was
performed. This statement describes that candidate's evidence at the time; it
is not a claim about later deployment.

## 2026-10-10 dualboot-recovery host candidate

The frozen recovery bundle is
`images/bootloader/2026-10-10-dualboot-recovery/`. It combines the paired-slot
checks, USB control modes, fail-closed `trial` marker and exact UART override.

- `hcboot.bin`: 449,520 bytes; SHA-256
  `f479351d4a2f2711c55b2288066ec1ba304a9ea2a18b1f70ed48d114bb954a04`.
- The compressed ELF entry is `0x827f0000`; the uncompressed ELF entry is
  `0x826d0000`. The saved LZMA payload expands exactly to the saved uncompressed
  binary.
- The actual SDK source and canonical fix mirror are byte-identical, SHA-256
  `66a0b0d35ff1336c529d113feee1059f1e605b814280c4cd47cf8f331129e1f4`.
- All 36 focused loader regressions pass on the actual SDK and clean sources;
  the canonical source also passes with AddressSanitizer and
  UndefinedBehaviorSanitizer. All six host-selector regressions pass.
- The bundle manifest is accepted by `load_bootloader_bundle()` against the
  preserved factory boot header and produces a `0x80000`-byte wrapped boot span.

These facts establish a host-built and host-reviewed candidate. At the time of
this documentation update, installation and live `trial`, marker, UART override,
HCRTOS and Linux handoff results remain pending external validation and are not
claimed here.
