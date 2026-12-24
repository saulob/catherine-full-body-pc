# Linux

Linux x86_64 builds from the same sources as Windows (`tools/build.sh`: Clang, CMake and Ninja) into a native program,
`catherine_full_body`, and ships as an AppImage, `CatherineFullBodyPC-v<version>-x86_64.AppImage`. No Wine, Proton or
emulation layer is involved: the game's x86-64 code runs directly, as on Windows, with the same runtime and the same
Vulkan renderer.

**Linux is experimental.**

**Players need** a 64-bit x86 Linux with glibc 2.31 or later, a GPU with a current Vulkan driver, X11 or Wayland, and
the `curl` program for updates and Bug Report. FUSE is optional.

## Parity matrix

"Windows" is the released behaviour, the reference for Linux. Every feature covers the three supported game builds.

| Feature | Windows | Linux code |
| --- | --- | --- |
| Loader, runtime, ISA emulation (MOVBE/BMI1 on SIGILL) | yes | yes |
| Guest memory: sparse backing, protection, executable memory, ABI | yes | yes |
| Vulkan renderer (shadPS4 video core) | yes | yes (Linux was upstream's first platform) |
| Frame rate 30, 60, 90, 120, 144, 165, 240 FPS on compatible builds | yes | yes (same plans and thunks) |
| Unlimited frame rate | refused | refused, the same way |
| Render resolution up to 4K (experimental above and below Native) | yes | yes (shared code) |
| pt-BR game text, trophies and launcher | yes | yes (shared code) |
| Controller prompts, Exit Game, DLC, Skip Intro, Remove Cutscene Borders | yes | yes (shared code) |
| Launcher, fitted to the display, 1280x800 included | yes | yes (SDL renderer) |
| Installer (`.pkg` or extracted folder), supported builds and diagnostics | yes | yes |
| Saves | yes | yes, outside the AppImage |
| Settings (`cfb.ini`, same file) | yes | yes |
| Trophies and Trophy Key import | system file dialog | desktop dialog, or the launcher's own chooser (see below) |
| Controls and rebinding (SDL3), Steam Deck controls | yes | yes |
| Nintendo Controls, Controller Assignment, Keyboard Player | yes | yes (shared code) |
| Local multiplayer (a second controller signs in a second user) | yes | yes (shared code) |
| Online multiplayer: every mode of the Windows build, friends and invites (30 FPS) | yes | yes (same client code; OpenSSL TLS, certificate checked) |
| Cross-platform multiplayer (Windows with Linux) | yes | yes (same service and protocol) |
| Downloads over HTTPS: certificates, redirects, timeouts, cancellation | WinHTTP | curl |
| Bug Report, My reports | yes | yes (curl POST) |
| Crash log and minidump | yes | yes (Breakpad layout); a stack overflow ends without a report (see below) |
| Hang watchdog | yes | yes (POSIX timer signal) |
| Allow overlay programs (game in its own process) | yes | yes (exec of the same program) |
| Self-update | `trg-updater.exe` | the launcher replaces the AppImage itself |
| Release package | ZIP | AppImage |

A stack overflow leaves no Linux report: the fault handler runs on the faulting thread's own stack, which the GPU page
tracking needs, so no alternate signal stack is installed.

## Trophy Key import

**Trophies** > import takes a shadPS4 `keys.json` or `config.toml`. On a desktop with zenity or kdialog the system dialog
opens. Without either, and always in a Gamescope session (Steam Deck Game Mode), the launcher's own chooser opens; it
works with a controller and lists the usual shadPS4 folders, the Flatpak one included. `CFB_FILE_CHOOSER=builtin` or
`native` forces one of the two. The key can also be typed.

## Your data

The launcher keeps `game/`, `user/` and `logs/` in one folder, chosen in this order (`launcher/paths.cpp`):

1. `CFB_PORTABLE_DIR`, when set;
2. the folder holding the AppImage, when it is writable;
3. `$XDG_DATA_HOME/CatherineFullBodyPC` (`~/.local/share/CatherineFullBodyPC`).

Nothing is ever written inside the AppImage's read-only mount. Settings, saves and trophies are the same files as on
Windows, so a `user/` folder carries over in either direction.

## The release baseline

Release AppImages are built on **Ubuntu 20.04**, whose glibc (**2.31**) is the oldest a player's system may have
(SteamOS 3 is newer). `tools/package-linux.sh` refuses to package on a newer glibc, and reads the GLIBC versions that
every shipped ELF needs: the program, the bundled libraries, the fallback C++ libraries and the AppImage runtime. Any
version newer than 2.31 stops it.

The WSL2 distribution `UbuntuBuild` (Ubuntu 20.04, glibc 2.31, shared by all projects) is provisioned once with exactly this
environment (`ubuntu-build/docs/MIGRATION.md`; `ub-doctor` checks it): do not run `ci-deps.sh` in it. `packaging/linux/ci-deps.sh`
stays the way to prepare a fresh, separate 20.04 machine (CI, another PC) once, as root. It installs:

- Clang 20 and lld;
- CMake 3.31.8;
- NASM and make, for FFmpeg;
- patchelf, binutils, squashfs-tools and desktop-file-utils, for packaging;
- the distribution's development packages;
- pinned, checksum-verified builds of what 20.04 lacks.

It uses at most `CFB_JOBS` (default 4) build jobs and changes system packages, so run it only in a machine or distribution
meant for this. For a new one, import Ubuntu's `ubuntu-base-20.04.5-base-amd64.tar.gz` with `wsl --import`, then run the
script in it as root. An existing Ubuntu 20.04 distribution with the same tools works unchanged.

`tools\test.ps1 -Linux` and `tools\package-release.ps1` use `-WslDistro`, or `CFB_WSL_DISTRO`, or else `UbuntuBuild`, after
checking that it is Ubuntu 20.04 with glibc 2.31 and the pinned SDL3 and NASM. A newer distribution is fine for
development, but what it builds needs a newer glibc and is never packaged. `tools/build.sh` installs nothing. It lists
what is missing and stops.

In `UbuntuBuild` the Linux scripts enter `ub-run --project cfb --config release` (`tools/package-linux.sh`,
`tools/package-release-linux.sh`) or `--config test` (`tools/build.sh`) on their own, with a private `TMPDIR` and at most
`UB_JOBS` (4) build jobs. The work directory of a build is `/var/lib/ubuntu-build/work/cfb/<config>` (`$UB_WORK`).

The tool versions the build is prepared with:

| Tool or library | Version |
| --- | --- |
| Ubuntu, glibc | 20.04.5, 2.31 |
| Clang and lld | 20.1.8 |
| CMake, Ninja | 3.31.8, 1.10.0 |
| NASM | 2.16.03 |
| SDL3, OpenSSL | 3.4.16, 3.5.9 |
| Vulkan headers | 1.4.350 |
| FFmpeg | 8.1.3 |
| appimagetool, AppImage type2-runtime | 1.9.1, 20251108 |
| Node.js (Worker, Bug Report and online tests) | 22.15 or later |

The tests use the Node.js on `PATH` when it is new enough. Otherwise `tools/build.sh` downloads the official 22.23.5
release from nodejs.org, checks its pinned SHA-256 and keeps only its `node` program in the build's own folder;
nothing is installed in the system.

The Unicorn checks run in an isolated Python environment (Python 3.9 or later) that `tools/build.sh` prepares the same
way: Unicorn 2.1.4 from pypi.org, checked against its pinned SHA-256. They read `eboot.bin` of the USA 1.00 game in
`game/prepared/CUSA14836-1.00` and are reported as not run without it.

## FFmpeg

`tools/build-ffmpeg-linux.sh` builds the LGPL FFmpeg pinned in `gpu/ffmpeg.txt`, the same pin and decoders as Windows,
into `cache/deps/ffmpeg/<version>/linux`. Windows keeps its own `tools/build-ffmpeg.sh`. CMake requires `CFB_FFMPEG_PREFIX` on every platform,
so a distribution's GPL FFmpeg is never picked up. The AppImage carries the three libraries in `usr/lib`.

## Commands

Build and test commands print a short progress view and keep the full output under `build/logs/validation/run_NNN`;
`build/logs/validation/latest/summary.txt` lists the last run's failures. `--verbose` also prints everything.

| Command | Result |
| --- | --- |
| `tools/build.sh` | fetches `gpu/deps.txt` and FFmpeg, builds `build/cmake/linux/bin/catherine_full_body` |
| `tools/build.sh --test` | builds and runs the headless suites, the Worker tests, the Unicorn checks, the 30–240 FPS matrix and the online tests |
| `tools/build.sh --updater` (`--bug-report`, `--localization`, `--packaging`, `--gameplay-probe`, `--rapunzel`, `--cutscenes`, `--save-data`, `--parity`, `--timing-validation`, `--high-refresh`, `--unicorn`) | one focused mode, as on Windows |
| `tools/build.sh --validate-all` (`.\tools\test.ps1 -All`) | builds the game, then runs the tests and the high refresh matrix once each, with one report |
| `.\tools\test.ps1 -Linux [-Updater …] [-WslDistro NAME] [-Jobs 4]` | the same, from Windows through WSL, with `DISPLAY` and `WAYLAND_DISPLAY` cleared so nothing opens a window |
| `tools/package-linux.sh` | builds the Release configuration, then writes `dist/CatherineFullBodyPC-v<version>-x86_64.AppImage` and its `.sha256` |
| `tools/package-linux.sh --verify-appimage FILE` | extracts an AppImage with `unsquashfs`, never starting it, and checks everything in it |
| `tools/package-release-linux.sh` | from a checkout on a Windows drive: mirrors it to `$UB_WORK` (`/var/lib/ubuntu-build/work/cfb/release`; `CFB_WSL_BUILD_DIR` names another folder, outside `ub-run` the default is `~/.cache/catherine-full-body-pc-build`), builds, tests, packages and copies to `dist/`; `--skip-tests` leaves the suites out when they have already passed. The mirror has its own cache, so its first run builds FFmpeg once |
| `.\tools\test.ps1 -Linux -UpdaterUI` | manual, opens the launcher through WSLg: the self-update of a copy of the `dist/` AppImage (see Updates) |
| `.\tools\package-release.ps1` | Windows: the ZIP and the AppImage in one run ([RELEASE_SECURITY.md](RELEASE_SECURITY.md)) |

The packaging scripts write a new AppImage in a staging folder and replace the earlier files in `dist/` only after the
new one is verified; a failed or interrupted run keeps them. A symbols folder holding other files, or a build mirror
holding anything that is not part of the checkout, stops the run before anything is changed.

Every test mode exits with 0 when everything ran and passed, 1 on a failure, and 2 when a check did not run. Exit 2 is
never a pass. Each suite has a time limit and at most 4 build jobs run at once.

## The AppImage

- `usr/bin/catherine_full_body`: stripped, with DT_RPATH `$ORIGIN/../lib` set by patchelf. A DT_RUNPATH or a build path
  in it stops the packaging.
- `usr/lib`: the libraries a player's system may lack, among them SDL3, the pinned FFmpeg, FreeType, libpng and
  OpenSSL. Each comes with its licence text, and `SYSTEM-PACKAGES.txt` names its source.
- `usr/lib/compat`: libstdc++ and libgcc_s, which `AppRun` uses only when the system's copies are older than the build's.
- Never bundled: glibc, the Vulkan loader and GPU drivers, GL/EGL, X11, Wayland, audio and D-Bus.
- The runtime is the AppImage type2-runtime built by `tools/build-appimage-runtime.sh` from a pinned commit, with
  `patches/appimage-runtime`. Its SHA-256 is pinned in `baseline.env`. When FUSE is unavailable, it extracts the
  AppImage to a temporary folder and runs from there. `appimagetool` is pinned by version and SHA-256.

## Updates

The launcher replaces the AppImage file itself (`launcher/updater/update_platform.cpp`); there is no separate helper.

1. The download is checked against the release's `.sha256`.
2. The new AppImage is copied beside the installed one under a hidden name, with the installed file's permissions, and
   verified again.
3. The installed file is kept as a hardlink backup, and the new one is renamed over it.
4. The launcher starts the AppImage the player started (`$APPIMAGE`, resolved) and then removes the backup.

If anything fails, the backup is renamed back. An update journal beside the AppImage (`.<name>.trg-update.pending`,
locked while in use) lets the next start finish or undo an update that was cut off.

The update is refused when:

- another update holds the lock;
- the AppImage is a link, or another user's file;
- the folder is shared with other users or is not writable;
- the target is inside a mounted AppImage;
- there is not enough free space.

A program not started from an AppImage is never updated. Synthetic test releases (`CFB_UPDATE_TEST*`) exist only in the
test programs.

## Steam Deck

1. In Desktop Mode, copy the AppImage into a folder in your home and make it executable.
2. Open it once, install the game and check the settings.
3. In Steam, choose **Add a Non-Steam Game** and pick the AppImage. Leave **Compatibility** off: it is a native Linux
   program and needs no Proton.
4. If the launcher is set to start straight into the game, put `--launcher` in **Launch Options** to open it.

The Deck's controls reach the launcher and the game as an SDL controller. In a Gamescope session the launcher uses its
own file chooser, which works with a controller. For text fields, Steam + X opens the Steam keyboard.

## Known limitations

- A stack overflow ends without a crash report (see the parity matrix).
- Online play is 30 FPS only, as on Windows.
