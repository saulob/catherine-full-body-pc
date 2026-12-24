# Catherine Full Body PC v0.2.0

v0.2.0 introduces **No Clothes**, **Remove Cutscene Borders**, **Nintendo Controls and Controller Assignment**,
installation from already extracted game folders, improved interface speed at high frame rates, stronger Story save
protection, expanded support for the European builds, and graphics, online, and Linux/Steam Deck improvements.

**No game files are included.** You need your own legally obtained, decrypted PS4 package (`.pkg`) or an already
extracted game folder of a supported build: USA `CUSA14836` **1.00**, or Europe `CUSA15036` **1.00** or **1.01**
(experimental).

## No Clothes

A new optional visual customization setting is available in the launcher under **Gameplay > Clothes > No Clothes**.

- **Off by default**; changes take effect at the next game start
- Covers the main characters across the title screen, loading screen, story scenes, character select, and puzzle
  models, including the built-in DLC content
- Available on Windows and Linux across the USA and European builds
- **Automatically disabled during Online Play**
- Limitations: does not cover every event-specific prop, background NPCs, or pre-rendered movies (apart from matching
  event phone media); changes apply when a model is loaded rather than to models already on screen

## Remove Cutscene Borders

Turn on **Gameplay > Remove Cutscene Borders** to remove the black letterbox bars from real-time cutscenes
([#10](https://github.com/saulob/catherine-full-body-pc/issues/10)). Because the game already renders the full 16:9
scene behind the bars, nothing is zoomed, stretched, or cropped.

- **Off by default**; applies at the next game start
- Preserves subtitles, screen fades, and cutscene timing
- Works across all render resolutions, frame rates, and supported builds
- Pre-rendered movies with bars baked into the video itself (such as the opening credits) keep them; because scenes
  were originally framed for the bars, elements previously hidden near the top or bottom edge may become visible

## Nintendo Controls and Controller Assignment

New options on the launcher's **Controls** page ([#8](https://github.com/saulob/catherine-full-body-pc/issues/8)):

- **Nintendo Controls** (Off by default): swaps Cross/Circle and Square/Triangle so confirm and cancel match a Nintendo
  controller's **A** and **B** positions. It follows physical button positions, so it also works through Steam Input
- **Controller Assignment**: set each connected controller model to **Auto**, **Player 1**, **Player 2**, or
  **Disabled**. Assignments are remembered even when the controller is unplugged
- **Keyboard Player**: assign the keyboard to **Player 1** (default), **Player 2**, or **Disabled** (disabling
  in-game keyboard control while keeping launcher navigation, text input, and hotkeys working)

All three options apply at the next game start on Windows and Linux. Nintendo hardware support is experimental, and
identical controllers share one assignment. The game displays Xbox or PlayStation button prompts (there are no Nintendo
prompts), and **Automatic** prompt selection now follows the controller assigned to Player 1.

## Installation from Extracted Game Folders

**Install game...** on the **Play** page now offers two installation sources (`CFB-G3DFP8`):

- **From PKG file...** for your own decrypted `.pkg`
- **From extracted folder...** for an already extracted game folder containing `eboot.bin`, `sce_module`, and `sce_sys`

The selected folder is verified before anything is modified, and unsupported or incomplete folders are refused safely.
Your original package or folder is only read, and reinstalling preserves your saves and settings. On Steam Deck Game
Mode or Linux systems without a desktop file dialog, the launcher's built-in file browser lets you pick folders with a
controller.

## High Frame Rate Improvements

At 60, 90, 120, 144, 165, and 240 FPS, more interface elements and animations now keep their original 30 FPS speed
without frame interpolation:

- Menu cursor repeat and held scrolling across analog sticks, D-pad, and keyboard
- Menu transitions, dialogs, and the options, save, and load screens
- Ranking screens, the Game Over panel, and the Rapunzel stage map
- Slides, blinks, pulses, fades, and background interface effects

Transitions and slides animate smoothly at the chosen refresh rate. High frame rates have also been enabled on the
experimental European builds (`CUSA15036` 1.00 and 1.01). Online Play remains locked to 30 FPS.

## Graphics Improvements

- **Intel graphics** (`CFB-BL9NM4`): improved graphics card compatibility to address visual artifacts reported on Intel
  GPUs
- **Color rendering** (`CFB-7XF8WU`, `CFB-M3FT5K`): improved color rendering to address reported green screen and color
  artifacts

These changes are aimed at reducing the reported issues and have not yet been confirmed by affected players. If you
still experience visual glitches, please submit a Bug Report with your session log.

The shader cache is rebuilt once after updating, so your first session may compile more shaders than usual.

## Online Improvements

- **European builds (experimental)**: expanded online menu support and Ranked Match winner reporting for `CUSA15036`
  1.00 and 1.01
- Online Play remains compatible between v0.1.1 and v0.2.0

## Save Data Protection

Stronger safeguards against Story save loss (`CFB-FS5CT5`):

- A save file that fails to read is no longer treated as empty, preventing accidental overwrites
- Saves that would erase existing Story progress are refused, and progress is preserved when moving between Story,
  Babel, Rapunzel, and Colosseum
- Closing the game window or pressing **Alt+F4** now waits up to 5 seconds for an in-progress save write to finish

*Note: saves lost prior to v0.2.0 cannot be recovered by this update.*

## Linux and Steam Deck Improvements

- **Self-updater reliability**: improved AppImage self-update handling, rollback recovery, and file permissions when
  replacing an installed AppImage
- **Desktop integration**: improved how file dialogs and external links are launched on Linux desktops
- **AppImage packaging**: improved package integrity and third-party license notices while preserving the Ubuntu 20.04
  / glibc 2.31 baseline, native execution without Proton or Wine, and extract-and-run fallback without FUSE

## Bug Fixes

- **Rapunzel crash with Brazilian Portuguese** (`CFB-UZTGFS`): fixed a crash when opening the Rapunzel arcade minigame
  with the Brazilian Portuguese translation enabled, and restored proper rendering of accented letters
- **Extracted folder selection** (`CFB-G3DFP8`): selecting `eboot.bin` directly now explains which parent folder to
  choose instead
- **Automatic controller prompts**: now follows the controller assigned to Player 1
- **Story save safeguards** (`CFB-FS5CT5`): see [Save Data Protection](#save-data-protection)
- **Intel and color artifacts** (`CFB-BL9NM4`, `CFB-7XF8WU`, `CFB-M3FT5K`): improvements targeting these reported
  issues, awaiting player confirmation (see [Graphics Improvements](#graphics-improvements))

## Updating

Use the built-in updater from the launcher (**UPDATE NOW** → **RESTART TO UPDATE**), or update manually:

- **Windows**: close the program and extract the new ZIP over your existing installation folder
- **Linux / Steam Deck**: replace the previous AppImage with the new one and make sure it is executable (`chmod +x`)

Your installed game, saves, settings, trophies, and logs are preserved, and you do not need to reinstall the game. New
options remain off until you enable them.

The Windows release is not digitally signed, so Windows SmartScreen may ask you to confirm the first launch
(**More info** → **Run anyway**).

## Known Limitations

- **Linux and Steam Deck** support is experimental
- **European builds** (`CUSA15036` 1.00 and 1.01) are experimental
- **Frame rates above 60 FPS** are experimental; your PC must sustain the chosen rate or the game will run slower
- **Nintendo Controls** with Nintendo controllers is experimental; no Nintendo button prompts are included
- **Online Play** is locked to 30 FPS and requires matching game builds; play over the Internet and cross-platform play
  between Windows and Linux are experimental. Only Ranked Match leaderboards are online, and there is no voice chat
- **Render resolutions other than Native (1080p)** are experimental, and 4K requires a capable GPU
- **Brazilian Portuguese translation**: some text may still appear in English, and start-up takes longer while
  translated resources are prepared
- **No Clothes**: does not cover every event-specific prop, background NPCs, or pre-rendered movies, applies when a
  model is loaded, and is automatically disabled during Online Play
- On Linux, a stack overflow terminates the process without generating a crash report

## Downloads and VirusTotal

Verify your download against the SHA-256 checksums below (or the attached `.sha256` files).

| Platform | Download | SHA-256 | VirusTotal |
| --- | --- | --- | --- |
| **Windows (x64)** | [CatherineFullBodyPC-v0.2.0-windows-x64.zip](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-windows-x64.zip) ([`.sha256`](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-windows-x64.zip.sha256)) | `efd19f27fa63f7771c626277b0d93b2611a5a59d0b1b358c930ce01af236e0ca` | [View report](https://www.virustotal.com/gui/file/efd19f27fa63f7771c626277b0d93b2611a5a59d0b1b358c930ce01af236e0ca) |
| **Linux / Steam Deck (x86_64, experimental)** | [CatherineFullBodyPC-v0.2.0-x86_64.AppImage](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-x86_64.AppImage) ([`.sha256`](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-x86_64.AppImage.sha256)) | `b4f1ff362c9e329f4823ea3ce6b754a9862cd7437bfac55bff16ea7a99170fa2` | [View report](https://www.virustotal.com/gui/file/b4f1ff362c9e329f4823ea3ce6b754a9862cd7437bfac55bff16ea7a99170fa2) |

**System requirements:**
- **Windows:** Windows 10 (1903 or newer) or Windows 11 (64-bit), Vulkan 1.3 GPU driver, CPU with AVX and LZCNT, and
  about 13 GB of free space for the installed game.
- **Linux / Steam Deck:** x86-64 with glibc 2.31 or newer, Vulkan 1.3 GPU driver, X11 or Wayland, and `curl` for
  updates and Bug Report. FUSE is not required.

Full installation and troubleshooting instructions are available in the
[README](https://github.com/saulob/catherine-full-body-pc#installing).

## Acknowledgements

Thank you to everyone who plays, opens issues, and submits Bug Reports and logs—this release was shaped directly by
your feedback.

- Built on the Vulkan renderer and shader recompiler from [shadPS4](https://github.com/shadps4-emu/shadPS4)
- Launcher interface powered by [TRG Launcher](https://github.com/TekRantGaming/trg-launcher) by TekRantGaming
- Support continued development on [GitHub Sponsors](https://github.com/sponsors/saulob)

[View the full v0.1.1 to v0.2.0 changelog](https://github.com/saulob/catherine-full-body-pc/compare/v0.1.1...v0.2.0)
