# libviddrv_h264dec — sources consulted

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libviddrv_h264dec.md` (partial; read 2026-11-23) | plugin record and `viddec_h264_attach` (2.1), decore command table (2.2), register map and field layouts (4.1, 4.2), command-queue record format and wait records (4.3), per-slice order (5), storage-slot / reference-map / weight-table / scaling-list encodings (6), bit-offset rule (7), SPS/PPS storage and rejection rules, scaling-list syntax, matrix selection, slice-header first part, dec_ref_pic_marking, activation and the "stream changed" test (8.1), the bit-reader rules (8.2), frame-buffer geometry (9), test vectors (10): bit-reader table, MMCO overflow, queue vectors 1-5, the 1280x720 per-picture example |
| ITU-T Recommendation H.264 (public standard) | syntax and semantics of SPS (7.3.2.1, incl. VUI Annex E.1 and HRD E.1.2), PPS (7.3.2.2), slice header (7.3.3), ref_pic_list_modification (7.3.3.1), pred_weight_table (7.3.3.2), dec_ref_pic_marking (7.3.3.3), scaling_list (7.3.2.1.1.1), zig-zag scans (8.5.6), default scaling lists (Tables 7-3, 7-4), sample aspect ratio table (Table E-1), picture order count types 0/1/2 (8.2.1) |
| JM reference decoder semantics, as described in the spec | scaling-list delta arithmetic (stated in the spec itself; no JM source was opened) |
| SDK headers | none needed beyond the clean-room libviddrv registry prototypes |

The default scaling lists and the 8x8 zig-zag scan were written down from the standard's
tables (from memory, cross-checked by deriving the raster form); no third-party source file was
opened for them.

Not used: the vendor `libviddrv_h264dec.a` or any object code from it, anything under `re/`
other than `re/specs/`, `clean_dev/linux_modern/vfh264/` (excluded), FFmpeg or JM source code.

## November 27

- `specs/libviddrv_h264dec.md` §§4–7, 9 and 10 supplied the VE register order,
  field layouts, storage ordering, queue waits, bitstream window rules and IDR
  example used in `src/h264_picture.c` and its tests.
- `specs/libviddrv/viddec-boot.md` and its embedded synthetic stream in
  `vectors/viddec-boot.json` supplied the packet and delimiter cases. The host
  FFmpeg `trace_headers` filter independently checked the two slice-header
  lengths on that fixture. No FFmpeg implementation source was used.
- `specs/libviddrv_h264dec_status.md` supplied command 7's field ownership,
  milestone bits, mode mapping, queue/EOS and timestamp semantics.
  SDK public declarations in `hcuapi/vidmp.h` and `hcuapi/avsync.h` supply the
  record type and conversion ABI. The status acceptance cases are new and
  derived from the spec. All test surfaces and clock replies are modeled.
- Build and link inputs for the SDK check were clean-room source and archives,
  SDK headers and the cross toolchain. No private reference implementation,
  private replay harness, vendor archive or device was used in this pass.

## November 27, playback (decoder instance, frame stores, VE, display source)

- `specs/libviddrv_h264dec_playback.md` (all sections, including 4.4 as added
  during this pass) supplied the instance creation order, the single decoder
  pool and its layout, the quick-mode picture-end rule, the per-picture direct
  VE accesses, the completion check (16-bit MB_COUNT, 8-bit MBA row), the
  release stop sequence, the display pull source (`hc_dis_win_mode` record
  order, request/release semantics, retirement inside request), the status
  values and the worker's name, stack and priority. `src/h264_player.c`,
  `src/h264_ve.c`, `src/h264_plugin.c` and `include/cr_vdec.h` follow it.
- `specs/libviddrv/vectors/h264-boot-playback.json` (five variants) is the
  acceptance data: `tests/h264_playback_steps.py` takes the loader-side
  schedule from it, `tests/test_vid_playback.c` runs that schedule on the
  clean-room stack and `tests/h264_playback_compare.py` compares every queue,
  decoder access, display interrupt, picture and status record with it.
- ITU-T H.264 (public standard): reference marking 8.2.5, list construction
  and modification 8.2.4, picture boundaries 7.4.1.2.3 and 7.4.1.2.4, Table
  A-1 (MaxDpbMbs), for `src/h264_dpb.c` with the spec's section 9 output rule.
  ISO/IEC 14496-15 5.2.4.1 (avcC layout) for container extradata.
- How the original was studied: a separate dirty side read the
  decompilation and Ghidra output of the boot prebuilt `libviddrv.a` and
  `libviddrv_h264dec.a` and ran both under emulation with the loader's
  `kshm.o`; it wrote the spec above and its vectors. This side asked it four
  written questions (the first IDR's display timing; the VC write-back,
  +0x194 and +0x1EC rules and what arms the first request; the contents of
  the display-init tables; a vendor-internal name in the vectors, removed).
  The answers came back as spec text (section 4.4) and vector data. This side
  opened nothing under `re/` except `re/specs/`, no vendor archive, object,
  decompilation, Ghidra output or emulation harness, and not the dirty
  side's working log.
- Where the spec and the vectors disagree, the vectors were followed and the
  difference is recorded in STATUS.md section 9.

## November 28, release timing (semi-dirty black-box run)

Under the project rule of 28 November the original was run as object code next to this
archive (see libviddrv/SOURCES.md, "November 28"). Its release (decore 1) took 5 ticks in the
model, the `hc_osal_task_sleep(5)` of spec section 5; `h264_player_release` now sleeps 5 ms
before stopping the VE, so the display release comes as late as the original's and the
loader's Linux hand-off meets the same line-meet interrupts (emulator schedules `busy`,
`busy-nogap`, `linux`: identical register traffic, reads included).

## November 28, afternoon (clean10b): rotated and mirrored output (provenance corrected 2026-12-08)

Written on 28 November from a dirty-side H.264 decoder note and the emulator's register trace of
the vendor video libraries, before the spec had text for it (STATUS.md, clean-room record,
"Provenance of the 2026-11-28 fixes"). Since 2026-12-08 it is covered by, and cited to,
`specs/libviddrv_h264dec_playback.md` section 10:

| change | spec | test |
|---|---|---|
| `src/h264_player.c`: copy decided per picture from the packet header (u16 at 12, 14); INIT fields alone make none (`rotate_by_cfg` 0, the loader's case) | 10.1 | `t_rotated` runs 2 and 3 |
| `h264_ve_scaler` (`src/h264_ve.c`): copy Y, copy C, width, orientation before the kick; `h264_reg_ctrl` (`src/h264_hw.c`) CTRL bit 8 | 10.2 (first table and the paragraph after it) | `t_rotated` |
| `h264_orientation`: 0x08000000 / 0x10000000 / 0x18000000; mirror 2 as the "may be fixed" form (XOR 0x18000000); 90/270 not supported | 10.2 (orientation table, hardware table, "Quirk") | `t_orientation` |
| copy buffers: one per frame buffer, inside the decoder pool, not overlapping anything | 10.3 (requirements) | `t_rotated` (the display scans only copies) |
| the main layer shows the copy | 10.4 | `t_rotated` |

Choices against the spec: mirror 2 takes the permitted fix (the original adds no bit); with
`rotate_by_cfg` = 1 the INIT fields are used, a case the spec's runs do not cover (QUESTIONS #41).
Read for this entry on 2026-12-08: playback spec section 10 and the dirty side's hand-off note
(private workspace). Not opened: the notes, captures, traces and probe
scripts the spec names in its provenance lines.
