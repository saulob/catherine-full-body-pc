# References and provenance

The port reuses the architecture of the author's earlier PS4 ports. Nothing here is decompiled game code.

| Source | What was taken |
| --- | --- |
| [Odin Sphere Leifthrasir PC](https://github.com/saulob/odin-sphere-leifthrasir-pc) at `ec47778` | The base of this tree: loader, boot image format and builders, runtime (`src/runtime_*.c` including the Windows guest memory commitment fix, the reader-preferring memory lock, red-zone protection), crash and hang reports, session logs, the shadPS4-derived video core with its modernization and fixes (`gpu/`), the TRG launcher host, settings, placement and GPU selection, PKG unpacking and installation, scripts and tools, focused tests |
| [Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc) | MOVBE/BMI1 emulation and its CPU check (`src/isa_emulate.c`, `tests/isa_tests.c`), Sysmodule and AppContent provider (`src/runtime_content.c`, without its parameter profile), the offline NpTrophy contract of its bootstrap commit `d162965`, the minidump writer of `18b4e35` (`src/crash_dump.c`) |
| [Alienation PC](https://github.com/saulob/alienation-pc) | Crash dump pairing and checks of `4d3952a8` and its later fixes (exact `_N` names, whole-stream layout, recheck before reading, a dump keeps its log number: `launcher/crash_session.cpp`, `src/runtime_log.c`); the startup phase kept for the crash report (`src/startup_stage.c`) |
| MediEvil PC (`referencias-ps4/medievil_pc`, the lineage of both ports) | `runtime_extra.c` contracts for SDK 5.x `libc.prx` start-up, POSIX rwlocks, VoiceQoS and the offline dialogs and console features (`src/runtime_extra.c`) |
| [shadPS4](https://github.com/shadps4-emu/shadPS4) at `a808e762` | Semantics for Zlib, POSIX semaphores, Font scissor/DPI/point scale, RFC 3339 time and NetCtl results; the aerolib NID names (`src/import_names.inc`); the video core itself (`gpu/VENDOR.txt`) |

## Not taken

Game-specific or out of scope for the first boot:

- Odin: render resolution and aspect ratio patch sites, Skip intro, Xbox controller prompts (CPK patching), local
  trophies and the Trophies page, menu/subtitle language selection, the self-updater and release packaging, Linux and
  AppImage packaging, the launcher header art and application icon. The launcher keeps no FSR, RCAS, SMAA, texture
  filtering, presentation, render resolution, frame counter or title readout options, and the renderer no longer reads
  them from `cfb.ini` (their code stays in the video core at its defaults: off, letterboxed, native).
- Dragon: cheats, ultrawide hooks and capture, voice and startup-save hooks, guest hooks, arachnophobia mode, AMD water
  fix, the overlay-compatible game process, Android and Linux work, module diagnostics, the temporary stall telemetry
  of `742e41e0`.
- Alienation: the Bug Report page, the lobby Worker's report and minidump upload, storage and dashboard download. This
  port has no reporting backend yet; a crash report is prepared locally and nothing is sent.

## Identifiers

`cfb` replaces Odin's `osl` (and Dragon's `dcp`) in file names, symbols, environment variables (`CFB_*`), thread names
and the boot image magic (`CFBBOOT1`). Local changes in the video core are marked `cfb:`.
