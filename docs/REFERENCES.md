# References and provenance

The port reuses the architecture of the author's earlier PS4 ports. Nothing here is decompiled game code.

| Source | What was taken |
| --- | --- |
| [Odin Sphere Leifthrasir PC](https://github.com/saulob/odin-sphere-leifthrasir-pc) at `ec47778` | The base of this tree: loader, boot image format and builders, runtime (`src/runtime_*.c` including the Windows guest memory commitment fix, the reader-preferring memory lock, red-zone protection), crash and hang reports, session logs, the shadPS4-derived video core with its modernization and fixes (`gpu/`), the TRG launcher host, settings, placement and GPU selection, PKG unpacking and installation, scripts and tools, focused tests |
| [Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc) | MOVBE/BMI1 emulation and its CPU check (`src/isa_emulate.c`, `tests/isa_tests.c`), Sysmodule and AppContent provider (`src/runtime_content.c`, without its parameter profile), the offline NpTrophy contract of its bootstrap commit `d162965`, the minidump writer of `18b4e35` (`src/crash_dump.c`), the TRG download watchdog and address filter of `192c7a49` (`gpu/patches/trg-launcher/0016`, `0017`, without its updater); the launcher's Direct3D 11 renderer with `d3d11.dll`/`dxgi.dll` pinning of `59fa1ec1`, the stepwise Vulkan probe, first-frame renderer validation, `--launcher-renderer software` and the `gpu_probe.pending` marker of `4552ba36`, the probe after the first frames of `fefc78a6` (here in a headless child process that the launcher can stop), the sidebar scrolling of `38cb5e09` (`gpu/patches/trg-launcher/0019`), and the unsupported-build diagnostics of `3c389ebd` and `13ca7007` (a read-only source over a game folder or a loaded package, the executable fingerprint checked inside a package before extraction, update packages without the base game's files, one delimited log block; here built on this port's own boot image builder and locators, `launcher/build_diagnostics.cpp`) with the @UTF table reader of its `cpk_patch.cpp`, metadata only (`launcher/cpk_info.cpp`) |
| [Alienation PC](https://github.com/saulob/alienation-pc) | Crash dump pairing and checks of `4d3952a8` and its later fixes (exact `_N` names, whole-stream layout, recheck before reading, a dump keeps its log number: `launcher/crash_session.cpp`, `src/runtime_log.c`); the startup phase kept for the crash report (`src/startup_stage.c`); the download fixes of `4067053` (curl reaping, `.curlrc`, redirect bodies, status 0) in `0016` |
| MediEvil PC (`referencias-ps4/medievil_pc`, the lineage of both ports) | `runtime_extra.c` contracts for SDK 5.x `libc.prx` start-up, POSIX rwlocks, VoiceQoS and the offline dialogs and console features (`src/runtime_extra.c`) |
| [shadPS4](https://github.com/shadps4-emu/shadPS4) at `a808e762` | Semantics for Zlib, POSIX semaphores, Font scissor/DPI/point scale, RFC 3339 time and NetCtl results; the aerolib NID names (`src/import_names.inc`); the video core itself (`gpu/VENDOR.txt`) |

The launcher's look and its generic pages follow
[God of War: Sons of Sparta PC](https://github.com/saulob/god-of-war-sons-of-sparta-pc) at `d26215d` and
[Shadow of the Beast PC](https://github.com/saulob/shadow-of-the-beast-pc) at `0c4c946`: TRG patches `0003` to `0015`
and `0021` to `0023` (God of War's `0003` to `0015` and `0018` to `0020`, unchanged), the sidebar scrolling of Shadow of
the Beast's `0020` as `0019`, the page icons, nanosvg, the sponsor card, the application icon and
its tool, the palette structure, the controller rebinding page and its capture (`launcher/pad_capture.cpp`,
adapted to this runtime's `CFB_PAD_MAP` mapping) and the default controller layout table, and the Display and Graphics
rows of the video core's options.

## Not taken

Game-specific or out of scope for the first boot:

- Odin: render resolution and aspect ratio patch sites, Skip intro, Xbox controller prompts (CPK patching), local
  trophies and the Trophies page, menu/subtitle language selection, the self-updater and release packaging, Linux and
  AppImage packaging, the launcher header art (the Catherine header art is its own picture, cropped and faded by `launcher/header_art.cpp`, after the Odin and 13 Sentinels `header_art`), and render resolution. The video core's presentation (letterbox or
  stretch), FSR 1, RCAS, SMAA, texture filtering, frame counter and title readouts are read from `cfb.ini` again since
  the launcher modernization, all off by default.
- Dragon: cheats, ultrawide hooks and capture, voice and startup-save hooks, guest hooks, arachnophobia mode, AMD water
  fix, the overlay-compatible game process, Android and Linux work, module diagnostics, the temporary stall telemetry
  of `742e41e0`, the build site scanner and its signature tables (`build_scan*.cpp`): this port has no game-specific
  patch sites to locate.
- Alienation: the Bug Report page, the lobby Worker's report and minidump upload, storage and dashboard download. This
  port has no reporting backend yet; a crash report is prepared locally and nothing is sent.

## Unsupported-build diagnostics: what is still missing

The launcher writes the diagnostics of an unsupported build (format 1, between `UNSUPPORTED BUILD DIAGNOSTICS BEGIN` and
`END`) to the session log, keeps that log, and points the player to **Open logs folder**. Lote 11 integrates them with
the Bug Report workflow: the report attaches the block from the log it was written to, intact and bounded as it is.

## Self-update: what is still missing

The launcher's downloads (`gpu/patches/trg-launcher/0016` to `0018`) are ready for an updater: finite limits, bounded
retries, one deadline, redirect and header rules, a private `.part`, one writer per destination and a `verify` hook
that runs before the destination is replaced. Nothing calls them yet. Porting Alienation's updater (`launcher/updater`,
`launcher/update_config.cpp`, its helper and `docs/release.md`) needs, in this order:

- An official packaging script and its asset names (Alienation: `tools/package.ps1`, `tools/check-release-folder.ps1`),
  with `CFB_PORT_VERSION` as the only version source.
- The release repository: the `releases/latest` API address, the `releases/download/` prefix every package and
  checksum address must stay under, and the GitHub release hosts allowed for redirects.
- Version comparison: newer versions only, prereleases and drafts ignored, never a downgrade.
- Asset selection: exactly one package for Windows x64; a missing, ambiguous or other-platform asset refused.
- SHA-256: from the release asset digest or a `.sha256` asset, checked through `verify` before anything is staged.
- Safe archive extraction into a private staging folder: no absolute paths, `..`, links, duplicate entries or writes
  outside staging.
- An installation transaction with a backup and rollback that keeps `user\`, settings, saves, logs and game files.
- Relaunch through a separate helper after the launcher exits, with the original arguments.
- The launcher's update interface: check, download progress, cancel, retry, restart, and quiet failures at startup.
- Limits per request: 30 s and 4 MiB for release metadata, 20 s and 64 KiB for a checksum, 30 min and the asset size
  plus 1 MiB for a package.

## Identifiers

`cfb` replaces Odin's `osl` (and Dragon's `dcp`) in file names, symbols, environment variables (`CFB_*`), thread names
and the boot image magic (`CFBBOOT1`). Local changes in the video core are marked `cfb:`.
