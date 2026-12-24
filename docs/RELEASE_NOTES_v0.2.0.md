# Catherine Full Body PC v0.2.0

v0.2.0 adds an option to remove the black bars of cutscenes, installation from an already extracted game folder, new
controller options, and corrected interface speed at high frame rates. It also fixes several problems players reported.

**No game files are included.** You need your own legally obtained, decrypted PS4 package (`.pkg`) or an already extracted
game folder of a supported build: USA `CUSA14836` **1.00**, or Europe `CUSA15036` **1.00** or **1.01**.

## Highlights

- **Remove Cutscene Borders**: real-time cutscenes without the black bars, in the full 16:9 picture
  ([#10](https://github.com/saulob/catherine-full-body-pc/issues/10))
- **Install from an extracted game folder**, as well as from a `.pkg`
- **Nintendo Controls, Controller Assignment and Keyboard Player**
  ([#8](https://github.com/saulob/catherine-full-body-pc/issues/8))
- **Menus and interface at their original speed** at 60 to 240 FPS
- **Same features on the USA and European builds**: high frame rates, the Brazilian Portuguese translation and online play
- **Safer Story saves**, and a fix for a Rapunzel crash with the Brazilian Portuguese translation
- **Graphics fixes** aimed at the artifacts reported on Intel graphics and at green artifacts

## Remove Cutscene Borders

Turn on **Gameplay > Remove Cutscene Borders** to remove the black bars above and below real-time cutscenes
([#10](https://github.com/saulob/catherine-full-body-pc/issues/10)). The game already draws the whole 16:9 picture behind
the bars, so nothing is zoomed, stretched or cropped. Subtitles, fades and timing stay as they are.

- Off by default; it applies at the next game start
- Works with every render resolution and frame rate
- Pre-rendered movies with the bars in the video itself, such as the opening credits, keep them
- Scenes were framed for the bars, so something they used to hide may show at the top or bottom edge

## Installation from Extracted Game Folders

**Install game...** now offers two choices (CFB-G3DFP8):

- **From PKG file...** for your own `.pkg`
- **From extracted folder...** for a game folder you already extracted, the one with `eboot.bin`, `sce_module` and `sce_sys`

The folder is checked first, and an unsupported or incomplete one is refused before anything changes. Your package or
folder is only read, and reinstalling keeps your saves and settings. In Steam Deck Game Mode, or where Linux has no system
file dialog, the launcher's own chooser can pick the folder with a controller.

## Nintendo Controls and Controller Assignment

New options on the launcher's **Controls** page ([#8](https://github.com/saulob/catherine-full-body-pc/issues/8)):

- **Nintendo Controls** puts the game's confirm and cancel where a Nintendo controller's **A** and **B** are, and swaps the
  other two face buttons too. It follows button positions, so it also works through Steam Input
- **Controller Assignment** gives each connected controller model **Auto**, **Player 1**, **Player 2** or **Disabled**. The
  choice is kept while the controller is unplugged
- **Keyboard Player** lets the keyboard play as **Player 1**, as **Player 2**, or not control the game at all

They apply at the next game start, on Windows and Linux. The game shows Xbox or PlayStation button prompts; there are no
Nintendo prompts. Identical controllers share one assignment.

## High Frame Rate Improvements

At 60, 90, 120, 144, 165 and 240 FPS, more of the interface now keeps its original 30 FPS speed:

- Menu cursor repeat and held scrolling, for stick, D-pad and keyboard
- Menu transitions, dialogs and the options, save and load screens
- Ranking screens, the game over panel and the Rapunzel stage map
- Slides, blinks, pulses, fades and background effects

Transitions and slides move smoothly at the selected rate, still without frame interpolation. High frame rates are
available on all three supported builds. Online play stays at 30 FPS.

## Graphics Improvements

- **Intel graphics** (CFB-BL9NM4): vertex data is now matched to the formats each graphics card supports, and pipelines
  prepared for one format are no longer reused with another
- **Green artifacts** (CFB-7XF8WU, CFB-M3FT5K): corrected a color blending mode that Vulkan handles differently from the
  PS4, and invalid color values no longer spread through the picture

Both changes address the reported artifacts. If you still see them, please send a Bug Report.

The shader cache is rebuilt once after the update, so the first session may compile more shaders than usual.

## Bug Fixes

- **Rapunzel crash with Brazilian Portuguese** (CFB-UZTGFS): the arcade game no longer crashes when it opens with the
  translation, and accented letters are shown correctly
- **Lost Story saves** (CFB-FS5CT5): a save the game could not read is no longer taken for an empty one, and a save that
  would erase existing Story progress is refused. Progress is kept when you move between Story, Babel, Rapunzel and
  Colosseum
- **Closing during a save** (CFB-FS5CT5): closing the window, or pressing Alt+F4, waits up to 5 seconds for a save being
  written
- **Extracted game folders** (CFB-G3DFP8): choosing `eboot.bin` itself now explains which folder to select
- **Ranked Match on the European builds**: the winner of a match is now reported to the leaderboard service, as on the USA
  build
- **Controller prompts**: Automatic follows the controller that plays Player 1

A save lost before this update cannot be brought back by it.

## Updating

Use the update offered by the launcher, or extract the new Windows ZIP over your installation with the program closed. On
Linux, the new AppImage replaces the old one. Your game, saves, settings, trophies and logs are kept, and you do not need to
install the game again.

The new options are off until you turn them on. Online play between v0.1.1 and v0.2.0 uses the same protocol.

The release is not digitally signed. Windows SmartScreen may ask you to confirm the first start (**More info**, **Run
anyway**).

## Known Limitations

- **Linux and Steam Deck are experimental**
- Support for the European builds is experimental
- Rates above 60 FPS are experimental, and your PC must sustain the chosen rate or the game runs slower
- Nintendo Controls with Nintendo controllers is experimental
- Online play is 30 FPS only, between the same game build. Play between two PCs over the Internet, and between Windows
  and Linux, is experimental
- Only Ranked Match leaderboards are online; there is no voice chat
- Some text can still appear in English with the Brazilian Portuguese translation, and start-up takes longer with it
- Render resolutions other than Native are experimental, and 4K needs a powerful graphics card
- On Linux, a stack overflow ends the program without a crash report

## Downloads

**Windows** 10 (1903 or newer) or 11, 64-bit, with a Vulkan 1.3 graphics driver, a processor with AVX and LZCNT, and about
13 GB for the installed game:

- [CatherineFullBodyPC-v0.2.0-windows-x64.zip](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-windows-x64.zip)
  ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-windows-x64.zip.sha256))

**Linux and Steam Deck (experimental)**, x86-64 with glibc 2.31 or newer, a Vulkan 1.3 driver, X11 or Wayland, and `curl` for
updates and Bug Report. FUSE is not required:

- [CatherineFullBodyPC-v0.2.0-x86_64.AppImage](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-x86_64.AppImage)
  ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.2.0/CatherineFullBodyPC-v0.2.0-x86_64.AppImage.sha256))

The `.sha256` files let you check that your download is exactly the published file. Full instructions are in the
[README](https://github.com/saulob/catherine-full-body-pc#installing).

## Thank You

Thank you to everyone who plays, opens issues and sends Bug Reports and logs: most of this release comes from them. To
support the project: [GitHub Sponsors](https://github.com/sponsors/saulob).

## Full Changelog

[View the complete v0.1.1 to v0.2.0 comparison](https://github.com/saulob/catherine-full-body-pc/compare/v0.1.1...v0.2.0)
