# Catherine Full Body PC v0.1.0

The first public PC release of **Catherine: Full Body** (PS4). The game's original x86-64 code runs natively on Windows
x64 and, experimentally, on Linux x86-64 and Steam Deck, through replacement PS4 system libraries and a shadPS4-derived
Vulkan renderer. It is not the Switch version. It is an unofficial fan project, not affiliated with or endorsed by ATLUS,
SEGA or Sony Interactive Entertainment.

**No game files are included.** You need your own legally obtained, decrypted PS4 package (`.pkg`) of a supported build:
USA `CUSA14836` **1.00**, or Europe `CUSA15036` **1.00** or **1.01**. The launcher installs it.

## Highlights

- **Native high refresh rates up to 240 FPS, without frame interpolation** (USA 1.00)
- **Exclusive Brazilian Portuguese translation**, made for this PC port
- **Online cooperative and competitive multiplayer**: Ranked, Casual and Friend Match, friends, invitations and
  leaderboards, at 30 FPS
- **Up to 4K internal render resolution**
- **Native Windows x64** and an experimental **native Linux x86-64 AppImage**
- **Experimental Steam Deck support**
- **Local multiplayer**, **Xbox and PlayStation controller prompts** and modern graphics options
- **Local PS4 trophies** and **save recovery**
- **Integrated launcher** with game installer and Bug Report
- **Self-updater** with recovery of an interrupted update

## Native high refresh rates

Frame rate: 30 (Original, the default), 60, 90, 120, 144, 165 or 240 FPS.

- The game renders new frames, with the whole engine running at the chosen rate. It does not repeat frames to reach the
  number, and there is no frame interpolation or frame generation
- Timing corrections keep the original speed of gameplay, block movement and falls, puzzle input, timers and scripts
- **60 FPS has been played through.** 90 to 240 FPS are verified by automated emulation tests and still need play testing
- Your PC must sustain the chosen rate, otherwise the game runs slower
- Available on CUSA14836 USA 1.00 only. Online play requires 30 FPS

## Brazilian Portuguese translation

Choose **Gameplay > Text Language > Português (Brasil)**. It covers story dialogue, movie subtitles and text drawn into
several movies, menus and tutorials, the Stray Sheep, confessional, cellphone and Rapunzel arcade screens, textures with
text, trophies, the launcher and the online screens. Voices are unchanged, and some text can still appear in English. It
is most complete on **USA 1.00**: on the European builds, movie subtitles, part of the system text, the title menu
descriptions and the Rapunzel accents are not applied.

## Online multiplayer

- **Cooperative and competitive** play for two players: **Ranked Match**, **Casual Match** and **Friend Match**
- **Friends** by friend code, an optional **Lobby**, and **invitations inside the game** (Y / Triangle)
- **Ranked Match leaderboards**: global, friends and your own position
- **Direct peer-to-peer** connection, with a relay when the two PCs cannot reach each other
- The port's own service: no PlayStation Network account, and no connection to console players
- Off by default. Turn it on in the launcher's **Online** page and run the **Connection test**

Two players meet when they use the same game build, **30 FPS** and the same **Enable DLC Content** setting. On the
European builds the invite shortcut appears once Ranked or Casual matchmaking has started.

## Supported game builds

| Region | Title ID | Game version | `eboot.bin` SHA-256 | High FPS |
| --- | --- | --- | --- | --- |
| USA | `CUSA14836` | 1.00 | `715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d` | Yes |
| Europe | `CUSA15036` | 1.00 | `c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942` | No, 30 FPS |
| Europe | `CUSA15036` | 1.01 (SDK 5.05 backport) | `77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0` | No, 30 FPS |

USA 1.00 is the build that has been played. The European builds have not been play-tested for this release. Any other
build is refused without changing anything, and a diagnosis is written to the log.

## Also included

- **Graphics**: 480p to 4K internal resolution rendered by the game itself, SMAA, AMD FSR 1, RCAS sharpening, anisotropic
  filtering and VSync. Resolutions other than Native are experimental
- **Display**: Windowed and Borderless Fullscreen (F11), window size, monitor and graphics card selection, Letterbox or
  Stretch, frame counter
- **Controllers**: Xbox, DualShock 4, DualSense and other SDL gamepads, keyboard and rebinding
- **Local multiplayer** with a second controller
- **Skip Intro**, **Exit Game** and **Enable DLC Content** for the six content sets already inside the game files
- **Local trophies** with in-game notifications, using your own Trophy Key for names and icons
- **Save recovery**: an interrupted save is completed or discarded, so the previous save stays
- **Launcher**: installs your own `.pkg` after checking the exact build
- **Self-updater**: installs a newer release only when you choose to, over HTTPS with a SHA-256 check. A failed or
  interrupted update is undone, and your game, saves, settings, trophies and logs are kept
- **Bug Report** with a preview, **My reports** and developer replies. Nothing is sent before you press **Send report**;
  an attached crash dump is not filtered
- A correction for Intel processors, where a block pulled over an edge could leave Vincent falling instead of hanging

## Windows

`CatherineFullBodyPC-v0.1.0-windows-x64.zip`: Windows 10 (1903 or newer) or 11, 64-bit, a Vulkan 1.3 graphics driver, a
processor with AVX and LZCNT, and about 13 GB for the installed game. Extract the ZIP into a folder you can write to, run
`catherine_full_body.exe` and choose **Install game...**

The release is not digitally signed. Windows SmartScreen may ask you to confirm the first start (**More info**, **Run
anyway**).

## Linux and Steam Deck (experimental)

`CatherineFullBodyPC-v0.1.0-x86_64.AppImage`: a native Linux x86-64 program, with no Proton or Wine. It is built on Ubuntu
20.04, so it runs on glibc 2.31 or newer, and needs a Vulkan 1.3 driver, X11 or Wayland, and `curl` for updates and Bug
Report. FUSE is not required. Put it in a folder of its own, make it executable (`chmod +x`), run it and choose
**Install game...** On a Steam Deck, set it up in Desktop Mode and leave Proton off.

Linux and Steam Deck are **experimental**: the AppImage has **not yet been played on a Linux desktop** and has **not been
tested on a Steam Deck**. Reports from Linux and Steam Deck players are very welcome.

## Known limitations

- High frame rates are available on USA 1.00 only; above 60 FPS they need more play testing
- Online play is 30 FPS only, between the same game build. No match between two PCs over the Internet, and none between
  Windows and Linux, has been played yet
- Only Ranked Match leaderboards are online; there is no voice chat
- Parts of the Brazilian Portuguese translation can still appear in English, more of it on the European builds
- 4K needs a powerful graphics card
- The first real self-update can only happen with a later release
- On Linux, a stack overflow ends the program without a crash report

## Validation

Focused automated test groups were run on the release sources. The complete test suite was **not** run again after the
last changes.

| System | Test group | Result |
| --- | --- | --- |
| Windows | Updater | 7 of 7 suites passed |
| Windows | Bug Report | 2 of 2 suites passed |
| Windows | Packaging | 6 of 6 suites passed |
| Linux (Ubuntu 20.04) | Updater and downloads | Passed |
| Linux (Ubuntu 20.04) | Packaging | Passed (461 checks, 0 failures) |

The AppImage was also inspected without being started: its highest required glibc symbol version is 2.30, within the 2.31
baseline.

These are automated, headless checks. Manual play has been on Windows: USA 1.00, including 60 FPS, and online play
between two instances on one PC.

## Security

Each file below was checked on VirusTotal; each scan link names the file's exact SHA-256.

VirusTotal is an additional verification signal, not an absolute guarantee of safety: zero detections does not guarantee
that a file is free of malware.

| File | SHA-256 | VirusTotal |
| --- | --- | --- |
| `CatherineFullBodyPC-v0.1.0-windows-x64.zip` | `e652b9ce5c5905df532c6d2b101b9d2e1bc575ca8ceeb290a5b9d0dd8253cd7f` | [0/66](https://www.virustotal.com/gui/file/e652b9ce5c5905df532c6d2b101b9d2e1bc575ca8ceeb290a5b9d0dd8253cd7f) |
| `CatherineFullBodyPC-v0.1.0-x86_64.AppImage` | `d800fe12cadcbd652288c9bb23d35d11ce5e242cae18e052dccaed3ecb80bfd9` | [0 detections](https://www.virustotal.com/gui/file/d800fe12cadcbd652288c9bb23d35d11ce5e242cae18e052dccaed3ecb80bfd9) |
| `catherine_full_body.exe` | `41efded000dca60d0a32ec72d713977ef6f1dc8d0d741b4848902c647bae7035` | [0/67](https://www.virustotal.com/gui/file/41efded000dca60d0a32ec72d713977ef6f1dc8d0d741b4848902c647bae7035) |
| `trg-updater.exe` | `c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639` | [0/69](https://www.virustotal.com/gui/file/c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639) |

The `.sha256` files attached to the release hold the ZIP and AppImage hashes.

## Downloads

- [CatherineFullBodyPC-v0.1.0-windows-x64.zip](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-windows-x64.zip)
  ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-windows-x64.zip.sha256))
- [CatherineFullBodyPC-v0.1.0-x86_64.AppImage](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-x86_64.AppImage)
  ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.0/CatherineFullBodyPC-v0.1.0-x86_64.AppImage.sha256))

Full instructions are in the [README](https://github.com/saulob/catherine-full-body-pc#installing).

## Credits

The video core is derived from [shadPS4](https://github.com/shadps4-emu/shadPS4), the launcher interface is
[TRG Launcher](https://github.com/TekRantGaming/trg-launcher), and the loader and runtime grew from the earlier PS4 ports
listed in the [README credits](https://github.com/saulob/catherine-full-body-pc#credits). Thank you to everyone who sends
Bug Reports and logs. To support the project: [GitHub Sponsors](https://github.com/sponsors/saulob).
