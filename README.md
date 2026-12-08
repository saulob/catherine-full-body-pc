<div align="center">

# Catherine: Full Body - PC Port

### The PS4 version of Catherine: Full Body running natively on Windows and Linux, with native high refresh rates, an exclusive Brazilian Portuguese translation, online multiplayer, up to 4K and the TRG launcher

[![Latest release](https://img.shields.io/github/v/release/saulob/catherine-full-body-pc?style=for-the-badge&label=release&color=d12a78&labelColor=2b1020&include_prereleases&cacheSeconds=300)](https://github.com/saulob/catherine-full-body-pc/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/saulob/catherine-full-body-pc/total?style=for-the-badge&color=d12a78&labelColor=2b1020&cacheSeconds=300)](https://github.com/saulob/catherine-full-body-pc/releases)
[![License](https://img.shields.io/badge/license-GPL--2.0--or--later-d12a78?style=for-the-badge&labelColor=2b1020)](LICENSE)

![Windows](https://img.shields.io/badge/Windows-x64-0078D4?style=for-the-badge&labelColor=2b1020)
![Linux](https://img.shields.io/badge/Linux-x86__64%20experimental-00acc1?style=for-the-badge&labelColor=2b1020&logo=linux&logoColor=white)
![Steam Deck](https://img.shields.io/badge/Steam%20Deck-experimental%2C%20unverified-00acc1?style=for-the-badge&labelColor=2b1020&logo=steamdeck&logoColor=white)

![C++20](https://img.shields.io/badge/C%2B%2B-20-555555?style=for-the-badge&labelColor=2b1020&logo=cplusplus&logoColor=white)
![Vulkan 1.3](https://img.shields.io/badge/Vulkan-1.3-AC162C?style=for-the-badge&labelColor=2b1020&logo=vulkan&logoColor=white)
![SDL3](https://img.shields.io/badge/SDL-3-555555?style=for-the-badge&labelColor=2b1020)
![CMake](https://img.shields.io/badge/CMake-Ninja-064F8C?style=for-the-badge&labelColor=2b1020&logo=cmake&logoColor=white)

[![GitHub Sponsors](https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white)](https://github.com/sponsors/saulob)

**[Download for Windows or Linux](https://github.com/saulob/catherine-full-body-pc/releases/latest)**

<sub>The game's original PS4 x86-64 code runs directly on the PC, with replacement PS4 system libraries and a Vulkan renderer derived from <a href="https://github.com/shadps4-emu/shadPS4">shadPS4</a>. It is not the Switch version and needs no console emulator. <b>The game itself is not included</b>: bring your own legally obtained, decrypted PS4 package of a supported build.</sub>

</div>

<p align="center"><img width="100%" alt="Catherine: Full Body PC" src="assets/launcher/header-art.png" /></p>

<p align="center">
<a href="#native-high-refresh-rate">High refresh rate</a> ·
<a href="#brazilian-portuguese-translation">Português (Brasil)</a> ·
<a href="#online-multiplayer">Online multiplayer</a> ·
<a href="#features">Features</a> ·
<a href="#requirements-and-supported-versions">Requirements</a> ·
<a href="#installation">Installation</a> ·
<a href="#troubleshooting">Troubleshooting</a> ·
<a href="#security-and-download-integrity">Security</a> ·
<a href="#faq">FAQ</a> ·
<a href="#sponsoring">Sponsor</a>
</p>

## Native high refresh rate

**30 (Original, default), 60, 90, 120, 144, 165 or 240 FPS**, chosen on the launcher's **Gameplay** page.

- **No frame interpolation and no frame generation.** The game renders every frame itself, with the whole engine running at the chosen rate
- Timing corrections keep the original speed of gameplay, block movement and falls, puzzle input, timers and scripts
- **60 FPS has been played through.** 90 to 240 FPS are verified by automated emulation tests and still need play testing
- **CUSA14836 USA 1.00 only.** The European builds (CUSA15036 1.00 and 1.01) run at 30 FPS
- **Online play requires 30 FPS**
- Your PC must sustain the chosen rate, otherwise the game runs slower

The normal exit log ends with a `TIMING VALIDATION` report; see [the timing validation steps](docs/GAME_PATCHES.md#timing-validation).

## Brazilian Portuguese translation

A translation made for this port. Choose **Gameplay > Text Language > Português (Brasil)**. It covers:

- Story dialogue and event scenes
- Movie subtitles, and English text drawn into the picture of several movies
- Menus, system messages, tutorials and puzzle messages
- The Stray Sheep, the confessional, the cellphone and the Rapunzel arcade game, with accented letters
- Textures with text baked into them, rebuilt from your own game files
- Trophies, the launcher and the online screens

Voices are unchanged. Most of the game's text is translated, and some text can still appear in English.

| Build | Translation |
| --- | --- |
| `CUSA14836` USA 1.00 | The most complete |
| `CUSA15036` Europe 1.00 and 1.01 | Movie subtitles, part of the system text, the title menu descriptions and the Rapunzel accents are not applied |

The other text languages are the game's own: English, French, Italian, German and Spanish. Voices are chosen in the game's options.

## Online multiplayer

The game's own online code runs unchanged, and the port provides the services it expects, with **no PlayStation Network account**.

- **Cooperative and competitive** play online, through the game's own online menus
- **Ranked Match**, **Casual Match** and **Friend Match**, for two players
- **Friends** by friend code on the launcher's **Online** page, and an optional **Lobby** (**Show me in Lobby**)
- **Invitations inside the game**: Y (Triangle) opens the friend picker; your friend gets an Accept or Decline prompt
- **Ranked Match leaderboards**: global, friends and your own position
- **Direct peer-to-peer** traffic between the two PCs, with a relay when they cannot reach each other

To play:

1. Open the launcher's **Online** page, turn **Online play** on and choose an **Online name**
2. Run the **Connection test**
3. Press **PLAY** and use the game's own online menus

Two players meet only with the same game build, **30 FPS (Original)** and the same **Enable DLC Content** setting. With a higher frame rate the game starts offline and the launcher says why. On the European builds the invite shortcut appears once Ranked or Casual matchmaking has started. Online play is **off by default**; while off, the game makes no online connections.

**What has been tested:** the service and the game's online entry points by automated tests, and manual play between two instances on one PC. **No match between two PCs over the Internet has been played yet**, and no match between Windows and Linux, which use the same service and protocol and are designed to play together. Technical details: [docs/ONLINE.md](docs/ONLINE.md).

## Features

- **[Native high refresh rate](#native-high-refresh-rate) up to 240 FPS**, without frame interpolation (USA 1.00)
- **[Brazilian Portuguese translation](#brazilian-portuguese-translation)** made for this port
- **[Online cooperative and competitive multiplayer](#online-multiplayer)** with friend invitations and Ranked Match leaderboards, at 30 FPS
- **Native x86-64 execution** of the original PS4 game, with no external emulator
- **Native Windows x64** and **native Linux x86-64** builds, with no Wine or Proton
- **Experimental Steam Deck support**
- **Up to 4K internal render resolution**: 480p, 720p, Native (1080p), 1440p, 1800p or 4K, rendered by the game itself
- **Graphics**: SMAA anti-aliasing, AMD FSR 1 upscaling, RCAS sharpening, anisotropic filtering and VSync
- **Display**: Windowed and Borderless Fullscreen (F11), window size, monitor and graphics card selection, Letterbox or Stretch
- **Controllers** with **Xbox or PlayStation button prompts** in the game's own menus and full rebinding
- **Local multiplayer** with a second controller
- **Launcher with installer**: installs your own `.pkg` after checking that it is a supported build
- **Local PS4 trophies** with in-game notifications
- **Save recovery**: a save is replaced as a whole, and an interrupted one is completed or discarded so the previous save stays
- **Automatic updates** that you start yourself, with **recovery of an interrupted update**
- **Bug Report** in the launcher, with **My reports** and developer replies
- **Skip Intro**, **Exit Game** and the game's own additional content (**Enable DLC Content**)

Linux and Steam Deck are experimental: see [Linux and Steam Deck](#linux-and-steam-deck).

## Download

Get the [latest release](https://github.com/saulob/catherine-full-body-pc/releases/latest):

| System | File |
| --- | --- |
| Windows 10 / 11 x64 | `CatherineFullBodyPC-v<version>-windows-x64.zip` |
| Linux x86-64 and Steam Deck | `CatherineFullBodyPC-v<version>-x86_64.AppImage` |

Each download has a `.sha256` file beside it; see [Security and download integrity](#security-and-download-integrity).

## Requirements and supported versions

- Windows 10 (1903 or newer) or Windows 11, 64-bit
- **Or** Linux x86-64 with glibc 2.31 or newer (see [Linux and Steam Deck](#linux-and-steam-deck))
- A graphics card and driver with **Vulkan 1.3**
- A processor with AVX and LZCNT (Intel Haswell, AMD FX or newer)
- About 13 GB of free space for the installed game
- Your own decrypted PS4 package of one of these builds:

| Region | Title ID | Version | `eboot.bin` SHA-256 | High FPS |
| --- | --- | --- | --- | --- |
| USA | `CUSA14836` | 1.00 | `715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d` | Yes |
| Europe | `CUSA15036` | 1.00 | `c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942` | No, 30 FPS |
| Europe | `CUSA15036` | 1.01 (SDK 5.05 backport) | `77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0` | No, 30 FPS |

A package is recognized by its metadata and executable, never by its file name. Any other build is refused before anything is unpacked or changed, and the launcher writes a technical diagnosis to the log (**Open logs folder**). USA 1.00 is the build that has been played; the European builds are supported by their shared code and automated checks and have not been play-tested for this release. Saves are kept per Title ID.

## Installation

### Windows

1. Extract the ZIP into a folder you can write to (not Program Files)
2. Start `catherine_full_body.exe`
3. On the **Play** page choose **Install game...** and select your `.pkg`. The package is only read
4. Press **PLAY**

The release is not digitally signed, so Windows SmartScreen may warn on the first start. If you downloaded it from this repository's releases page, choose **More info**, then **Run anyway**.

### Linux and Steam Deck

A native Linux x86-64 build with the same launcher, features and supported builds as Windows by design. The AppImage is built on Ubuntu 20.04, so it runs on glibc 2.31 or newer (Ubuntu 20.04, SteamOS 3 and later distributions), and needs a Vulkan 1.3 driver, X11 or Wayland, and `curl` for updates and Bug Report.

**Experimental:** it passes the automated Linux tests and packaging checks, but **has not yet been played on a Linux desktop** and **has not been tested on a Steam Deck**. It has no Steam Deck certification.

1. Download the AppImage into a folder of its own
2. Make it executable (`chmod +x`, or the file manager's **Properties**)
3. Run it. FUSE is not required: without it the AppImage extracts itself for that run
4. Install your game package from the **Play** page, then press **PLAY**

On a Steam Deck, do this in Desktop Mode, then add the AppImage to Steam with **Add a Non-Steam Game** and leave Proton off. Put `--launcher` in its Launch Options to open the launcher in Game Mode.

`game/`, `user/` and `logs/` are created beside the AppImage, or in `~/.local/share/CatherineFullBodyPC` when that folder is read-only. More detail is in [docs/LINUX.md](docs/LINUX.md).

## Controls

Xbox, PlayStation and other controllers SDL knows work without setup. **Controller prompts** can be Automatic, Xbox or PlayStation. The **Controls** page rebinds every PS4 button and the keyboard. A second controller signs in a second player for the game's local multiplayer.

If a controller does nothing, look in the log for `joystick without a gamepad mapping`: it names the device and its GUID. Add a [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) line for that GUID, ending in `platform:Windows,` (`platform:Linux,` on Linux), to `user\gamecontrollerdb.txt` and restart.

## Settings

The launcher has these pages: **Play**, **Display**, **Graphics**, **Gameplay**, **Online**, **Controls**, **Trophies**, **Bug Report** and **About**. Settings are saved in `user\cfb.ini`, the same file on Windows and Linux.

**Render resolution** (Graphics page) sets the size the game draws at: Native (1920x1080), 480p, 720p, 1440p, 1800p or 4K. Menus, text, logos and movies keep their 1920x1080 layout at every size. Above Native the game needs more graphics memory (up to 950 MiB more at 4K). Sizes other than Native are experimental.

The graphics enhancements are off by default, so the game looks as it did until one is changed. Changes apply at the next game start.

### Gameplay options

- **Skip Intro** skips the ATLUS and CRI logos and the opening movie; story movies and the title screen's demo still play
- **Exit Game** is a sixth entry of the main menu, below Config, in the game's text language. It waits for save data being written before closing
- **Enable DLC Content** (off by default) makes the six additional content sets already inside the supported builds' files available on this PC: Playable Character Set, Catherine Ideal Voice (Pretty, Lovely and Sexy Sets), Persona 5: Joker and Phantom Thieves Commentary, and Horn-Rimmed Glasses. Nothing is downloaded, it is not a PlayStation Network purchase, and saves are never changed by it
- **Allow overlay programs** starts the game as its own process, so recording, chat and performance overlays attach to the game alone
- On Intel processors the game's vector math gets the PS4's results, which fixes a block pulled over an edge leaving Vincent falling instead of hanging

Patches change the supported game in memory only, after checking every instruction they touch. See [docs/GAME_PATCHES.md](docs/GAME_PATCHES.md).

## Saves and trophies

Everything is kept next to the program, so copying the whole folder to another PC takes your data with it:

| Path | Contents |
| --- | --- |
| `user\cfb.ini` | Launcher and game settings |
| `user\savedata\` | Your saves, per Title ID |
| `user\trophies\` | Trophy progress |
| `user\bug_reports.json` | The Bug Reports you sent, with their private receipts |
| `logs\` | One log per run (and crash dumps) |
| `game\` | The installed game, unpacked from your own package |

The shader cache is also under `user\`. Reinstalling the same game build or updating the port keeps your data. A save is written to a working copy and swapped in whole, so an interrupted save leaves the previous one intact.

**Trophies** are local, kept on this PC and shown on the **Trophies** page, with a short notice in game that **Trophy notifications** turns off. The names, descriptions and icons are encrypted in your game's files: enter your own Trophy Key on that page, or import it from a shadPS4 `keys.json` or `config.toml`. No key is included, generated or sent. Unlocks are recorded even without one.

## Bug Report

The launcher's **Bug Report** page sends a description and one session log, after a privacy filter, only when you press **Send report**; the preview shows exactly what goes out. A crash report (minidump) of that session goes along unless unticked, and it is not filtered. **My reports** follows each report's status and the developer's replies. No account is needed.

## Automatic updates

When the launcher opens it asks GitHub, in the background, whether a newer stable release exists. Nothing is installed until you choose **UPDATE NOW** and then **RESTART TO UPDATE**.

- The download comes over HTTPS and is checked against its SHA-256
- A failed update is undone from a backup
- **An interrupted update** (for example by a power cut) is undone at the next start of the launcher
- Your game, settings, saves, trophies and logs are never touched

On Linux the launcher replaces the AppImage file itself and starts it again.

## Troubleshooting

| Problem | What to do |
| --- | --- |
| Windows warns about an unknown publisher | The release is not signed. Check the [SHA-256](#security-and-download-integrity), then **More info**, **Run anyway** |
| The launcher window does not open | Start it once with `catherine_full_body.exe --launcher --launcher-renderer software` |
| The game starts without showing the launcher | Start it with `--launcher` |
| The package is refused | Only the [supported builds](#requirements-and-supported-versions) install. **Open logs folder** shows the diagnosis |
| A higher frame rate is not offered | It needs CUSA14836 USA 1.00 |
| Online play stays offline | Turn **Online play** on, set the frame rate to 30 FPS and run the **Connection test** |
| A controller does nothing | See [Controls](#controls) |
| The AppImage does not start | Make it executable and check for glibc 2.31 or newer and a Vulkan 1.3 driver |
| Updates or Bug Report fail on Linux | Install the system's `curl` program |
| The Windows program no longer starts after an update | Unzip the release into a new folder and move `user\`, `game\` and `logs\` into it |

The easiest way to report a problem is the launcher's [Bug Report](#bug-report) page. You can also open an [issue](https://github.com/saulob/catherine-full-body-pc/issues) and attach the newest log from the `logs` folder.

## Security and download integrity

Download only from this repository's [releases page](https://github.com/saulob/catherine-full-body-pc/releases). Compare the SHA-256 of what you downloaded:

```powershell
Get-FileHash .\CatherineFullBodyPC-v0.1.0-windows-x64.zip -Algorithm SHA256
```

```sh
sha256sum -c CatherineFullBodyPC-v0.1.0-x86_64.AppImage.sha256
```

Release 0.1.0:

| File | SHA-256 | VirusTotal (detections) |
| --- | --- | --- |
| `CatherineFullBodyPC-v0.1.0-windows-x64.zip` | `e652b9ce5c5905df532c6d2b101b9d2e1bc575ca8ceeb290a5b9d0dd8253cd7f` | [0 of 66](https://www.virustotal.com/gui/file/e652b9ce5c5905df532c6d2b101b9d2e1bc575ca8ceeb290a5b9d0dd8253cd7f) |
| `catherine_full_body.exe` | `41efded000dca60d0a32ec72d713977ef6f1dc8d0d741b4848902c647bae7035` | [0 of 67](https://www.virustotal.com/gui/file/41efded000dca60d0a32ec72d713977ef6f1dc8d0d741b4848902c647bae7035) |
| `trg-updater.exe` | `c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639` | [0 of 69](https://www.virustotal.com/gui/file/c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639) |
| `CatherineFullBodyPC-v0.1.0-x86_64.AppImage` | `d800fe12cadcbd652288c9bb23d35d11ce5e242cae18e052dccaed3ecb80bfd9` | [0 detections](https://www.virustotal.com/gui/file/d800fe12cadcbd652288c9bb23d35d11ce5e242cae18e052dccaed3ecb80bfd9) |

These results describe those exact files at the time they were scanned. VirusTotal is one extra check: **zero detections does not guarantee that a file is free of malware**. The programs are not digitally signed.

## Known issues

- Linux has not been played yet, and Steam Deck has not been tested on a device
- High frame rates are available on USA 1.00 only, and above 60 FPS they need more play testing
- Online play is 30 FPS only, between the same game build. No match between two PCs over the Internet has been played yet
- Only Ranked Match leaderboards are online; other score rankings and ranking replays are not kept online, and there is no voice chat
- Render resolutions other than Native are experimental
- Parts of the Brazilian Portuguese translation can still appear in English
- The first real self-update can only happen with a later release
- On Linux a stack overflow ends the program without a crash report

## FAQ

**Is the game included?** No. You need your own legally obtained, decrypted PS4 package of a supported build.

**Is this the Switch version, or an emulator?** Neither. It runs the PS4 version's x86-64 code directly, with replacement system libraries and a Vulkan renderer.

**Do I need shadPS4, Wine or Proton?** No.

**Is it verified for Steam Deck?** No. Steam Deck support is experimental and has not been tested on a device.

**Why is only 30 FPS available?** The European builds have only 30 FPS, and online play requires it.

**Can I play with PlayStation players?** No. Online play uses this port's own service, not PlayStation Network.

**Can I move my saves between Windows and Linux?** Settings, saves and trophies are the same files, so the `user` folder carries over.

## Building it yourself

Players do not need this: download the release instead.

### Windows (MSYS2 CLANG64)

Install [MSYS2](https://www.msys2.org); the scripts install the missing packages and fetch the pinned dependencies, including an LGPL FFmpeg built from source.

```powershell
.\tools\setup.ps1             # reports what is missing
.\tools\build.ps1             # incremental build into build\cmake\clang64\bin
.\tools\test.ps1              # headless tests
.\tools\package-release.ps1   # the Windows ZIP and the Linux AppImage, with their checks
```

### Linux (Ubuntu 20.04, x86-64)

```sh
tools/build.sh                # build/cmake/linux/bin/catherine_full_body
tools/build.sh --test         # headless suites
tools/package-linux.sh        # dist/CatherineFullBodyPC-v<version>-x86_64.AppImage
```

See [docs/LINUX.md](docs/LINUX.md) for the build environment. The version is `CFB_PORT_VERSION` in `CMakeLists.txt`.

## Repository layout

| Path | Purpose |
| --- | --- |
| `src/` | Native loader, PS4 system-library runtime, online play, game patches |
| `gpu/` | shadPS4-derived Vulkan video core |
| `launcher/` | Launcher pages, PKG installer, translation, trophies, Bug Report and updater |
| `localization/` | Brazilian Portuguese text and artwork recipes |
| `server/online/` | The Cloudflare Worker for online play and Bug Report |
| `tests/` | Headless test suites |
| `tools/`, `scripts/` | Build, test, packaging and developer scripts |
| `packaging/`, `patches/` | Icons, packaged READMEs, licenses and the AppImage inputs |
| `docs/` | Documentation |

## Documentation

- [docs/ONLINE.md](docs/ONLINE.md): online play
- [docs/LINUX.md](docs/LINUX.md): Linux, the AppImage and Steam Deck
- [docs/GAME_PATCHES.md](docs/GAME_PATCHES.md): frame rate, render resolution and the other patches
- [docs/GAME_INVENTORY.md](docs/GAME_INVENTORY.md), [docs/IMPORT_COVERAGE.md](docs/IMPORT_COVERAGE.md), [docs/FIRST_BOOT.md](docs/FIRST_BOOT.md): the game and the runtime
- [docs/REFERENCES.md](docs/REFERENCES.md): what was reused from which project
- [docs/RELEASE-0.1.0.md](docs/RELEASE-0.1.0.md): release notes of 0.1.0
- [docs/RELEASE_SECURITY.md](docs/RELEASE_SECURITY.md): packaging, release checks and VirusTotal

## Sponsoring

Catherine: Full Body PC is maintained and developed in my free time. If you enjoy the project or find it useful, consider supporting its continued development.

<p align="center">
<a href="https://github.com/sponsors/saulob" target="_blank"><img src="https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>
</p>

## Credits

- Catherine: Full Body belongs to ATLUS / SEGA. This is an unofficial fan-made PC port. It is not affiliated with or endorsed by ATLUS, SEGA or Sony Interactive Entertainment, and it contains no game files
- [shadPS4](https://github.com/shadps4-emu/shadPS4) for the Vulkan renderer and shader recompiler the video core is built on (see `gpu/VENDOR.txt`)
- The shared PS4 port infrastructure of the [Odin Sphere Leifthrasir](https://github.com/saulob/odin-sphere-leifthrasir-pc), [Dragon's Crown Pro](https://github.com/saulob/dragons-crown-pro-pc), [13 Sentinels: Aegis Rim](https://github.com/saulob/13-sentinels-aegis-rim-pc), [Alienation](https://github.com/saulob/alienation-pc), [God of War: Sons of Sparta](https://github.com/saulob/god-of-war-sons-of-sparta-pc) and [Shadow of the Beast](https://github.com/saulob/shadow-of-the-beast-pc) PC ports
- [TRG Launcher](https://github.com/TekRantGaming/trg-launcher) by TekRantGaming, the launcher interface (MIT)
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez et al., and AMD FidelityFX Super Resolution 1
- [FFmpeg](https://ffmpeg.org) (LGPL-2.1-or-later build) for the game's movies, SDL3, Dear ImGui and the Noto fonts
- Xbox controller illustration from the [Gamepad Asset Pack](https://github.com/AL2009man/Gamepad-Asset-Pack) by Al. Lopez (MIT)
- Brazilian Portuguese translation made for this project
- Every component, icon and artwork with its license: [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md) and [packaging/licenses/THIRD-PARTY-LICENSES.txt](packaging/licenses/THIRD-PARTY-LICENSES.txt)

## AI disclosure

AI tools were used to assist with code analysis, development, debugging and documentation. Changes were directed, tested and reviewed by the maintainer.

## License

Original code in this project is licensed under the GNU General Public License v2.0 or later (GPL-2.0-or-later). See [LICENSE](LICENSE). The online service in `server/online` is GPL-2.0-only, as declared by the service it comes from, and is not part of the Windows or Linux package.

Third-party components retain their respective licenses and notices.

The game package and executable are not included. Catherine: Full Body and its assets are not covered by this project's license.
