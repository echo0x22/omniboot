# libavsync — sources consulted

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libavsync.md` (complete, read 2026-11-23) | the whole behaviour: register map (SND0 + 0xb0..0xbc), tick factor 45, divisor formula, state defaults, per-function semantics, ioctl table with numeric values, test vectors 1-11 |
| `SDK-rtos/components/kernel/source/include/uapi/hcuapi/avsync.h` (SDK public header) | prototypes, `enum AVSYNC_STCID`, `enum AVSYNC_STATUS`, ioctl macros (only compared against the spec values via `_Static_assert`) |
| `SDK-rtos/.../include/kernel/ld.h` (SDK public header) | declaration `extern unsigned long SND0` |
| `SDK-rtos/.../third_party/nuttx/include/nuttx/fs/fs.h` (SDK public header) | `struct file_operations`, `register_driver`, `unregister_driver`, `dummy_*` declarations |

Nothing else. No vendor object code, no other part of `re/`.

Audit pass (2026-11-27; no library code changed). The vendor `libavsync.a` and this archive were
both loaded as object code into a Unicorn-based emulation harness. Nothing was disassembled or
read, and no vendor output other than the items below was examined. Both received the same
random sequences of public calls and of ioctls made through the file operations passed to
`register_driver`. Compared: the ordered MMIO accesses, SDK calls, return values and output
bytes. All agreed, except a 16-bit divisor read by the original in
`avsync_get_stc_rate(id, NULL)`, which the spec does not list. This library keeps the
spec's behaviour. The comparison scripts load the vendor archive and are kept outside this tree.
