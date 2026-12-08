# libusbdrv — sources consulted

No libusbdrv spec existed while this was written (`specs/README.md`: pending). Written from the
public MUSB programming model, the USB 2.0 specification and HiChip's own GPL Linux glue.

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libusbdrv.md` (partial, read at the end of pass 2) | init-record names/sections, clock gate ids 50/51, HWVERS presence check, PHY power and reset sequences (confirming the GPL glue), weak `hcusb_phy_setting`, `hcusb_controller[]` and `hcusb_set_mode`/`hcusb_get_mode` return values, Linux v4.4 enumeration "new scheme" |
| `clean_dev/linux_modern/worktrees/linux-drm/drivers/usb/musb/musb_regs.h` (mainline Linux, GPL-2.0, Mentor Graphics / Nokia) | register offsets and bit positions (cross-check of `include/cr_musb_regs.h`), the "write zero to clear" CSR bit sets, multipoint target-address register layout (0x80 + 8*ep) |
| `.../musb/musb_host.c`, `musb_core.c` (mainline Linux, GPL-2.0), read for the programming model only | host-mode sequences: SETUP/IN/OUT/STATUS on endpoint 0 with `SETUPPKT`/`REQPKT`/`STATUSPKT`; toggle save/restore with `H_WR_DATATOGGLE`/`CLRDATATOG`; `TYPE0`/`TXTYPE`/`RXTYPE` speed and protocol fields; dynamic FIFO sizing registers. No code copied. |
| `.../musb/hc16xx.c` (HiChip Technology, GPL-2.0, "Hichip Technology MUSB Glue Layer") | platform facts: controller bases 0x18844000/0x18850000; system-controller reset bits (0xB8800064 clock-reset bits 24/25, 0xB8800080 bit 28 / 0xB8800084 bit 29); PHY disconnect threshold bytes 0xB8845004/0xB8845104 bits 7:4 = 0xd; UTMI control word at core + 0x380 (PHY power-on value 0x8c, mask 0xFFFFFF6F, 900 µs pulse on bit 0); host-mode selection sequence on the UTMI byte; SOFTCONN toggle; FIFO access pattern (32-bit words, byte tail). These are reproduced as hardware facts with attribution in `src/hcd_rtos.c`. |
| `SDK-rtos/board/hc16xx/common/dts/hc16xx-db-d3100-v10.dts` | `/hcrtos/usb0`, `/hcrtos/usb1` node names and properties (`reg`, `dr_mode`, `status`) |
| SDK headers `include/kernel/drivers/hcusb.h`, `third_party/linux/include/linux/usb/musb.h`, `include/kernel/drivers/hc_clk_gate.h`, `include/kernel/lib/fdt_api.h`, `include/kernel/module.h`, `include/kernel/notify.h`, `include/uapi/hcuapi/sys-blocking-notify.h`, FreeRTOS headers | `hcusb_set_mode`/`hcusb_get_mode`/`hcusb_phy_setting`/`hcusb_controller` prototypes, `enum musb_mode`, `hc_clk_enable(USBx_CLK)`, DT helpers, `module_driver`, `sys_notify_event`, `USB_DEV_NOTIFY_*` and `struct removable_notify_info` |
| link of the scratch loader copy without vendor archives | that nothing in the loader or SDK kernel references libusbdrv symbols directly (the vendor archive is `--whole-archive` and self-registering) |
| USB 2.0 specification ch. 11 (public) | hub descriptor, hub class requests, port feature selectors, wPortStatus/wPortChange bits, port power/reset/enable sequence, power-on-to-good time, transaction translator / split-transaction model for full/low-speed devices behind high-speed hubs |
| `.../musb/musb_host.c` (Linux, GPL-2.0), second pass | that the hub address/port target registers are programmed only for full/low-speed devices behind a high-speed hub (TT); no code copied |
| project note (2026-11-23) | the VF320 topology as observed from Linux on the projector: root -> hub 1a40:0101, stick 090c:1000 on port 3, hub 05e3:0610 on port 4 |
| loader source `main.c` `module_init2("all", 9, excludes)` list (interface use) | the init-record names the loader excludes in its fast-boot path |
| USB 2.0 specification ch. 7 and 9 (public) | port reset timing, connect debounce, `SET_ADDRESS` recovery, standard requests and descriptor layouts, `CLEAR_FEATURE(ENDPOINT_HALT)` resets the toggle |

Nothing else; in particular no vendor archive or object code, nothing under `re/` except
`re/specs/`.

Third pass: `re/specs/libusbdrv.md` sections 9-11 (HiChip devio addition: `/dev/bus/usb` nodes,
events 0x40202268/0x40202269 and console lines; v4.4 hub constants: 4 init attempts; bulk_split
0; 1 ms ticks); SDK header `hcuapi/sys-blocking-notify.h` (`USB_DEV_NOTIFY_CONNECT/DISCONNECT`,
`struct removable_notify_info`), `nuttx/fs/fs.h` (`register_driver`). Nothing else.

Audit pass (2026-11-27): `re/specs/libusbdrv.md` read in full (5.5 and vector 4: VBUS error is
dropped before the core sees it; 8.3/8.6: upstream v4.4 stage-0 handling and the status-stage
CSR0 value 0x0842; 9: 4 init attempts); HiChip's GPL glue `drivers/usb/musb/hc16xx.c` in
`clean_dev/linux_modern/worktrees/linux-drm` (its interrupt handler's "VBUS error workaround",
`hc_musb_recover`, `multipoint = 1` in its controller config); mainline Linux (GPL-2.0)
`musb_host.c` / `musb_regs.h` (`MUSB_CSR0_H_DIS_PING` in the status phase, the
`*_H_WZC_BITS` write convention, multipoint vs `FADDR` addressing) and `musb_core.c` `musb_recover_from_babble` (root
disconnect, FIFO set-up again, session restart; spec 8.3 makes v4.4 stage-0 handling normative); SDK callers of the
event API (`fs/mount/fs_automount.c`, loader `main.c` / `cmd/upgrade.c`) and the loader DTS
`usb0`/`usb1` nodes; project docs `docs/perf/2026-11-23/compute-companions.md` (VF320 topology:
hub + stick on USB0, Wi-Fi 0bda:f72b on USB1). No vendor object code was run or opened.
