# Custom bootloader (hcboot) — build pipeline validated NO-FLASH (2026-06-23)

Goal: prove we can build a correct custom bootloader for the VF320 / HiChip D3100,
**without flashing** (flashing boot is the one true brick-risk). Result: ✅ proven.

## Boot RAM load address = 0x826d0000
`= 0x80000000 | HCRTOS_BOOTMEM_OFFSET (0x26d0000)`. Derived 3 ways (all agree):
1. Our DTS `memory-mapping/bootmem` node: `reg = <0x26d0000 0x2000000>`.
2. Formula: `(sysmem 0x46d6270 − bootmem 0x2000000) & 0xffff0000 = 0x26d0000`.
3. D3100 datasheet: 16-bit DDR2/DDR3, **128 MB** (consistent with the above).

### Confirmed BY COMPARISON to the factory boot (the no-guess proof)
- OUR `hcboot.out`: `start address 0x826d0000`, `.text VMA = 0x826d0000`, and
  `lui t0,0x826d` / `lui t1,0x826d` in the code.
- FACTORY boot stub (in `VF320_FACTORY_GOOD…bin` boot partition): disassembles to
  `lui k0,0x826d` @0x3104, `lui v0,0x826d` @0x336c, `lui a0,0x826d` @0x33d0.
- => both load/target **0x826d0000**. Address validated against the real device.

(Boots are NOT byte-identical: ours is leaner, carries our kernel mods e.g. the
persmem clamp, and lacks the outer `a5a55a5a` partition wrapper. That's expected;
byte-identity across two different builds was never the goal — the load address was.)

## The blocker we solved
The hc16xx `db` DTS is FLATTENED (hardcoded memory nodes), so unlike the c3/hc15xx
DTSes it never `#define`s `HCRTOS_BOOTMEM_OFFSET`. The apps-bootloader load-addr
pre-hook needs that macro → "HCRTOS_BOOTMEM_OFFSET undeclared". Fix: added
`#define HCRTOS_BOOTMEM_OFFSET (0x26d0000)` near line 1 of
`board/hc16xx/common/dts/hc16xx-db-d3100-v10.dts` (harmless/unused for the firmware).

## Build steps (to reproduce / for a future real flash)
```
cd $AVP
cp output/.config $P/backups/fw41_cast_defconfig_dotconfig.bak          # back up firmware config
make hichip_hc16xx_db_d3100_v10_projector_cast_bl_defconfig             # factory-matching bl config (APPS_NAME=hcboot)
rm -f output/build/kernel/.stamp_built .stamp_target_installed .stamp_staging_installed   # MUST rebuild kernel for bl
CMAKE_POLICY_VERSION_MINIMUM=3.5 nice -n12 make -j$(nproc)
# artifacts: output/images/hcboot.bin (compressed ~382KB), hcboot.uncompress.bin (~980KB),
#            output/build/apps-bootloader/hcboot.out (ELF)
```
WITHOUT the kernel rebuild, the stale FIRMWARE libkernel.a links into hcboot →
~74 undefined audio/video driver refs (i2so/i2si/pcm/tdm/ntfs/tv_decoder…).

Saved candidates: `images/bootloader/hcboot_candidate_compressed_load0x826d0000.bin`,
`images/bootloader/hcboot_candidate_uncompressed_load0x826d0000.bin`.

## Recovery for a future REAL flash (so a bad boot isn't a permanent brick)
- D3100 datasheet §2.4.1: on-chip **ROM boot loader supports UART/USB code upgrade**
  — a maskROM path INDEPENDENT of the flashed bootloader. Recoverable via UART/USB.
- Held-key `0x201` USB recovery runs FROM the flashed boot → only saves a bad MAIN-fw
  flash, NOT a bad bootloader. So for boot, rely on the maskROM (UART/USB) + programmer.
- Deployed boot must be wrapped: 16 zero bytes + `a5a55a5a`@0x10 + size@0x20 + blob
  (factory blob size 0x750e0). Our raw hcboot.bin needs this wrapper added for flashing.

## Status
NOT flashed (no-flash validation only). Device still on #41, untouched. Firmware
config restored (output/.config → projector); a future firmware `make` rebuilds the
kernel bl→fw. Do a real boot flash only in a programmer-backed session (Linux port).

Tooling: objdump = `mips-mti-elf-objdump` (NO `-gcc-` variant!); raw disasm
`-b binary -m mips:isa32r2 -EL`. nm = `mips-mti-elf-gcc-nm`.

---

## 2026-06-23 UPDATE — flashable FORMAT, OTA-boot mechanics, channel-proof

### CRITICAL format correction (the raw candidate was NOT flashable)
`images/hcboot_candidate_*.bin` (= `output/images/hcboot.bin`) is the **raw self-decompressing
wrapper, starting with CODE at offset 0 — it has NO pre-boot header** → flashing it = brick
(the mask-ROM needs the header). The **flashable boot-partition image is `bootloader.bin`** =
`<patched ddrinit.abs prefix with the pre-boot header>` ++ `hcboot.bin`.

### Recipe (post-build.sh:115-147)
```
ddrconfig_modify --input board/hc16xx/common/ddrinit/hc16xx_ddr3_128M_1066MHz.abs \
  --output <patched.abs> --size <hcboot.bin size> \
  --entry <hcboot.out Entry> --to <hcboot.out Entry> --from 0xafc03000 \
  --dtb output/images/dtb.fixup.bin --portA 1 --portB 1 --irq 300 --sync 1000
cat <patched.abs> output/images/hcboot.bin > bootloader.bin
```
Pre-boot header the mask-ROM reads: magic `5a5aa5a5`@0x10, size@0x20, **to@0x24**, from@0x28
(`0xafc03000` = SPI-NOR XIP src, flash off 0x3000), **entry@0x2c**, ports@0x30, irq@0x34,
sync@0x38, spi/clocks@0x40+ (50 MHz, scpu 800 / mcpu 900). `ddrconfig_modify` converts the
hcboot.out entry KSEG0→KSEG1 (0x8→0xa).

### Open Q#2 RESOLVED (the 0xa2810000 vs 0x826d0000 "discrepancy" was a non-issue)
- `0x826d0000` = decompress TARGET (bootloader-proper `__RAM_BASE`) — a separate stage.
- `to/entry` in the header = where the mask-ROM loads the **compressed wrapper** = `hcboot.out`
  link addr | KSEG1. Factory wrapper = `0x82810000`→`0xa2810000`; **our build's wrapper =
  `0x827c0000`→`0xa27c0000`**. Differs ONLY because the wrapper load addr (VMLINUZ) is
  build-size-dependent. Self-consistent; both addresses exist in both builds.

### Verified G1 artifact (correct format, NOT yet proven to boot)
`images/bootloader/bootloader_custom_2026-06-23.bin` (394544 B) + `images/bootloader/ddrinit_patched_2026-06-23.abs`.
Header verified: `to/entry=0xa27c0000`, size=0x5d540, from=0xafc03000, **clocks/ports identical
to factory**. Carries our Jun-23 hcboot. **STILL UNPROVEN — never booted (gate G2).**

### On-device OTA boot-write mechanics (pre-flight w3z44b858 + hcfota.c RE)
- `otapush <size>` (telnet:23) → RAM-buffer → `hcfota_memory` → `hcfota_internal`. The upgrade
  loop (`hcfota.c:1622`) writes **ONLY `entry_type==NORMAL` (=0)** entries. The boot partition's
  NATIVE entries are **etype=2 (DDRINIT) + etype=3 (BOOT)** = HCProgram/programmer-only,
  **SKIPPED on-device**. So WiFi-OTA can write boot ONLY via a **synthetic NORMAL entry**
  (dev_type=SPINOR, off_in_dev=0x0, len, erase_length, enable=1) — no protection on offset 0
  (`mtd_nor` = whole 16 MB chip).
- `hcfota_check` (CRC32 over header[0:0x40]+payload, `:1549`) runs **before** any erase/write →
  corrupt image = **zero-write safe abort**. Header gates: `0x05` compress=0, `0x06`
  ign_ver_chk=1 (accept), `0x07` ign_ver_upd=0 (preserve persmem), **`0x35` erase_nor_chip=0
  MANDATORY** (=1 wipes the whole chip first). Entry: `erase_length`@`0x0C`, off_in_dev@`0x14`.
- `hcfota_write_mtd_nor`: bulk blocks `memcmp`-skip identical content (no erase/write); the
  straddling tail block does **read-modify-write** (preserves the non-target part, e.g. hrxkey)
  IF erase_length stops at the partition boundary. Write is **LIVE during otapush** (no staging)
  → per-block erase window = brick on power/WiFi loss; held-key 0x201 USB recovery can't fix a
  bad boot (runs FROM it).

### Channel-proof (2026-06-23) — WiFi-OTA boot pipe validated at ZERO risk
`images/ota/hcfota_channelproof_boot90k.bin`: synthetic NORMAL boot entry, off=0x0,
len=erase_length=**0x90000 (64 KB-aligned)**, data = `factory_boot_partition.bin[:0x90000]`
(byte-identical to the live device boot → ALL bulk blocks memcmp-skip → **zero erase/zero
write**, no tail fragment). Pushed via `otapush` → device **accepted + CRC-passed + rebooted**
(uptime ~276 s afterward) + came back on #41, same IP. Proves the pipe (accept/CRC/entry-
recognition/process/reboot) without touching boot. The actual erase+program is the only thing
NOT exercised (intentionally — it's the unrecoverable-risk part).

### Custom-boot flash = STILL NO-GO until the dongle (gate G2)
Our hcboot is UNPROVEN (never booted) and a bad boot is unrecoverable without the HDMI-UART
dongle. When the dongle is available, flash via **HCProgram (UART, the etype 2/3 programmer
path, recoverable; do `Flash Dump` first)** — NOT WiFi-OTA. See `docs/build/FLASH_TOOLCHAIN_2026-06-23.md`
+ `docs/firmware/HCRTOS_SYSTEM_MAP.md`.

---

## 2026-06-23 — CUSTOM BOOTLOADER FLASHED via WiFi-OTA AND BOOTED ✅ (gate G2 CLOSED)

Go-ahead given (dongle arriving next day as a safety net; factory dump preserved for revert).
We flashed the custom bootloader over WiFi-OTA and **it booted fully** — the custom hcboot is now PROVEN.

**What was flashed:** `images/ota/hcfota_CUSTOMBOOT_2026-06-23.bin` (459840 B). One enabled synthetic NORMAL
entry: dev_type=SPINOR, `entry_type=0`, `off_in_dev=0x0`, `length=erase_length=0x70000` (7×64 KB,
block-aligned, stops before hrxkey@0x96000); data = `bootloader_custom_2026-06-23.bin` (0x60530) +
0xFF pad to 0x70000. Header: compress=0, ign_ver_chk=1, ign_ver_upd=0, all erase-chip flags=0; both
CRCs recomputed. All 22 pre-push gates passed.

**Push:** `{ printf 'otapush %d\n' 459840; cat hcfota_CUSTOMBOOT_2026-06-23.bin; sleep 50; } | nc <projector-ip> 23`
(static-ARP first). Device CRC-passed → wrote the 7 boot blocks → `hcfota_reboot`.

**Result (verified):** device came back (8/8 ping), `uptime ~225 s`, `build #41 git ef6f1cf`, and the
full boot log shows a clean boot through OUR bootloader → firmware: flash geometry, `[VF320-PM]`
persmem clamp, pq/GE init, ramdisk mount, "Welcome to Hichip world!", LVGL 1280×720, display+rotate,
hdmirx. The factory boot (first 7 blocks incl. header@0x0 + wrapper@0x3000) was overwritten, so the
device is unambiguously running our custom `to/entry=0xa27c0000` loader.

**State now:** device runs custom hcboot + #41 firmware, fully functional. The ENTIRE chain
(bootloader + kernel + firmware) is now replaceable-from-source AND proven on hardware.

**Revert to factory boot** (if ever needed): same OTA method with `images/bootloader/factory_boot_partition.bin`
(off=0x0, len=erase=0x90000), or the dongle/HCProgram with the factory dump. **Recovery still
recommended-but-unproven** until the HDMI-UART dongle is actually used once (do a `Flash Dump` golden
backup when it arrives).

---

## 2026-06-23 LATE — custom boot has NO DISPLAY; reverted to factory (device working)

The custom boot booted firmware fully (wifi/telnet/UI pipeline) but the **LCD panel stayed dark**
(backlight on, no image). Root cause (high confidence): our `db_v10_cast_bl` was built **without
`CONFIG_DRV_LCD_DEV`** → `/dev/lcddev` absent → the bootloader's `open_boot_lcd_init` →
`ioctl_lcd_init_all` (panel SPI-init via lcd-onlyspi GPIOs + LVDS + VGH/VGL/VCOM power) never ran. The
firmware does NOT bring up the panel itself (it has no `DRV_LCD`; relies on the bootloader; the panel
node is `lcd { lcd-map-name="lcd-onlyspi" }` + `lvds@0xb8860000`).

**Fix attempt (insufficient):** added `CONFIG_DRV_LCD=y` + `CONFIG_DRV_LCD_DEV=y` to the bl defconfig
(matching working sibling `db_v30_cast_bl`), rebuilt (lcddev/`open_boot_lcd_init`/`lcd_set_gpio_power`
symbols confirmed present), reassembled `bootloader_custom_lcdfix.bin` (to/entry `0xa27d0000`), flashed
`hcfota_CUSTOMBOOT_lcdfix.bin` (OTA CRC-verified, progress 0→100%, `hcfota returned 0`, booted #41) —
**still no image.** So `lcd-onlyspi` needs MORE than DRV_LCD_DEV (likely `lcddev->disdev`==NULL → a
specific registered panel driver, OR the factory bl differed beyond this). Cannot confirm without the
**bootloader serial log** (no serial access tonight).

**Reverted to factory boot:** `hcfota_FACTORY_revert.bin` (factory_boot_partition.bin[0:0x90000] @
off=0x0, len=erase=0x90000, all 18 gates, CRC-verified 11→100%, `hcfota returned 0`) → device booted
#41, factory bootloader restored.

**NEXT (dongle day):** (1) `Flash Dump` golden backup; (2) capture the **bootloader serial log** over
the HDMI-DDC UART to see the exact panel-init failure (`disdev ==NULL`? `/dev/lcddev` open? timing?);
(3) select the correct panel driver/config; (4) ONE clean reflash with recovery in hand. Do NOT
reflash a custom boot until the panel path is confirmed via serial. Artifacts:
`images/bootloader/bootloader_custom_lcdfix.bin`, `images/ota/hcfota_CUSTOMBOOT_lcdfix.bin`,
`images/ota/hcfota_FACTORY_revert.bin`.

---

## 2026-06-23 LATER 2 — NO-DISPLAY ROOT CAUSE + FIX (onlyspi panel driver), packaged for one-shot flash

Offline RE of the decompressed factory bootloader nailed it. Decompressed via python lzma
(FORMAT_ALONE, LZMA stream at file off 0x5e48 in factory_boot_partition.bin) →
`scratchpad/factory_bl_uncompressed.bin` (0x132adc).

**Root cause:** the factory bl contains an **`onlyspi`** panel driver that registers an `lcd_map`
named **"lcd-onlyspi"** — matching our DTS `lcd { lcd-map-name = "lcd-onlyspi" }`. Our **hclinux SDK
tree dropped `onlyspi`** and kept only the refactored **`univdev`** (registers "lcd-univdev",
spidev + DTS `lcd-init-sequence` binding). So `lcddev`'s `lcd_map_get("lcd-onlyspi")` returned NULL
(`disdev == NULL`) → the panel was never initialised. Enabling `DRV_LCD_DEV` gave us lcddev but no
matching panel map. The factory DTB is byte-identical to ours (no `lcd-init-sequence` in DTS — it was
hardcoded in the driver).

**The panel is trivial.** `onlyspi_display_init` (factory VMA 0x8270e448, disassembled) does ONLY
GPIO power/reset/standby + delays — **no SPI command sequence**, never opens /dev/spidev, no clocking:
1. cfg sck(0x93)/mosi(0x92)/cs(0x90)/stbyb(0x98) as output; drive all HIGH.
2. reset(0x99): HIGH→500ms→LOW→500ms→HIGH→500ms.
3. 10 ms settle.
4. STBYB = !default_off (DTS has `default-off` → ends LOW; the panel/backlight then come up via the
   separate `lvds@0xb8860000` + `/dev/pwm0` path).

**Fix written + built + packaged:**
- New driver `components/kernel/source/drivers/lcd/display/onlyspi.c` — faithful GPIO port, registers
  `lcd_map` "lcd-onlyspi", prints `[VF320] lcd-onlyspi init`.
- Wired: `CONFIG_DRV_LCD_ONLYSPI` in `drivers/lcd/Kconfig`, `display/onlyspi.o` in `drivers/lcd/Makefile`,
  and `CONFIG_DRV_LCD_ONLYSPI=y` in the bl defconfig (alongside `CONFIG_DRV_LCD=y` + `CONFIG_DRV_LCD_DEV=y`).
- Built clean: `onlyspi.o`, symbols `onlyspi_display_init`/`onlyspi_map`, and the "lcd-onlyspi" string
  confirmed present in the new hcboot. Reassembled `images/bootloader/bootloader_custom_lcd2.bin` (entry 0xa27d0000)
  and `images/ota/hcfota_CUSTOMBOOT_lcd2.bin` (off=0x0 len=erase=0x70000, all gates OK) — **READY**.

**NEXT (dongle day):** Flash-Dump golden backup → flash `images/ota/hcfota_CUSTOMBOOT_lcd2.bin` via WiFi-OTA
→ check the projector image. The `[VF320] lcd-onlyspi init` line will appear on the bl serial (HDMI-DDC
UART) if you want runtime confirmation. High confidence — faithful replication of the factory driver.

---

## 2026-06-26 — ✅ SOLVED: NO-DISPLAY ROOT CAUSE = PANEL STANDBY (STBYB low). FIX = lcd4 (PROVEN on HW)

UART connected + live telnet `mem`/`poke` on the running device cracked it. **The image now displays on
our custom bootloader.** Two earlier hypotheses this session were WRONG and are recorded so we don't
revisit them:
- ❌ "reset pin swapped" (a review mis-mapped factory struct `+0x20`→`sck`). REFUTED by disasm:
  factory `onlyspi_probe` reads the DTS **`reset`** prop (GPIO 0x99) into `+0x20`, and `onlyspi_display_init`
  pulses `+0x20` — i.e. it pulses `reset`=0x99, EXACTLY like our onlyspi.c. Reset was always correct.
- ❌ "backlight PWM 0%" (lcd3). REFUTED on hardware: live PWM0 duty reg `0xb881841c` read `0x05470000`
  = **100% duty, channel enabled** (the firmware sets it at runtime). The LED light engine was ON the
  whole time (white light visible at the lens). Backlight was never the cause. `lcd3` shelved; its
  `101→100` backlight tweak was kept anyway (harmless — makes the boot logo backlit).

**REAL ROOT CAUSE (hardware-proven):** our custom bootloader leaves the panel in **STANDBY**. Pin
**STBYB = pad 0x98** (driven via `sys_lvds_gpio` reg **`0xb8800174` bit24**, see `lcd_main.c`
`lvds_gpio_set_*`): ours = LOW (standby), factory = HIGH (active). The LVDS/DE pixel pipeline streams
fine in both (LVDS block `0xb8860000`=`0x00030000` identical; DE counter `0xb8808008` free-running in
both) — the panel was just parked in standby → light passes through unmodulated → "white glow, no image".

Proof chain (all on the live device):
1. Diffed display regs of our (black) boot vs a re-flashed FACTORY boot → only real delta = `0xb8800174`
   (ours `0x023d0000`, factory `0x033d0000`, i.e. bit24/STBYB).
2. On the WORKING factory boot, `poke 0xb8800174 0x023d0000` (STBYB low) → **image vanished**;
   `poke ...0x033d0000` (STBYB high) → **image returned**, confirmed on the wall. STBYB is the gate.
3. lcd-power GPIO 0x64 (`0xb8800354` bit4) is LOW on BOTH factory and ours → not the cause.

Why ours differs: our `onlyspi_display_init` (a faithful factory port) ends STBYB = `!default_off` = LOW
(DTS marks the panel `default-off`). The factory boot RAISES STBYB later via its LVDS power-on step; the
hclinux apps-bootloader has **no such step**, so STBYB stayed LOW forever.

**THE FIX (lcd4):** `components/kernel/source/drivers/lcd/display/onlyspi.c` — final step now drives
`onlyspi_pin_set(onlyspi.stbyb, 1)` **unconditionally** (panel OUT of standby) instead of `!default_off`.
This is a KERNEL driver → required a kernel rebuild + hcboot relink. Verified in the binary: tail of
`onlyspi_display_init` is `lw a0,20(s0); jal onlyspi_pin_set; li a1,1` (stbyb←1, no conditional). Source
preserved in `fixes/onlyspi.c` + `fixes/backlight.c.patch`.

Packaged + flashed (same validated pipeline as lcd2):
- `images/bootloader/bootloader_custom_lcd4.bin` (396608 B) — header byte-identical to lcd2 except size@0x20;
  to/entry `0xa27d0000`, from `0xafc03000`, ports 1/1, irq 300, sync 1000, 50 MHz, scpu800/mcpu900.
- `images/ota/hcfota_CUSTOMBOOT_lcd4.bin` (459840 B, md5 cf25b098e6e4ea81de766d8a0b9017cd) — lcd2 header+entry
  table verbatim, boot payload swapped, 2 CRCs recomputed (lcd2 CRCs reproduced bit-exact first as the
  validation gate). entry5 en=1 etype=0 off=0x0 len=erase=0x70000, erase_chip=0, ign_ver_upd=0.

**RESULT:** flashed lcd4 via WiFi-OTA (`hcfota returned 0`), device rebooted, `0xb8800174`=`0x033d0000`
(STBYB HIGH on our custom boot), **the projector image was confirmed to work.** The full chain
(custom hcboot + kernel + #41 firmware) is now PROVEN end-to-end with a visible picture.

**Flashing policy:** from now on always ship/flash WITH the bootloader (the custom
hcboot carries this STBYB fix in its kernel; a firmware-only OTA onto the *factory* boot would still work,
but our canonical build is bootloader+firmware). Both WiFi-OTA and UART/HCProgram are valid channels.
Revert if ever needed = `images/ota/hcfota_FACTORY_revert.bin`. Recovery: HDMI-DDC UART + factory dump.
