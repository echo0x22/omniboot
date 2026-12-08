# OmniBoot 2611171202 (2026-11-17): 2611171201 with DDR3-1066 (rollback from 1200)

**Status: host-built and host-verified. NOT flashed, never run.** Why: DDR3-1200 looked unstable
under DMA load (ClassiCube render stop, Wi-Fi wedge, hard hang on video start, 2026-11-17 ~11:20–11:40).

| File | sha256 |
|---|---|
| `HCFOTA-boot-fastboot-ddr1066-v4.bin` (version **2611171202**) | `38407d1475d8226ea675ee4c2f07ca4a4a2108edf76240c5559d2a4a1ca58498` |
| `bootloader-region-1066.bin` (flash 0x0–0x80000, CH341A-ready) | `ab43429d595c376d88401bf3ccd8007fae5469e23ac2589cc2bf01a436a18452` |

**Code:** identical to 2611171201 (fast boot, dimmed logo hand-off, chime level table,
`vf320.loader`) except `VF320_LOADER_VERSION` (`src/main.c.patch`). The symbol diff is empty. The
decompressed images differ in one code byte (the constant) and 72 bytes of embedded build-dir paths
(`build3` → `build4` in `__FILE__` strings).

**DDR header:** the golden 1066 prefix (same as dump1 and the stable 2611171100). `vf320.loader` will
read `OmniBoot 2611171202 · DDR3-1066`: the loader identifies the blob by CRC `b7349d2c`.

**Verification (`verification.json`, 15 checks, `src/package_v4.py`):**
- **DDR blob:** the init area 0x100..0x3000 is byte-identical to the vendor
  `hc16xx_ddr3_128M_1066MHz.abs`, with CRC = the DDR3-1066 signature.
- **Header:**
  - 0x40..0x3000 = golden = dump1;
  - vs dump1 / 2611171100: only the size word differs;
  - vs the installed 1200 region: the size word plus exactly the bytes where the vendor 1200 and
    1066 blobs differ, now carrying 1066;
  - entry unchanged (0xa2800000).
- **Package:**
  - header and payload CRCs; version 2611171202 > 2611171201;
  - one enabled entry (flash 0x0, 0x80000, erase 0x80000) whose payload equals the region;
  - vs dump1's package only CRCs, version and boot payload differ.
- **Memory:** the decompressed image ends `0x827f7204`, 36,348 B below the running decompressor; the
  boot region has 49,200 B free.
