# Catherine Full Body PC v0.1.0 - Initial Release

The first public release of **Catherine: Full Body** on PC, made from the **PlayStation 4 version**. The game's original x86-64 code runs natively on **Windows x64** and **Linux x86_64**, with replacement PS4 system libraries and a Vulkan renderer derived from [shadPS4](https://github.com/shadps4-emu/shadPS4). It is not the Switch version and needs no console emulator. It is an unofficial fan project, not affiliated with or endorsed by ATLUS, SEGA or Sony Interactive Entertainment.

**No game files are included.** You need your own legally obtained, decrypted PS4 package (`.pkg`) of a supported build. The launcher installs it.

## Highlights

- **Native high refresh rate up to 240 FPS**: 30, 60, 90, 120, 144, 165 or 240 FPS at the game's original speed, **without frame interpolation** (USA 1.00)
- **Brazilian Portuguese translation**, made for this PC port: dialogue, subtitles, menus, artwork, videos and launcher
- **Online multiplayer, cooperative and competitive**: Ranked Match, Casual Match and Friend Match, friends, in-game invitations and Ranked Match leaderboards, at 30 FPS, with no PlayStation Network account
- **Native x86-64 execution** of the PS4 game: a **native Windows x64** ZIP and a **native Linux x86_64** AppImage, with no emulator, Wine or Proton
- **Experimental Steam Deck support**
- **Internal render resolution up to 4K**
- **Integrated launcher** with game installer and Bug Report
- **Automatic updates** with recovery of an interrupted update
- **Save recovery** and **local trophies**

## High Refresh Rate

**Gameplay > Frame rate**: 30 FPS (Original, the default), 60, 90, 120, 144, 165 or 240 FPS.

- Every frame is rendered by the game itself, with the whole engine running at the chosen rate. There is **no frame interpolation or frame generation**
- Timing corrections keep the original speed of gameplay, block movement and falls, puzzle input, timers and scripts
- **60 FPS has been played through.** 90 to 240 FPS are verified by automated emulation tests and still need play testing
- Available on **CUSA14836 USA 1.00** only. The European builds run at 30 FPS
- Online play requires 30 FPS
- Your PC must sustain the chosen rate; otherwise the game runs slower

## Brazilian Portuguese Localization

Choose **Gameplay > Text Language > Português (Brasil)** in the launcher. The translation was made for this port and covers:

- Story dialogue and event scenes
- Movie subtitles, and English text drawn into the picture of several movies
- Menus, system messages, tutorials and puzzle messages
- The Stray Sheep, the confessional, the cellphone and the Rapunzel arcade game, with accented letters
- Textures with text baked into them, rebuilt from your own game files
- Trophies, the launcher and the online screens

Voices are unchanged. Most of the game's text is translated, and some text can still appear in English. The translation is most complete on **USA 1.00**: on the European builds, movie subtitles, part of the system text, the title menu descriptions and the Rapunzel accents are not applied.

## Online Multiplayer

- **Cooperative and competitive** play online, through the game's own online menus
- **Ranked Match**, **Casual Match** and **Friend Match**, for two players
- **Friends** by friend code, and an optional **Lobby** to meet other players
- **Invitations inside the game**: press Y (Triangle) to invite a friend, who gets an Accept or Decline prompt
- **Ranked Match leaderboards**: global, friends and your own position
- **Direct peer-to-peer** connection between the two PCs, with an automatic relay when they cannot reach each other
- Runs on this port's own online service. No PlayStation Network account is needed, and it does not connect to PlayStation Network or to console players
- Online play is **off by default**. Turn it on in the launcher's **Online** page and run the **Connection test**

Two players meet when they use the same game build, **30 FPS (Original)** and the same **Enable DLC Content** setting. On the European builds the invite shortcut appears once Ranked or Casual matchmaking has started.

Tested so far: the service and the game's online entry points by automated tests, and manual play between two instances on one PC. **No match between two PCs over the Internet has been played yet.** Windows and Linux use the same service and protocol and are designed to play together; a match between the two systems has not been tested.

## Features

- **Controllers**: Xbox, DualShock 4, DualSense and other SDL gamepads, keyboard, rebinding, and automatic **Xbox or PlayStation button prompts** inside the game
- **Local multiplayer** with a second controller
- **Enable DLC Content**: the six additional content sets already inside the supported game files
- **Skip Intro**, and **Exit Game** in the main menu
- **Local trophies** with in-game notifications
- **Save recovery**: a save is replaced as a whole, and an interrupted one is completed or discarded so the previous save stays
- Settings, saves and the shader cache are kept next to the program
- A correction for Intel processors, where a block pulled over an edge could leave Vincent falling instead of hanging

## Launcher

- Installs your own `.pkg` after checking that it is a supported build; any other build is refused without changing anything
- Pages for Play, Display, Graphics, Gameplay, Online, Controls, Trophies, Bug Report and About, usable with a controller
- **Bug Report** with a preview of what is sent, **My reports** and developer replies. Nothing is sent until you press **Send report**

## Updates

- The launcher checks GitHub for a newer release; nothing is installed until you choose **UPDATE NOW** and **RESTART TO UPDATE**
- The download comes over HTTPS and is checked against its SHA-256
- A failed update is undone from a backup, and an update cut short (a power cut, a closed helper) is undone the next time the launcher starts
- Your game, saves, settings, trophies and logs are kept
- On Linux the launcher replaces the AppImage file itself and starts it again

## Security

- The release is not digitally signed. Verify each download with the SHA-256 values below
- Online play is off until you turn it on
- A bug report passes a privacy filter and goes out only when you send it; a crash report (minidump) sent with it is not filtered
- The Windows programs are built with stack protection, and the code generated to read shader resources is never writable and executable at once
- Update packages are checked against unsafe paths and links before anything is replaced, and player data is never overwritten

## Graphics

- Internal render resolution: 480p, 720p, Native (1080p), 1440p, 1800p and 4K, rendered by the game itself. Sizes other than Native are experimental
- Windowed and Borderless Fullscreen (F11), window size, monitor and graphics card selection
- VSync, Letterbox or Stretch
- SMAA anti-aliasing, AMD FSR 1 upscaling, RCAS sharpening and texture filtering up to 16x
- Optional frame counter, and frame rate and resolution in the window title

## Windows

`CatherineFullBodyPC-v0.1.0-windows-x64.zip`

- Windows 10 (1903 or newer) or Windows 11, 64-bit
- A graphics card and driver with Vulkan 1.3
- A processor with AVX and LZCNT (Intel Haswell, AMD FX or newer)
- About 13 GB of free space for the installed game

The release is not digitally signed. Windows SmartScreen may ask you to confirm the first start (**More info**, **Run anyway**).

## Linux and Steam Deck

`CatherineFullBodyPC-v0.1.0-x86_64.AppImage`

- A native Linux x86_64 program, with no Wine or Proton
- Built on Ubuntu 20.04: glibc 2.31 or newer, a Vulkan 1.3 driver, X11 or Wayland, and `curl` for updates and Bug Report
- FUSE is optional: without it the AppImage extracts itself for that run
- The game, saves, settings and logs live beside the AppImage, never inside it
- Designed with the same features as the Windows release, including Steam Deck controls and a launcher that fits 1280x800

Linux and Steam Deck are **experimental**: the AppImage is built and checked by automated tests, but **it has not yet been played on a Linux desktop**, and **it has not been tested on a Steam Deck**. Reports from Linux and Steam Deck players are very welcome.

## Supported Game Versions

| Region | Title ID | Version | `eboot.bin` SHA-256 | High FPS |
| --- | --- | --- | --- | --- |
| USA | `CUSA14836` | 1.00 | `715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d` | Yes |
| Europe | `CUSA15036` | 1.00 | `c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942` | No, 30 FPS |
| Europe | `CUSA15036` | 1.01 (SDK 5.05 backport) | `77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0` | No, 30 FPS |

USA 1.00 is the build that has been played. The European builds are supported by their shared code and automated checks, and have not been play-tested for this release. Any other build is refused without changing anything, and a diagnosis is written to the log.

## Installation

**Windows**

1. Extract the ZIP into a folder you can write to (not Program Files)
2. Run `catherine_full_body.exe`
3. On the **Play** page choose **Install game...** and select your `.pkg`
4. Press **PLAY**

**Linux**

1. Put the AppImage in a folder of its own
2. `chmod +x CatherineFullBodyPC-v0.1.0-x86_64.AppImage` and start it
3. Install your `.pkg` from the **Play** page and press **PLAY**

**Steam Deck:** set it up in Desktop Mode as on Linux, then add the AppImage to Steam with **Add a Non-Steam Game**. Leave Proton off.

To see trophy names and icons, enter your own Trophy Key on the **Trophies** page. No key is included.

## Downloads

- [CatherineFullBodyPC-v0.1.0-windows-x64.zip](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-windows-x64.zip) ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-windows-x64.zip.sha256))
- [CatherineFullBodyPC-v0.1.0-x86_64.AppImage](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-x86_64.AppImage) ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-x86_64.AppImage.sha256))

## VirusTotal

| File | Detections | Link |
| --- | --- | --- |
| `CatherineFullBodyPC-v0.1.0-windows-x64.zip` | 0 / 66 | [Report](https://www.virustotal.com/gui/file/e652b9ce5c5905df532c6d2b101b9d2e1bc575ca8ceeb290a5b9d0dd8253cd7f) |
| `CatherineFullBodyPC-v0.1.0-x86_64.AppImage` | 0 detections | [Report](https://www.virustotal.com/gui/file/d800fe12cadcbd652288c9bb23d35d11ce5e242cae18e052dccaed3ecb80bfd9) |
| `catherine_full_body.exe` | 0 / 67 | [Report](https://www.virustotal.com/gui/file/41efded000dca60d0a32ec72d713977ef6f1dc8d0d741b4848902c647bae7035) |
| `trg-updater.exe` | 0 / 69 | [Report](https://www.virustotal.com/gui/file/c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639) |

Each result belongs to the exact SHA-256 in its link, at the time of the scan. VirusTotal is an additional verification signal: **zero detections does not guarantee that a file is free of malware**.

## SHA-256

| File | SHA-256 |
| --- | --- |
| `CatherineFullBodyPC-v0.1.0-windows-x64.zip` | `e652b9ce5c5905df532c6d2b101b9d2e1bc575ca8ceeb290a5b9d0dd8253cd7f` |
| `CatherineFullBodyPC-v0.1.0-x86_64.AppImage` | `d800fe12cadcbd652288c9bb23d35d11ce5e242cae18e052dccaed3ecb80bfd9` |
| `catherine_full_body.exe` | `41efded000dca60d0a32ec72d713977ef6f1dc8d0d741b4848902c647bae7035` |
| `trg-updater.exe` | `c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639` |

The `.sha256` files attached to the release hold the ZIP and AppImage hashes.

## Known Issues

- Linux has not been played yet, and Steam Deck has not been tested on a device
- On Linux, a stack overflow ends the program without a crash report
- High frame rates are available on USA 1.00 only; above 60 FPS they need more play testing
- Online play is 30 FPS only, between the same game build. No match between two PCs over the Internet has been played yet
- Only Ranked Match leaderboards are online. Other score rankings and ranking replays are not kept online, and there is no voice chat
- Render resolutions other than Native are experimental, and 4K needs a powerful graphics card
- Parts of the Brazilian Portuguese translation can still appear in English, more of it on the European builds
- The first real self-update can only happen with a later release

## Reporting Problems

Use **Bug Report** in the launcher, or open an [issue](https://github.com/saulob/catherine-full-body-pc/issues) and attach the newest log from the `logs` folder.

## Credits

- Catherine: Full Body belongs to ATLUS / SEGA. This project contains no game files
- [shadPS4](https://github.com/shadps4-emu/shadPS4) for the video core
- [TRG Launcher](https://github.com/TekRantGaming/trg-launcher) by TekRantGaming for the launcher interface
- The earlier PS4 ports whose work this one builds on, listed with every other component in the [README credits](https://github.com/saulob/catherine-full-body-pc#credits)
- Brazilian Portuguese translation made for this project

GPL-2.0-or-later. The licences of the bundled components are included in each download.

## Sponsor

Catherine: Full Body PC is maintained and developed in my free time. If you enjoy the project or find it useful, consider supporting its continued development.

[![GitHub Sponsors](https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white)](https://github.com/sponsors/saulob)
