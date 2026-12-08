# liblnx — sources consulted

First version written before any liblnx spec existed (public Linux API knowledge only); then
reworked on 2026-11-23 to `clean_dev/bootloader/re/specs/liblnx.md` (status "partial"), which is
now the primary source.

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/liblnx.md` (read 2026-11-23) | TLS slot conventions, critical-section and yield definitions, thread table and priorities, config getters and weak defaults, kthread descriptor and scheduler shims, softirq banks / processing budget / tasklets, workqueue object layout and API behaviour on the SDK work engine, rwsem admission rules, Tiny RCU, notifier details, timer and DMA rules, kfifo allocation, sort variant, defects F1-F5 (fixed here) |
| `clean_dev/linux_modern/worktrees/linux-mainline/lib/sort.c` (Linux, GPL-2.0) | read to confirm the bottom-up heapsort structure (`parent()` arithmetic, leaf-path search, backtrack); the 5.x loop the spec names is reproduced in `src/sort.c` with attribution (mainline 7.x has a later "extract two" variant that was not used) |
| SDK internal header `third_party/nuttx/sched/wqueue/wqueue.h` | declarations only: `work_process(wqueue, wndx, waitbit)`, `g_work_event` |
| SDK headers `nuttx/wqueue.h` (`struct kworker_s`), `nuttx/queue.h` (`dq_queue_t`), `kernel/completion.h`, `linux/{kthread,workqueue,rcupdate}.h`, `freertos/portable/crit_task.h` | struct layouts and prototypes; `portENTER_CRITICAL` already is the spec's "critical section" |
| link of the scratch loader copy without the nine vendor archives (`scratchpad/cleanroom-20261123/nolibs-link2.log`; linker diagnostics on `built-in.o` + `libkernel.a`, both built from SDK source) | the list of 19 symbols the SDK kernel needs from liblnx: `__do_softirq`, `blocking_notifier_call_chain`, `blocking_notifier_chain_register`, `buses_init`, `cond_resched`, `del_timer`, `devices_init`, `dma_map_single`, `dma_unmap_single`, `idr_init_cache`, `__kfifo_in`, `__kfifo_out`, `mod_timer`, `platform_bus_init`, `rcu_init`, `softirq_init`, `sort`, `spawn_ksoftirqd`, `workqueue_init` |
| `nm --defined-only` of `output-bl/staging/usr/lib/libkernel.a` (built from SDK source, not a vendor archive) | which compat-header functions the kernel already defines |
| SDK headers `third_party/linux/include/linux/{kfifo,sort,types,timer,notifier,rwsem,sched,dma-mapping,dma-direction,interrupt,idr,jiffies,atomic}.h` | prototypes, `struct __kfifo`, `struct timer_list` (embeds a NuttX `struct work_s`, `timer_pending` tests `work.worker`), `struct rw_semaphore`, notifier structs, softirq numbers, `struct tasklet_struct`, `dma_data_direction` |
| SDK headers `third_party/nuttx/include/nuttx/wqueue.h`, `include/cpu_func.h`, `include/kernel/io.h`, `include/kernel/module.h`, `freertos/...` | `work_queue`/`work_cancel`/`HPWORK`, cache maintenance calls, `PHY_ADDR`/`MIPS_CACHED_ADDR`, `struct mod_init` (initcall signature `int (*)(void)`), FreeRTOS task/semaphore API |
| `output-bl/include/generated/br2_autoconf.h` | `CONFIG_SCHED_HPWORKPRIORITY`, tick rate 1000 Hz |
| public Linux API documentation (kfifo, sort, notifier chains, rwsem, tasklets, streaming DMA) — general knowledge, no code copied | semantics: kfifo power-of-two ring with free-running indices and 1/2-byte record headers; sort = in-place unstable O(n log n) with optional swap; notifier priority order and `NOTIFY_STOP_MASK`; rwsem reader/writer rules; tasklet scheduling rules |

The code was written for this project from the spec text; `sort.c` follows the Linux
algorithm as stated above.

A second link (clean-room liblnx with the vendor USB/audio/video archives) produced the list of
further names quoted in QUESTIONS.md #2 — symbol names only, from linker messages.

Third pass: the revised `re/specs/liblnx.md` (status complete) was read for section 11
(defects F1-F10) and the paragraphs on `schedule_timeout`, kfifo and sort; no code change was
needed (F6-F10 concern parts not provided here).

Fourth pass (audit, 2026-11-27; no library code changed). Read: `re/specs/liblnx.md` sections
1-8, 9.1, 9.3-9.5 (headings and the parts naming linked functions), 10 and 11. SDK source read as
callers or as the engine liblnx drives (not copied): `third_party/linux/init.c`,
`drivers/base/notify.c`, `fs/mount/fs_automount.c`, `drivers/input/input.c`,
`drivers/saradc/hc_key_adc.c`, `drivers/spi/hc-spi.c`, `drivers/mtd/spi-nor/{core,sfdp}.c`,
`drivers/i2c/hc-i2c.c` (call sites only), `third_party/nuttx/sched/wqueue/kwork_{process,queue,
cancel}.c`, `freertos/portable/GCC/MIPS32_HC16xx/{port.c,port_interrupt.c}` (`xPortIsInISR`,
the `__do_softirq` call), `freertos/include/freertos/{FreeRTOSConfig.h,portable/crit_task.h,
task.h}`, `include/kernel/module.h`, `components/ld/ldscript.ld` (initcall order), the loader's
`main.c` and `cmd/upgrade.c` (notifier registration) and the SDK Linux-compat headers named above.
New host test `tests/test_lnx_rtos.c` with models in `tests/harness/lnx_rtos_shim.[ch]`.
Black-box comparison: the openlibs Unicorn harness (`openlibs/tests/harness/mipsemu.py`, its
API only) linked the vendor `liblnx.a` and this archive into emulator images and compared call
traces (stub name and arguments), return values and caller-visible memory for 109 scenarios;
image-internal symbol names were replaced by `<internal>` before anything was printed. What was
seen of the original: the external SDK functions its objects call (stub names, as in an
undefined-symbol list), argument values and string constants passed to them (e.g. the "double
register detected" message the spec already quotes). No vendor code was disassembled, dumped or
read; openlibs sources and FINDINGS.md were not opened.
