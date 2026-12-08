# Release notes

One note per loader build, copied from the release folders of the private workspace
(personal remarks reworded, nothing technical changed), oldest first. The folders also hold the binaries, which are not published; the
SHA-256 values in the notes are theirs. `src/*.patch`, `render/*.png`, `verification.json`
and similar names refer to files in those folders.

Each note was written when the build was finished and before it was flashed, so most of
them say "NOT flashed, never run". What happened afterwards:

| Note | Version | DDR3 | Afterwards |
|---|---|---|---|
| `2026-11-17-loader-quiet-update.md` | 2611171100 to 2611171103 | 1066, 1200, 1333 | 2611171102 (1200 MHz) was installed; it is the base the next note names |
| `2026-11-17-loader-fastboot.md` | 2611171200 | 1200 | installed (base of the next note) |
| `2026-11-17-loader-fastboot-v3.md` | 2611171201 | 1200 | the notes do not say whether it was flashed; 1200 MHz proved unstable under load the same day |
| `2026-11-17-loader-fastboot-v4-ddr1066.md` | 2611171202 | 1066 | installed (base of the next note) |
| `2026-11-17-loader-fastboot-v5-ddr1066.md` | 2611171203 | 1066 | installed (base of the next note) |
| `2026-11-17-loader-fastboot-v6-ddr1066.md` | 2611171204 | 1066 | installed 17 to 22 November |
| `2026-11-22-loader-fastboot-v7-ddr1066.md` | 2611171205 | 1066 | installed on 22 November |

The "Afterwards" column is taken from the later notes and from the project's status
documents, not from flash logs of every step.

Earlier loaders (June to 16 November 2026: the first custom build, the dual-boot loader of
October, the chime and stick-update builds) have no notes in this form; see
[../history/](../history/).

Release 2611231902 corresponds to the current source and overlay. Its boot region has SHA-256 `3c1f081b0f114aafce8de3c5bd13a56a1cc82ac1aee1fec3d4d79827c90347d0`.
