# libusbdrv_msc — sources consulted

First version written before a spec existed (public BOT/SCSI documents); reworked in the second
pass to `clean_dev/bootloader/re/specs/libusbdrv_msc.md` (complete), now the primary source.

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libusbdrv_msc.md` (read 2026-11-23) | init records, events and strings, scan and hcdisk sequences with CDBs/timeouts/retries, naming, block-driver segmentation/last-sector/geometry/ioctl rules, removal, quirks and permitted fixes, test vectors 1-14 |
| loader source `main.c` exclusion list (interface use) | init-record names `hcdisk_driver`, `usb_storage_driver` |
| SDK `include/uapi/hcuapi/sys-blocking-notify.h` | event macros (compared with the spec values via `_Static_assert`) |
| USB Mass Storage Class Bulk-Only Transport rev 1.0 (public, usb.org) | CBW/CSW layout and signatures, Get Max LUN and Bulk-Only Mass Storage Reset requests, the error handling cases (stall in data stage -> clear halt then read CSW; stalled CSW retried once; invalid CSW / phase error -> reset recovery = reset + clear halt IN + clear halt OUT) |
| SCSI SPC / SBC (public, T10) | INQUIRY, TEST UNIT READY, REQUEST SENSE (fixed format, key/ASC/ASCQ offsets), READ CAPACITY(10)/(16), READ/WRITE(10)/(16), MODE SENSE(6) header write-protect bit, ASC 3Ah "medium not present" |
| SDK headers `third_party/nuttx/include/nuttx/fs/fs.h`, `nuttx/fs/partition.h` | `struct block_operations`, `struct geometry`, `struct inode` (`i_private`), `register_blockdriver`, `unregister_blockdriver`, `parse_block_partition` and `struct partition_s` |
| SDK headers `include/kernel/notify.h`, `include/uapi/hcuapi/sys-blocking-notify.h`, `include/kernel/module.h`, FreeRTOS | `sys_notify_event`, `USB_MSC_NOTIFY_CONNECT`/`_DISCONNECT` and their devname comment ("sda1, sda2, ..."), `module_driver` |
| loader source `SDK-rtos/components/applications/apps-bootloader/source/main.c` (interface use only) | the loader expects `/media/sdaN` mount points and `USB_MSC_NOTIFY_MOUNT` events carrying `sdaN` names |
| `nm --defined-only` of `libkernel.a` (SDK-built) and the link test | `register_blockpartition` is declared but not built into this kernel, so partitions are published as separate offset block drivers |
| the project's own `include/cr_usb.h` API to the clean-room libusbdrv | — |

Nothing else; no vendor archive or object code, nothing under `re/` except `re/specs/`.

Audit pass (2026-11-27): `re/specs/libusbdrv_msc.md` read in full again (6.3 auto-sense and
post-processing incl. the underflow check, 8.3 "underflow = count x 512"); Linux (GPL-2.0)
`drivers/usb/storage/unusual_devs.h` in `clean_dev/linux_modern/worktrees/linux-drm` (no entry
for the VF320 stick 090c:1000) and `drivers/usb/storage/transport.c` (read in mainline; spec 6.3
makes the v4.4 semantics normative) `usb_stor_Bulk_transport` / `usb_stor_invoke_transport` residue rules (larger of CSW residue and bytes not moved; a transfer
below `underflow` is DID_ERROR); SDK automounter `fs/mount/fs_automount.c` (event consumer).
No vendor object code was run or opened.
