# libauddrv — sources consulted

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libauddrv.md` (partial; complete for the playback output path; read 2026-11-23, re-read before writing the tests) | everything implemented: link symbols and weak effect hooks (2.1), register blocks (2.2), rate helpers (3), audio PLL DAI (4), I2SO DAI and aliases with the PLL/MCLK/rate table (5), S/PDIF-out DAI with the rate/IEC channel-status table (6), HDMI-audio, PWM-DAC and HTX DAIs/platform (7), card links and PCMI DAI registration (8), I2SO platform: registers, gain table, operations, mute/fade, ring copy, interrupt (9), S/PDIF platform with bypass/PCM/RAW (10), downmix coefficient table (11), interface-only items (12), test vector groups 1-7 (13) |
| `clean_dev/bootloader/re/specs/README.md` | common environment (toolchain, `--whole-archive`, VFS `file_operations` order, ioctl encoding) |
| SDK public headers (declarations only): `hcuapi/snd.h`, `kernel/drivers/snd.h`, `kernel/drivers/platform_register.h`, `kernel/drivers/avinit.h`, `hcuapi/kshm.h`, `hcuapi/avsync.h`, `hcuapi/pinmux.h`, `hcuapi/gpio.h`, `kernel/lib/fdt_api.h`, `kernel/completion.h`, `nuttx/wqueue.h`, `nuttx/fs/fs.h`, `freertos/portable/int_handler.h`, `freertos/portable/crit_task.h`, `kernel/ld.h` + `components/ld/hc16xx/peripherals.ld` (SND0, SND0_DAC, MSYSIO0, SND_INTR) | structure layouts (`struct snd_pcm_params`, `struct i2so_platform_device`, `struct snd_soc_*`, effect structs), prototypes, ioctl numbers, `HPWORK` = 2, `xPortIsInISR`, register base symbols. The host-test copies of these layouts in `include/aud_sdk.h` were typed from the headers |
| SDK callers (allowed reading: code that calls the library's public interface) | `drivers/av/avinit.c` (module table and its `CONFIG_AUDIO_*` guards, weak sink/decoder getters); `drivers/aplatform/i2so_platform_reg.c` (the SDK owns `i2so_platform`: its DAI link list, DT `volume`/`fade-step`); `drivers/aplatform/Makefile` and the other `*_platform_reg.c` headers (which capture symbols they reference); `sound/snd_core.c` (order in which the core calls SRC_SEL, DAI and platform operations; used to order the chime smoke test); loader `cmd/showlogo.c` (`showlogo_play_pcm_chime`: devices, parameters, `dma_size == 4096` check, call order; and that `/dev/auddec` is never opened: `if (0 && acfg)`); loader `main.c` (fast-boot exclude list) |
| SDK configuration | `configs/vf320_omniboot_bl_defconfig` (I2SO + SPO on, all capture off), `output-bl/.config` (SPO off) |

Not used: the vendor `libauddrv.a` or any object code from it, anything under `re/` other
than `re/specs/`, `clean_dev/linux_modern/audio-port/` (evidence and `audio_hw.c` are
excluded; nothing else there was opened), other SDK copies.

## Audit pass, 2026-11-27 (bootloader readiness audit)

| source | what was taken |
|---|---|
| `re/specs/audsink-playback.md` (new since the implementation) | read in full; it describes `/dev/audsink` file transactions. Not implemented: the loader never opens `/dev/audsink` or `/dev/auddec` (`cmd/showlogo.c` keeps its `/dev/auddec` path behind `if (0 && acfg)`; no other loader or SDK kernel caller exists) |
| SDK callers and services (allowed reading, scratch copy `scratchpad/cleanroom-20261123/avp`) | `drivers/av/avinit.c` `clock_init()` (`CONFIG_AUDIO_INIT_CLOCK_SUPPORT`: I2SO 48 kHz HW_PARAMS/START/DROP/HW_FREE, then S/PDIF with its own DMA), `sound/snd_core.c` (whole file: per-ioctl call order), `drivers/aplatform/cs4344-dai.c`, `drivers/pinmux/pinmux.c` (`fdt_get_property_pinmux` returns NULL for an absent property; `pinmux_select_setting(NULL)` returns 0), `lib/fdt/fdt_api.c` (`fdt_node_probe_by_path`: status "disabled" -> -1), `freertos/portable/GCC/MIPS32_HC16xx/port_interrupt.c` (several handlers per IRQ, all called), nuttx `wqueue.h`/`kwork_process.c` (`work_s.worker` cleared before the worker runs), `lib/libc/msleep.c`, `crit_task.h`; `board/hc16xx/common/dts/hc16xx-db-d3100-v10.dts` (audio nodes: i2so okay without mute/fade-step, i2s okay, spdif-out okay, cs4344 okay, hdmi and pcmi* disabled, no pwm-dac) |
| black-box comparison under emulation (auditor, not the implementation channel) | the vendor `libauddrv.a` and `aplugin/libauddsp.a` archive members were extracted with `ar x` and **executed** in the openlibs Unicorn harness (`openlibs/tests/harness/mipsemu.py`, harness file only) next to the clean-room archives, both linked with the SDK files above and a scratch scenario of the boot sequence. Only normalised outputs were compared and looked at: ordered MMIO reads/writes, SDK service calls with arguments, return values, the PCM bytes a modelled DMA reads from the ring, and `i2so_platform_dev`; image-internal names and log strings were masked by the script. No disassembly, symbol listing or other inspection of vendor object code. Scenario and logs: `scratchpad/cleanroom-audit-20261127/audio/diff/` |

Changes made from it (both also follow from spec section 10): the S/PDIF interrupt handler
does nothing at all in bypass (it read the two status registers first), and `hw_free`
unpublishes the event group before deleting it. Tests: `t_spo_platform` in
`tests/test_auddrv.c`.
