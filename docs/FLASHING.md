# Flashing a loader, and getting back

## The risk, stated once

The SPI flash holds a single copy of the loader, at offset 0. There is no second stage that
survives a bad one and no A/B slot. If the write of that region is interrupted, or the new
loader does not start, the projector does nothing at all: no picture, no USB, no network.
From there only a programmer on the flash chip helps. The stick update checks the package
thoroughly before it writes; it cannot check that the code in it boots.

The SoC's datasheet describes a boot-ROM download mode over UART or USB (the vendor's
HCProgram tool). The project never recovered a unit that way and it is not documented here.
Do not count on it.

## Flash layout of the VF320 (16 MiB)

| Offset | Size | Content |
|---|---|---|
| `0x000000` | `0x096000` | boot: 0x3000 header with the DDR init program, then the loader. Updates here write `0x000000`..`0x07FFFF` |
| `0x096000` | `0x010000` | per-unit key data. Never write it |
| `0x0A6000` | `0x73A000` | eromfs: boot clips, chime, the firmware's resources |
| `0x7E0000` | `0x800000` | the HCRTOS firmware (what `hcrtos` mode starts) |
| `0xFE0000` | `0x020000` | settings |

The table is part of the device tree inside the loader. Taken from our unit; check
it against your own dump.

## Before the first write

1. Open the projector and read the whole flash (Puya PY25Q128HA, 16 MiB, a 3.3 V part) with a
   CH341A programmer and a SOIC-8 clip. Read it twice and compare the two files. Keep the
   dump somewhere that is not the projector's stick.
2. Check that you can also **write** with the same setup, before you need to: writing the
   dump you just read back to the chip is a harmless test.
3. Build the loader ([BUILD.md](BUILD.md)) with the header from that dump, and compare the
   device tree in the dump with the one the build used.
4. Keep the boot region of the loader that currently works as a file
   (`dd if=dump.bin of=previous-region.bin bs=65536 count=8`).

A full dump written back with the programmer recovered our first projector after a
bad firmware write in April 2026. That is the recovery this project has actually used.

## Ways to write the loader

### 1. Stick update from Linux (the normal way)

Needs a running OmniBoot that knows the contract (2611162100 or later) and Linux on the stick.

```sh
vf-boot fota HCFOTA-package.bin --reboot     # on the projector; vf-boot is part of LuxMIPS
vf-boot fota-status                          # after it is back: fota=ok | FAILED | staged | interrupted | none
vf-boot loader                               # loader=OmniBoot <version> · DDR3-<MHz>
```

What you should see: the animation stops, the update screen appears with a bar, then "Update
complete · restarting", a reset, and a normal boot. Do not cut the power between the reboot
and the return of Linux.

How it can end:

| Outcome | State of the projector |
|---|---|
| `fota=ok`, `vf320.loader` shows the new version | new loader running |
| request ignored (size or CRC mismatch, `.run` marker present) | nothing written; Linux boots |
| `FAILED ... result=-16` | the package version is not greater than the installed one; nothing written; Linux boots |
| `FAILED` with another code | the updater failed after three attempts; the flash may be inconsistent. If the unit still boots, stage a known-good package at once; otherwise the programmer |
| `interrupted` (`.run` exists, no `.ok` or `.fail`) | the update started and did not finish. Programmer, unless it boots |
| nothing on the wall after the reset | the new loader does not start. Programmer |

The projector's Linux needs about a minute to stage a package (it computes three CRCs with
busybox tools). The manual procedure from a PC is in [BOOT_CONTRACT.md](BOOT_CONTRACT.md).

### 2. `HCFOTA.bin` on the stick

The vendor's mechanism, kept: the loader flashes a package with that name when the stick is
mounted. With OmniBoot it is checked on every boot and the package stays on the stick, so it
is flashed again every time until its version is no longer greater than the installed one.
Remove the file after use. The factory loader looks for it only in its own upgrade modes;
moving from the factory loader to OmniBoot this way was not done in this project.

### 3. Through the HCRTOS firmware

The first OmniBoot builds were written by a network update command of our own HCRTOS
firmware build, which is outside this repository. It has the same single-copy risk.

### 4. Programmer

The image to write is `bootloader-region.bin` (0x80000 bytes) at offset 0, and nothing else
may change. The simple way is to patch it into a copy of your own full dump and write that
16 MiB file:

```sh
cp my-dump.bin image.bin
dd if=bootloader-region.bin of=image.bin conv=notrunc
```

The boot-region images of every release were prepared for the programmer; as far as the
project's notes show, the releases themselves were always flashed by methods 1 or 3.

## Rules we work by

- No loader goes on the projector without the programmer at hand.
- Every package is checked on the PC first: both CRCs, exactly one enabled entry at offset 0
  with length and erase length 0x80000, payload equal to the region image, header identical
  to the previous region except for the size word, version greater than the installed one,
  decompressed image clear of the load address. `tools/make_boot_region.py` and
  `tools/hcfota_tool.py info` cover these; compare the header yourself with `cmp -l`.
- One change at a time. A new DDR speed and new code are separate flashes.
- A DDR speed is judged under video playback and Wi-Fi traffic, not by an idle memory test.
- `trial` mode for every new kernel; `auto` only after it has run.

## If Linux does not come up but the loader runs

That is the easy case. Pull the stick: the loader starts HCRTOS. Or put `hcrtos` into
`vf320.boot` from a PC. Or, with a UART adapter on the console, send the line `hcrtos` during
the first seconds after power-on (this one has no record of use on the projector).
