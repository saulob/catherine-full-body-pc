# Release security and licensing

How a release is made and checked: the Windows ZIP and the Linux AppImage. Nothing here publishes, signs or uploads
anything.

## Commands

```
.\tools\package-release.ps1                 # both platforms: ZIP and AppImage, each with .sha256, VirusTotal checklist
.\tools\package.ps1 -VerifyOnly dist\CatherineFullBodyPC-v0.2.0-windows-x64.zip
.\tests\release_check_tests.ps1             # the checker against synthetic releases (also in tools\test.ps1)
```

Output in `dist\` (ignored by Git): `CatherineFullBodyPC-v<version>-windows-x64\`, `.zip`, `.zip.sha256`,
`CatherineFullBodyPC-v<version>-x86_64.AppImage`, `.AppImage.sha256` and `.virustotal.txt`. The version is
`CFB_PORT_VERSION` in `CMakeLists.txt`. The AppImage is built by `tools/package-release-linux.sh` in the WSL2 distribution
`UbuntuBuild`, Ubuntu 20.04 (`-WslDistro` names another one; the build environment is described in [LINUX.md](LINUX.md)); the release is
prepared only when both platforms succeed. Linux suites that could not run a check are reported as incomplete, never as
passed.

## Earlier releases and player files

A release is built and checked in `dist\.staging` and replaces the earlier folder, ZIP and checksum only then; the
AppImage, its checksum and symbols likewise. A failure keeps the earlier files, and the next run undoes an interrupted
replacement. The Windows release folder is replaced only while it holds exactly what its ZIP put there: one with saves,
settings, logs, game files, links or any other file is left as it is and the packaging stops before building. Keep or
move such a folder yourself. `tools\package.ps1 -OutputDirectory` (a folder below the temporary folder) tries the
packaging without touching `dist\`. `tools\test.ps1 -Packaging` checks these rules.

## What the packager refuses

- A build that is not CMake's `Release` in `build\cmake\clang64-release`, has pending work, links a program with a time
  stamp (the same sources would not give the same bytes), carries another version than `CFB_PORT_VERSION`, or names
  another online service than `https://cfb.saulobenigno.workers.dev`.
- A program with debug sections, a COFF symbol table, data after its last section, ASLR or DEP off, a console
  subsystem, or a writable and executable section.
- A DLL from an MSYS2 package that is not on the reviewed list in `tools\package.ps1`.

`tools\check-release-folder.ps1` then refuses, in the staged folder and again in an extraction of the ZIP: player data
(`user\`, `cfb.ini`, saves and their `.cfb-*` work files, `bug_reports.json`), logs and crash dumps, game files (`game\`,
`eboot.bin`, `param.sfo`, `.pkg`, `.cpk`, SELF, ELF and CPK signatures), build output, caches, scripts and sources, Worker
files (`.js`, `.toml`, `.dev.vars`, `.env`), debug files, Vulkan layers and capture tools, unexpected files, missing
licence texts, the strings `DEBUG_SAULO`, `VisualStudio` and `build\cmake`, the repository and user profile paths, any
`X:\Users\...` or `msys64` path (ASCII and UTF-16), token shapes and secret names, unsafe ZIP entries and a checksum that
does not match.

## What the AppImage packager refuses

`tools/package-linux.sh` builds the AppDir from a Release build in `build/cmake/linux-release`. It checks the AppDir
before the AppImage is written, and checks it again in an `unsquashfs` extraction of the AppImage, which is never
started. It refuses:

- a version other than `CFB_PORT_VERSION`, or a README or metainfo that does not name it;
- a program that is not a fixed-base x86-64 EXEC, does not carry DT_RPATH `$ORIGIN/../lib` alone, or carries a
  DT_RUNPATH;
- a library resolved outside the AppDir, or an unresolved one;
- any ELF that needs a glibc newer than 2.31, or a bundled glibc;
- an FFmpeg that is not the pinned LGPL build;
- game files (PKG, SELF, CPK), crash dumps, and unexpected programs, file types or links;
- local paths, private keys and access tokens;
- missing licence texts.

The AppImage runtime and `appimagetool` are pinned by SHA-256 (`patches/appimage-runtime/baseline.env`,
`tools/package-linux.sh`). Neither is downloaded unverified.

## Secrets

The dashboard token `CFB_DASHBOARD_TOKEN` is a Cloudflare secret of the `cfb` Worker (`npx wrangler secret put`, which
`tools\worker.ps1` runs after the first deployment); it is never in the repository, a command line, a URL or a log.
Wrangler's login stays in Wrangler's own profile. Until a token of 16 characters or more exists, the dashboard answers
503 `not_configured`, and without the token 401 (`server/online/README.md`).

## VirusTotal

`dist\<name>.virustotal.txt` lists the SHA-256 of the ZIP, `catherine_full_body.exe`, `trg-updater.exe` and the
AppImage. Submit them by hand, search
the hash first, and record each result beside the SHA-256 it belongs to; a result never carries over to a rebuilt file.
Any detection is investigated before publishing; the program is never altered to avoid a detection.

## FFmpeg

The game's movies are decoded by `libSceVideodec2` with `avcodec` (H.264, HEVC), `avutil` and `swscale`; no demuxer,
parser, resampler or audio goes through FFmpeg. MSYS2's FFmpeg is GPL-3.0-or-later and loads about forty codec
libraries, so it is never linked or shipped.

- `gpu\ffmpeg.txt` pins the official release tarball by SHA-256 and the configuration: `--disable-everything`,
  `--disable-autodetect`, only the `h264` and `hevc` decoders, shared libraries, no programs, network, avformat,
  avfilter, avdevice or swresample, no `--enable-gpl`, `--enable-nonfree` or `--enable-version3`.
- `tools\build-ffmpeg.sh` (from God of War: Sons of Sparta PC and Alienation PC) verifies the tarball, stops unless
  `configure` reports `LGPL version 2.1 or later`, refuses any library other than `avcodec`, `avutil` and `swscale`
  and any library carrying a GPL or nonfree configuration, and publishes the prefix atomically. `tools\build.ps1`
  runs it in MSYS2 CLANG64 after installing, when missing, the MSYS2 packages it needs (`nasm`, `make`, `curl`, `tar`,
  `xz`); `tools\test.ps1` and `tools\package.ps1` do the same, so no command has to run first. Nothing is rebuilt while
  the prefix holds the finished build of the current pin and script; a prefix that is missing, incomplete, of another
  version, modified or not LGPL is built again or refused.
- On Linux the same script builds into `cache/deps/ffmpeg/<version>/linux` (`tools/build.sh`); a distribution's FFmpeg is
  never used, and the AppImage carries the three libraries in `usr/lib` with the same licence files.
- CMake requires `CFB_FFMPEG_PREFIX` on every platform and stops when pkg-config resolves a header folder or library outside
  it, so MSYS2's FFmpeg is never picked up. `tools\build.ps1` copies the three DLLs beside the program; `tools\test.ps1`
  checks the configured prefix and the DLLs in `bin`.
- `tools\package.ps1` takes the FFmpeg DLLs only from that prefix, checks each for the LGPL marker and ships
  `licenses\ffmpeg\` (`LICENSE.md`, `COPYING.LGPLv2.1` and `BUILD.txt` with the source URL, SHA-256 and configure
  line). `tools\check-release-folder.ps1` refuses a missing or non-LGPL FFmpeg library, any other FFmpeg or codec
  library (avformat, avfilter, swresample, x264, x265, ...) and a `BUILD.txt` naming GPL or nonfree options.

LGPL-2.1-or-later libraries loaded as separate DLLs are compatible with the port's GPL-2.0-or-later; a user may
replace them with another build of the same FFmpeg version.

## Licences in the package

`LICENSE.txt` (the port, GPL-2.0-or-later), `licenses\THIRD-PARTY-LICENSES.txt` (the overview, with TRG Launcher's MIT
text), `licenses\THIRD-PARTY.md` (the launcher's components, icons and artwork), `licenses\<component>\` for the code
compiled in from this repository (shadPS4, sirit, SPIRV-Headers, half, SMAA, DejaVu, Noto Sans, Noto Sans TC, Dear
ImGui, magic_enum, miniz, nanosvg, xbyak, the Gamepad Asset Pack), `licenses\ffmpeg\`, the licence files each shipped
or compiled-in MSYS2 package installs, and `licenses\MSYS2-PACKAGES.txt` with each package's version, licence and
source package URL.
