# VF320 USB boot control

`vf320.boot` on VFBOOT accepts one exact mode: `auto`, `hcrtos`, `previous`,
or `trial` (an optional LF or CRLF is accepted).

- `auto` tries the current kernel/DTB pair, then the previous pair.
- `hcrtos` boots the SPI HCRTOS firmware while the USB stick remains inserted.
- `previous` tries only `vmlinux.uImage.prev` with `dtb_prev.bin` on the same
  partition.
- `trial` verifies the current pair, creates and reads back `vf320.trial`, then
  tries the current pair once. On the next boot, existence of `vf320.trial`
  forces HCRTOS regardless of marker contents. This makes a Linux panic return
  to HCRTOS after a reboot.

Use `scripts/vf320_boot_select.sh --disk /dev/sdX trial` to arm a new trial.
After Linux is validated, run the same tool with `auto`; it publishes `auto`
before removing `vf320.trial`. Every explicit mode selection removes an old
trial marker only after the new `vf320.boot` value is synced and read back.

During the bootloader USB scan, an exact UART0 line `hcrtos\n` also selects
HCRTOS. Input is read through `/dev/uart0` with `O_RDONLY | O_NONBLOCK`; partial,
CRLF, uppercase, or otherwise malformed lines do not match.

From inside either OS (2026-10-11): `scripts/vf320sh.py --boot-os MODE` (HCRTOS
over Telnet, or Linux with `--ssh HOST`), Linux `vf-boot MODE`, or the HCRTOS
firmware Telnet command `bootos MODE`. `linux` = `trial`, `linux-persist` = `auto`.
See `docs/firmware/GOLDEN_RECONSTRUCTION_AND_DUAL_OS_2026-10-11.md`.
