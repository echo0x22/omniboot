# OmniBoot 2611171205 (2026-11-22, v7): DDR3-1066, full chime + smooth fade to black

**Status: flashed, booted, and verified on device (`9110567 05547786 result=0`, boot ID `841903b8-b71c-4343-88cd-c006fd61f9d9`).** Base: 2611171204 (`../2026-11-17-loader-fastboot-v6-ddr1066`).

| File | sha256 |
|---|---|
| `HCFOTA-boot-fastboot-ddr1066-v7.bin` (version **2611171205**, DDR3-1066) | `5d355c8cb9a10a9f0b930f20aa0887eabaaa2a336b2b3ee7f07a29d0c588cf50` |
| `bootloader-region-1066.bin` (CH341A-ready) | `c2006a220754ea4d4990f8a3a131f43d0d8c58fe8c2a4688d0745fbcfe8ced49` |

## Changes vs 2611171204

1. **Full chime while `boot_loop.264` animates (`main.c`):** Replaced the 0.6 s early chime cut (`showlogo_chime_fade_out(600, 1000)`) with `showlogo_chime_wait(4500)` while the H.264 status loop continues animating smoothly.
2. **Smooth 0.72 s fade to black (`boot_fadeout.264`) + pure black hand-off plane (`showlogo.c`):** Once the chime finishes, stops `boot_loop.264`, plays `/etc/boot_fadeout.264` (0.72 s smooth fade to black, matching the HCRTOS path), and parks the 640×360 tile-mode-1 video plane (`Y@0x04B01000`, `C@0x04B3D000`) on pure black (`Y=16, CbCr=128`) instead of freezing on a 45%-dimmed captured frame.
3. **Memory:** Decompressed image ends at `0x827f7544` (**35,516 B** below `0x82800000`, +1,760 B more margin than 2611171204); boot region has **49,712 B** free. All 16 verification checks pass (`verification.json`).
