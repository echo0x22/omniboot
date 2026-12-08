# Flashing the bootloader (or any HCFOTA package) from Linux — 2026-11-16

No HCRTOS detour any more. From the laptop:

```sh
scripts/vf320sh.py --ssh <projector-ip> --fota <HCFOTA package>     # upload, stage, reboot
scripts/vf320sh.py --ssh <projector-ip> --fota-status               # fota=ok|FAILED|staged|interrupted|none
```

or on the projector itself: `vf-boot fota FILE [--reboot]`, `vf-boot fota-status`, `vf-boot fota-cancel`.
The package is the usual `scripts/build_hcfota_from_template.py` output (boot-only, eromfs-only or
firmware). Needs loader **stickfota** or later (installed: `stickfota-r2`, HCFOTA `2611162100`,
files in `images/releases/2026-11-16-boot-chime-amber/stickfota-r2/`); an older loader ignores the request.

## How it works

Linux cannot write the SPI NOR (the port has no flash driver), but the loader can, and it already
mounts the stick on every boot. So Linux only *stages* an update and the loader applies it:

| file at the root of VFBOOT | written by | meaning |
|---|---|---|
| `vf320-fota.bin` | `vf-boot fota` | the package |
| `vf320.fota` | `vf-boot fota` (last, atomically) | request: `<size> <zlib crc32, 8 hex>\n` |
| `vf320.fota.run` | loader, before touching flash | "this request was started" |
| `vf320.fota.ok` / `.fail` | loader, afterwards | `<size> <crc> result=<hcfota code>` |

Loader side (`apps-bootloader/source/cmd/upgrade.c`, `vf320_stick_fota()`, called once per boot from
the stick polling loop in `main.c`): refuse if a `.run` marker exists; read the whole package and
check size, the request's CRC32 and the HCFOTA header CRC (which `hcfota_url()` only prints); create
`.run` with create+fsync+read-back — the one stick write this loader is known to make durable (same
primitive as `vf320.trial`) — and refuse to flash if that fails; delete the request; `hcfota_url()`
up to three times; write `.ok` and reset, or `.fail` and continue booting. So one request can flash
at most once even if deleting it does not stick. `vf-boot fota` clears the markers when it stages
the next request.

## Facts learned while testing (all on the new unit, logs in the release folder)

- **hcfota enforces versions in the loader**: a package whose header version is not greater than
  `sysdata.firmware_version` is refused with `-16` before anything is written (the SDK source has
  that `return` commented out, the linked library does not). Build packages with the default
  timestamp version; an old package must be rebuilt with a new version (payload unchanged).
  Installed version after today: `2611162100`.
- Test A, request with a wrong CRC: `verify FAILED ... -> ignored`, Linux boots. Test B, old
  version: `result=-16`, `.fail`, Linux boots (also proves the failure path keeps booting after the
  logo decoder was shut down). Test B2, eromfs `2611162010`: flashed, reset, Linux. Test C, the
  loader itself (`stickfota-r2`): flashed from Linux, reset, new build running (`fs_mount_notify:729`).
- A **legacy `HCFOTA.bin`** in the stick root is still flashed by the vendor mount notifier on every
  boot it is present (that is the recovery path, unchanged). It runs on the notifier thread while the
  main task goes on to boot Linux; `vf320_upgrade_busy` now makes the main task wait. Do not use
  that name for routine updates — the file is never removed, and only the version check stops a repeat.
- The loader's FAT driver leaves the volume dirty bit set: Linux prints "Volume was not properly
  unmounted" on every mount of VFBOOT even after a clean unmount. Harmless, not a sign of corruption.
- `vf-boot fota` takes about a minute on the projector (three CRC passes through `gzip`, the only
  zlib-CRC tool in busybox). The SSH session often drops meanwhile; `vf320sh.py --fota` therefore
  confirms the published request and reboots in a separate step.
- **Writing into an unmounted `/mnt/vfboot` silently lands on the root filesystem** (it happened in
  the first test). Always go through `vf-boot`, which mounts and checks the partition.

## What it does not protect against

Power loss while the boot region is being written still bricks the unit (no second loader copy);
the CH341A stays the recovery tool. A loader that flashes fine but does not boot is the same. The
HCRTOS `otapush` path still works and is unchanged.
