# Working notes

These files are copied unchanged from the private workspace OmniBoot was developed in
(one address and a few personal remarks were replaced, see below). They are dated records, written while the work was
going on. They are here because they hold the
reasoning and the measurements, not because they are current.

Read them with this in mind:

- Paths such as `SDK-rtos/`, `fixes/`, `scratchpad/`, `images/`, `scripts/vf320sh.py` and
  links to other documents point into that workspace. Most of those files are not published.
- "Not flashed", "pending" and "candidate" describe the day the note was written. What is
  installed now is in the top-level README.
- Image names (`hcfota_CUSTOMBOOT_lcd4.bin` and the like) refer to binaries that are not
  published.

| File | From | What it is | Status |
|---|---|---|---|
| `BOOTLOADER_BUILD_2026-06-23.md` | 23 to 26 June 2026 | The first custom loader: load address, the boot header, how an update package can write the boot region, and the dark panel that turned out to be the panel's standby pin (the `onlyspi` driver in `overlay/`) | History. The build and packaging steps are superseded by `../BUILD.md` |
| `USB_ROLLBACK.md` | October 2026 | The kernel/DTB pairs, `vf320.boot`, the trial marker and the UART override, with the reasoning and the limits of each | The rules still hold; the four-second scan and the build results in it describe the October loader |
| `BOOT-CONTROL.md` | October 2026 | One-page summary of the same | Current, except that the tools it names are in the workspace |
| `STICK_FOTA_2026-11-16.md` | 16 November 2026 | The stick update: design, the four tests on the projector, pitfalls | Current |

In `BOOTLOADER_BUILD_2026-06-23.md` the projector's address on a private network was
replaced by `<projector-ip>`, and remarks about who confirmed what were reworded.

Release notes of the individual loader builds are in [../releases/](../releases/).
