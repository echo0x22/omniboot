# libauddsp — sources consulted

| source | what was taken |
|---|---|
| `clean_dev/bootloader/re/specs/libauddsp.md` (complete, read 2026-11-23) | which functions the loader needs; Hermite resampler behaviour (kernel, phase/history rules, formats, saturation, odd behaviours); ratio classification table; per-ratio converter table (block sizes, state indices, scratch use, output counts, return values); `buffer_size_ensure`; `resample_process_multi_times`; `_left` variant; test vectors H1-H5, W1-W4 |
| WebRTC `common_audio/signal_processing` (BSD-3-Clause, public): `resample_by_2.c` (from the Mozilla gecko-dev mirror), `resample_by_2_internal.c/.h`, `resample_fractional.c`, `resample_48khz.c` (from the py-webrtcvad mirror), `LICENSE` | used **unmodified** in `third_party/webrtc/` (the spec states the original is bit-identical to these); downloaded 2026-11-23 with `curl` from raw.githubusercontent.com; SHA-256 of each file recorded below |
| WebRTC `signal_processing_library.h`, `spl_inl.h` (same origin) | the few macro, inline and type definitions copied into the stand-in header `third_party/compat/.../signal_processing_library.h` (BSD-3-Clause, attributed) |
| SDK headers `kernel/drivers/resample.h`, `hcuapi/snd.h` | struct layouts, prototypes, PCM format/access values |

SHA-256 of the vendored files: resample_48khz.c 070839683fa2..., resample_by_2.c 75286f3b6605...,
resample_by_2_internal.c e3a4ac3b3242..., resample_by_2_internal.h f4f84d87cbf1...,
resample_fractional.c 61b4388968b9... (full values: `sha256sum third_party/webrtc/*.[ch]`).
The files' headers refer to WebRTC's `PATENTS` file (an additional patent grant in the root of
the WebRTC tree). It was not downloaded with them and is not included;
`third_party/webrtc/PATENTS-NOT-INCLUDED.md` says so and where to get it (2026-12-08).

Nothing else; no vendor object code, nothing under `re/` except `re/specs/`.

Audit pass 2026-11-27: no change to this library. For the record, the vendor
`aplugin/libauddsp.a` was linked into the emulated *vendor* image of the libauddrv
black-box comparison (see `../libauddrv/SOURCES.md`, audit section); only normalised
outputs were looked at.
