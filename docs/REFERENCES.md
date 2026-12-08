# References and provenance

The port reuses the architecture of the author's earlier PS4 ports. Nothing here is decompiled game code.

| Source | What was taken |
| --- | --- |
| [Odin Sphere Leifthrasir PC](https://github.com/saulob/odin-sphere-leifthrasir-pc) at `ec47778` | The base of this tree: loader, boot image format and builders, runtime (`src/runtime_*.c` including the Windows guest memory commitment fix, the reader-preferring memory lock, red-zone protection), crash and hang reports, session logs, the shadPS4-derived video core with its modernization and fixes (`gpu/`), the TRG launcher host, settings, placement and GPU selection, PKG unpacking and installation, scripts and tools, focused tests |
| [Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc) | MOVBE/BMI1 emulation and its CPU check (`src/isa_emulate.c`, `tests/isa_tests.c`), Sysmodule and AppContent provider (`src/runtime_content.c`, without its parameter profile), the offline NpTrophy contract of its bootstrap commit `d162965`, the minidump writer of `18b4e35` (`src/crash_dump.c`), the TRG download watchdog and address filter of `192c7a49` (`gpu/patches/trg-launcher/0016`, `0017`; its updater is taken under "Self-update" below); the launcher's Direct3D 11 renderer with `d3d11.dll`/`dxgi.dll` pinning of `59fa1ec1`, the stepwise Vulkan probe, first-frame renderer validation, `--launcher-renderer software` and the `gpu_probe.pending` marker of `4552ba36`, the probe after the first frames of `fefc78a6` (here in a headless child process that the launcher can stop), the sidebar scrolling of `38cb5e09` (`gpu/patches/trg-launcher/0019`), and the unsupported-build diagnostics of `3c389ebd` and `13ca7007` (a read-only source over a game folder or a loaded package, the executable fingerprint checked inside a package before extraction, update packages without the base game's files, one delimited log block; here built on this port's own boot image builder and locators, `launcher/build_diagnostics.cpp`) with the @UTF table reader of its `cpk_patch.cpp`, metadata only (`launcher/cpk_info.cpp`) |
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
  trophies and the Trophies page, menu/subtitle language selection, release packaging, the launcher header art (the Catherine header art is its own picture, cropped and faded by `launcher/header_art.cpp`, after the Odin and 13 Sentinels `header_art`), and render resolution. The video core's presentation (letterbox or
  stretch), FSR 1, RCAS, SMAA, texture filtering, frame counter and title readouts are read from `cfb.ini` again since
  the launcher modernization, all off by default.
- Dragon: cheats, ultrawide hooks and capture, voice and startup-save hooks, guest hooks, arachnophobia mode, AMD water
  fix, the overlay-compatible game process, Android work, module diagnostics, the temporary stall telemetry
  of `742e41e0`, the build site scanner and its signature tables (`build_scan*.cpp`): this port has no game-specific
  patch sites to locate.
- Alienation: the Bug Report page, the lobby Worker's report and minidump upload, storage and dashboard download. This
  port has no reporting backend yet; a crash report is prepared locally and nothing is sent.

## Unsupported-build diagnostics: what is still missing

The launcher writes the diagnostics of an unsupported build (format 1, between `UNSUPPORTED BUILD DIAGNOSTICS BEGIN` and
`END`) to the session log, keeps that log, and points the player to **Open logs folder**. Lote 11 integrates them with
the Bug Report workflow: the report attaches the block from the log it was written to, intact and bounded as it is.

## Self-update

The updater is the TRG updater of [Alienation PC](https://github.com/saulob/alienation-pc) v0.2.2 (itself
[Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc)'s), taken unchanged in structure: `launcher/updater/` (controller, release parsing, URL policy, ZIP extraction with its safety
limits, staging validation, the install transaction with backup and rollback, the job file and the `trg-updater.exe`
helper), `launcher/update_config.cpp`, the launcher's update banner and states, and its tests (`tests/update_*.cpp`,
the restart-marker program). Adaptations:

- Catherine's repository, release asset and `.sha256` names, the protected player-data layout (`user\`, `logs\`,
  `game\`), the required package files and the two languages of the launcher.
- From [13 Sentinels: Aegis Rim PC](https://github.com/saulob/13-sentinels-aegis-rim-pc): the required-staged-files
  check and the replace that tolerates a file briefly locked by an antivirus.
- From [Odin Sphere Leifthrasir PC](https://github.com/saulob/odin-sphere-leifthrasir-pc): the refusal to update a
  development build.
- One helper per installation at a time (a named mutex), and no restart of a program outside the installation; the
  reference had neither.
- Update workspaces named and marked as this port's, removed only through a removal that refuses links, and staging
  and backup folders accepted only inside the temporary folder: the reference removes the job's folders as named and
  any `trg-update-*` folder, which the other ports also use.
- The RecompLauncher manifest is tolerated in a package but not required, and no extension blocklist beyond the player
  data keeps a future package from installing.

Downloads go through `gpu/patches/trg-launcher/0016` to `0018`. On Windows the installation keeps a journal
(`trg-updater.pending`) while its files are replaced, so an update cut short (power cut, killed helper) is undone at
the next launcher start: the launcher hands it to `trg-updater.exe --recover <folder> --parent <pid>`, which restores
the verified backup from a copy of itself outside the installation. An update without enough free disk space is
refused, and a workspace still holding a backup is never cleaned. None of the references has this; it is this port's
own earlier implementation. Files that a later package no longer holds are not removed. The AppImage
update is Dragon's Crown Pro PC's `ApplyAppImageUpdate` (`launcher/updater/update_platform.cpp`: the original
`$APPIMAGE`, a temporary copy beside it, a backup put back on failure), hardened here with the following:

- a locked journal that the next start uses to finish or undo the swap;
- `renameat` on a descriptor of the folder, opened without following links, with a hardlink backup;
- the installed file's permissions kept;
- refusals for another user's file, a shared or read-only folder, and the running mount.

## Windows hardening

Taken from [Alienation PC](https://github.com/saulob/alienation-pc) v0.2.2: the dual-view code buffer
(`gpu/shim/cfb_dual_code.*`, from `aln_dual_code.*`) used by the shader resource walkers of
`flatten_extended_userdata_pass.cpp`, so their code is never writable and executable at once; `-fstack-protector-strong`
for every Windows target, `trg-updater` included; the release check's `asInvoker` and
high-entropy ASLR checks with their fake-PE cases; and `tests/windows_hardening_tests.cpp`. Catherine keeps its own
walker fault patching (lock, skipped first faults, atomic writes), now written through the writable view.

Not taken: the absolute path normalization of Alienation's `ResolvePaths`, which serves its portable-folder variable
(Catherine has none and derives its folders from the program's own path).

## Linux

Each part was read in the references below and taken with the changes listed.

| Source | What was taken |
| --- | --- |
| Dragon's Crown Pro PC | The Linux build model of the root `CMakeLists.txt` (non-PIE, `-rdynamic`, C extensions, the system linker; DT_RPATH set at packaging); the OpenSSL WebSocket client (`src/net/websocket_posix.cpp`, its closest copy); the Linux fault handling in `src/loader.c` (SIGSEGV/SIGILL with `ucontext`, which here also drives the MOVBE/BMI1 emulation); the AppImage swap above; the minidump layout of `src/crash_dump.c`, which here gets a Linux writer of its own (Breakpad's `MD_LINUX_MAPS`, the same `.dmp` pairing the Worker reads) |
| Odin Sphere Leifthrasir PC (the base of this tree) | `src/runtime_log_posix.c` and the POSIX `src/hang_watchdog.c` (here with a real-time timer signal and SDL's event queue in place of `WM_NULL`) |
| All six ports | `launcher/crypto_openssl.cpp` (one shared file; only the include and namespace differ) |
| Alienation PC | `packaging/linux/ci-deps.sh` (here without FFmpeg, which `tools/build-ffmpeg-linux.sh` builds, and with at most `CFB_JOBS` jobs), and the WSL release flow of `tools\package-release.ps1` |
| Shadow of the Beast PC | `tools/package-linux.sh`, `tools/package-release-linux.sh`, `tools/import-appimage-inputs.sh`, `tools/build-appimage-runtime.sh` with `patches/appimage-runtime` (the type2-runtime that extracts and runs without FUSE), `packaging/linux/AppRun`, the desktop and metainfo files, and the layout of `docs/LINUX.md` |
| Shadow of the Beast PC (FFmpeg) | `tools/build-ffmpeg-linux.sh` and its stand-in test (`tests/linux_ffmpeg_tests.sh`), here for the three libraries and the pin of `gpu/ffmpeg.txt`, keeping the stamp and library manifest of `tools/build-ffmpeg.sh` |

The Bug Report POST on Linux (`gpu/patches/trg-launcher/0024`) extends TRG's curl download path (`0016`, `0017`):
the same curl process and limits, with the body passed on a memfd so it never reaches a command line or a file. No
reference sends a report from Linux.

Also taken: Shadow of the Beast PC's response-header handling of the curl path (its `0021-curl-content-length.patch`,
here `0025`, with the redirect and `Retry-After` policy) and its AppImage update test (`tests/update_tests.cpp`); God of
War: Sons of Sparta PC's Gamescope handling (background gamepad events, controller cancel in the chooser); and the
WSL distribution probe of Shadow of the Beast PC's `tools\package-release.ps1`. The Trophy Key chooser is this launcher's
own package chooser. `0026` closes an unlink race in TRG's Linux download lock.

`tools/updater-ui-linux.sh` carries the throwaway installation, synthetic release and checks of this port's own
`tools/_updater_ui.ps1` to the AppImage. No reference has a Linux version of it.

## Identifiers

`cfb` replaces Odin's `osl` (and Dragon's `dcp`) in file names, symbols, environment variables (`CFB_*`), thread names
and the boot image magic (`CFBBOOT1`). Local changes in the video core are marked `cfb:`.
