# What the loader reads and writes on the stick

This describes release 2611231902 as built (`source/main.c`, `source/cmd/showlogo.c` and
`source/cmd/upgrade.c`). The Linux side of the same contract is `vf-boot` in LuxMIPS
(<https://github.com/echo0x22/luxmips>).
Older notes with the reasoning behind each rule are in [history/](history/).

## Where the loader looks

A USB stick or an SD card, FAT partitions only (the loader has no other file system; other
partitions are skipped quietly). All files are at the root of a partition. The loader checks
the partitions its mount notifier reports and then the names `sda1`..`sda4`, `sdb1`, `sdb2`,
`sdc1`, `sdc2`, `mmcblk0p1`, `mmcblk0p2`, in that order. It does not look at the volume
label; "VFBOOT" is the name the Linux tools give the partition.

The scan polls every 100 ms. It ends as soon as a bootable choice is found, but not before
one second has passed, and after five seconds when nothing is found. The boot animation
loops on its own task during all of it.

## Kernel and device tree pairs

| Slot | Kernel | Device tree |
|---|---|---|
| current | `vmlinux.uImage` | `dtb.bin` |
| previous | `vmlinux.uImage.prev` | `dtb_prev.bin` |

- A slot exists only if both files are regular files **on the same partition**. A kernel never
  gets a tree from another partition or from the other slot.
- The kernel is a legacy uImage; the SDK's `bootm` checks its magic and CRC.
- The tree is at most 65,536 bytes and must be a version 17 flattened tree whose header,
  structure, strings and reservation blocks are consistent and inside the file. Anything else
  skips that slot.
- Once a partition is selected, both attempts stay on it: current, then previous.
- An optional `avp.uImage` (an image for the second CPU) on the same partition is started
  once before the kernel. The current Linux does not use one.

The installer on the Linux side must move the old pair to the `.prev` names before it writes
a new one. FAT cannot make that atomic; the loader only guarantees that it never mixes files.

## `vf320.boot`: which system to start

One word, lower case, optionally followed by one LF or CR LF. Anything else (other text,
spaces, more lines, more than 16 bytes, a directory, a read error) is treated as if the file
were absent.

| Content | Behaviour |
|---|---|
| absent, or `auto` | the first partition with a complete current pair (failing that, a complete previous pair); then current, previous, HCRTOS |
| `hcrtos` | start the HCRTOS firmware from the SPI flash |
| `previous` | only the previous pair, and only on the partition that holds this file; then HCRTOS |
| `trial` | the current pair on the partition that holds this file, once, as described below |

## `vf320.trial`: a boot that cannot repeat

With `trial`, the loader creates `vf320.trial` (`O_EXCL`, content `armed\n`, fsync, close),
reads it back, and only then goes on to Linux. If any step fails it starts HCRTOS instead.

On every boot, **if a file named `vf320.trial` exists on any scanned partition, the loader
starts HCRTOS**, whatever the file contains and whatever `vf320.boot` says. So a kernel that
panics or hangs during a trial is followed by HCRTOS after the next reset or power cycle.

The loader never removes the marker. Linux does, when the new kernel is accepted: it writes
`auto` to `vf320.boot`, reads it back, and then deletes `vf320.trial`. Any other mode is
published the same way.

This is a one-shot marker, not a boot counter and not a watchdog. A hung kernel stays hung
until somebody cycles the power.

## UART override

During the scan the loader reads UART0 (115200 8N1) without blocking. The exact line
`hcrtos` followed by one LF selects HCRTOS at once, even if a Linux pair was already found.
CR LF, capitals, spaces or extra characters do not match; a line that does not match is
discarded up to its LF. The window is the scan itself: at least one second after it starts.

## Order of decisions in one poll

1. Wait while an update is being written.
2. Once per boot: an update request (`vf320.fota`), a dump request (`vf320.dump`), a preview
   request (`vf320.preview-update`).
3. The UART line.
4. A `vf320.trial` marker anywhere.
5. `vf320.boot`, first on the partitions the notifier reported, then on the fixed names. The
   first recognised file wins.
6. Without a deciding file: the automatic search for a pair.

## What happens on the way to Linux

1. `vf320.loader` is written on the selected partition if its content would change.
2. `vf320.chime` is read; the chime starts on a side task (which first sends the backlight
   enable frame to the AC6955F when no chime is played).
3. For each slot in turn: read and check the tree, pass its address to the SoC's boot
   mailbox, read the kernel, wait up to 4.5 s for the chime to end, stop the animation, play
   the 0.72 s fade-out clip, shut the decoder and the audio down, call `bootm`.
4. The display engine is left running. The video plane shows a black 640x360 frame (tile
   mode 1) at fixed addresses: luma `0x04B01000`, chroma `0x04B3D000`, scaler coefficients
   `0x04B00000`. They lie above the 71 MiB the Linux kernel is given. The OSD layer is off.
5. If `bootm` returns, the next slot is tried, then HCRTOS. A kernel image that passes the
   CRC but fails to decompress, or a jump that goes wrong, resets the SoC inside the SDK's
   `bootm` and never reaches this fallback.

## `vf320.chime`

Read before any chime starts. First line `mute`, or a decimal level 0 to 30 (the Linux
volume scale; 0 is silent). The file is at most 64 bytes. Missing or malformed: the default
level. Samples are scaled to a peak of 916 by default (of 32767) and never above 2300.

The chime itself is `/etc/logo.pcm` in the eromfs partition: raw 48 kHz, 16-bit little
endian, stereo. Leading silence is skipped and at most four seconds are played, with a 10 ms
fade at both ends. [BUILD.md](BUILD.md) describes the chime `tools/gen_logo.py` makes.

## `vf320.loader`

Written on the way to Linux, on the partition Linux boots from, and only when the content
differs:

```
OmniBoot 2611231902 · DDR3-1066
```

The number is a constant in `main.c` (`VF320_LOADER_VERSION`) and must be set to the version
of the update package the build is shipped in. The DDR speed is not a constant: the loader
reads the first 0x3000 bytes of its own flash region and matches the CRC32 of the DDR init
area (0x100..0x3000) against the six profiles of the SDK; an unknown one is shown as `?`.

## Stick update: `vf320-fota.bin` and `vf320.fota`

Linux cannot write the SPI flash, the loader can. So Linux stages a package and the loader
applies it once.

| File | Written by | Content |
|---|---|---|
| `vf320-fota.bin` | Linux | an HCFOTA package, 4 KiB to 16 MiB |
| `vf320.fota` | Linux, last | `<size in bytes> <CRC32 of the package, 8 hex digits>` and one LF; the zlib CRC32 |
| `vf320.fota.run` | loader | created before the flash is touched |
| `vf320.fota.ok` | loader | `<size> <crc> result=0`; the loader then resets |
| `vf320.fota.fail` | loader | `<size> <crc> result=<code>`; the boot continues |

The loader, once per boot, on the first of the fixed partition names that has a request:

1. ignores the request if a `.run` marker exists (the request was already used);
2. reads the whole package and compares its size, its CRC32 and the HCFOTA header CRC (the
   CRC32 of the file with its first four bytes zeroed, stored in those four bytes);
3. creates `vf320.fota.run`, synced and checked; if that fails it does **not** flash;
4. deletes the request, stops the animation, shows the update screen, and calls the SDK's
   `hcfota_url()` up to three times;
5. writes `.ok` and resets, or writes `.fail` and goes on booting.

The SDK's updater refuses a package whose version is not greater than the installed one
before it writes anything (result -16 in our logs). Build every package with a new
version.

To stage by hand from a PC, with the stick mounted at `$V`, in this order:

```sh
rm -f "$V"/vf320.fota "$V"/vf320.fota.run "$V"/vf320.fota.ok "$V"/vf320.fota.fail
cp package.bin "$V"/vf320-fota.bin && sync
python3 -c 'import sys,zlib;d=open(sys.argv[1],"rb").read();print(len(d),"%08x"%(zlib.crc32(d)&0xffffffff))' \
    "$V"/vf320-fota.bin > "$V"/vf320.fota
sync
```

`vf-boot fota` does the same with read-backs after every step, and is the tested way.

What this does not protect against: power loss while the loader's own region is written, and
a loader that flashes correctly and then does not start. See [FLASHING.md](FLASHING.md).

## `HCFOTA.bin`: the vendor's path

A file with this name at the root of a stick or card is flashed by the SDK's mount handler.
With these patches that check runs on every boot, the animation is stopped first, the boot
flow waits for it, and a chime follows a successful update. The file is never removed, so it
is flashed again on the next boot unless the version check stops it. Use it for recovery, not
for routine updates.

## `vf320.preview-update`

If the file exists it is deleted and the update screen is shown for about five seconds over
the boot animation, with the bar running to 100 %. Nothing is flashed. This is how the
screen of a newly flashed loader is checked: a real update is always drawn by the loader
that is being replaced.

## `vf320.dump`

A reverse-engineering aid. Each line holds a physical address and a length in hex. The
loader first creates `vf320.dump.out`; if that file already exists the request is not served
again. It then writes one record per range: the bytes `VFD1`, the address, the length (both
32-bit little endian), and the data, read uncached while the loader's own video clip is
playing. Addresses are below `0x20000000`; the total is limited to 24 MiB. It only reads, but
reading some register ranges can stall the bus; because the output file is created first, a
range that hangs is not tried again on the next boot.

Anyone who can put a file on the stick can use this. The loader has no secrets to protect,
but know that it is there.
