# libmipidrv — sources consulted

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libmipidrv.md` (complete, read 2026-11-23) | everything: register blocks and fields, write orders, per-lane tables, clock derivation, bring-up and mode-switch sequences, packet encodings, DCS read, ioctl semantics, device-tree properties and defaults, test vectors |
| `SDK-rtos/components/kernel/source/include/uapi/hcuapi/mipi.h` (SDK public header) | `struct mipi_display_timing`, `struct hc_dcs_*`, enums, ioctl macros (compared with the spec values via `_Static_assert`), `MIPI_MAX_PACKET_SIZE` |
| SDK headers `include/uapi/hcuapi/gpio.h`, `include/kernel/lib/fdt_api.h`, `include/kernel/drivers/hc_clk_gate.h`, `nuttx/fs/fs.h`, newlib `sys/unistd.h` | prototypes of `gpio_configure`, `gpio_set_output`, `GPIO_DIR_OUTPUT`, the FDT helpers, `hc_clk_enable`, `register_driver`, `dummy_*`, `usleep` |
| `SDK-rtos/board/hc16xx/common/dts/hc16xx-db-d3100-v10.dts` | that timing properties are plain u32 cells (read and narrowed to u8) |

Nothing else; no vendor object code, nothing under `re/` except `re/specs/`.

Audit pass (2026-11-27; no library code changed). The vendor `libmipidrv.a` and this archive were
both loaded as object code into a Unicorn-based emulation harness, with the FDT services as
models. Nothing was disassembled or read. `mipi_init` was run with no `/hcrtos/dsi0`, with dsi0
but no timing node, with `b-enable` 0, and `mipi_exit` once; the MMIO accesses, SDK calls and
return values were compared, and all were identical. Read in the SDK: `lib/fdt/fdt_api.c`
(`fdt_node_probe_by_path` returns -1 for a missing or `status = "disabled"` node) and
`drivers/av/avinit.c` (`module_system(mipi, mipi_init, mipi_exit, 4)`).
