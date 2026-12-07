# Catherine: Full Body PC 0.1.0

The first release of the native Windows port. No game files are included: it needs a decrypted PS4 package of one of
the supported builds.

## Download

`CatherineFullBodyPC-v0.1.0-windows-x64.zip` and its `.zip.sha256`. Unzip anywhere you can write to and start
`catherine_full_body.exe`; the launcher installs the game from your `.pkg`. Everything the program writes stays in its
folder (`user\`, `logs\`, `game\`). There is no installer. From a later release on, the launcher offers the update itself
(README, "Updates"): this release holds `trg-updater.exe`, the helper that installs it, so 0.1.0 can install a future
package. Until a later release is published on GitHub, the check finds nothing and stays silent.

## Supported

- Windows 10 and 11, x64, with a Vulkan GPU. Linux is not supported in this release.
- `CUSA14836` USA 1.00, `CUSA15036` Europe 1.00 and 1.01 (identified by metadata and executable hash; any other build is
  refused with a diagnostic report in the log).

## What it does

- The game's own code runs natively; movies, audio, saves, trophies (kept on this PC) and the six additional content
  sets already in the game files (Enable DLC Content).
- Launcher: display, graphics (render resolution, SMAA, FSR 1, RCAS, texture filtering), gameplay, controls and
  rebinding, trophies, Bug Report with My reports, Online.
- Frame rate: 30 FPS ("Original", the default). 60, 90, 120, 144, 165 and 240 FPS are experimental and single player
  only: 60 FPS has been played through, 90 to 240 FPS are checked by emulation only. Unlimited is not offered.
- Online versus through the port's service (`https://cfb.saulobenigno.workers.dev`), off by default, at **30 FPS only**.
  With any other frame rate the launcher says so and the game plays offline: choose Gameplay > Frame rate > 30 FPS
  (Original) and restart to play online. The lobby refuses games and rooms of any other rate as well. Players meet only
  players of the same build family and Enable DLC Content setting. Bug Report works at every frame rate.
- Movies are decoded by an LGPL build of FFmpeg 8.1.3 (H.264 and HEVC decoders and `swscale` only), built from the
  pinned source release in `gpu/ffmpeg.txt`; its licence and source location are in the package's `licenses\`.
- Saves are written to a working copy and swapped in whole when the game finishes saving, so an interrupted save leaves
  the previous one intact; a swap that cannot be finished refuses the save's next mount rather than drop either copy.

## Validation status

| area | state |
| --- | --- |
| 30 FPS, USA 1.00 | played |
| 60 FPS | played through |
| 90 to 240 FPS | emulation and automated checks only; not play-tested |
| Europe 1.00 and 1.01 | supported by static evidence: the same executable code as USA 1.00 (regional NP data only), identified by hash and patched at the same verified sites by the automated checks; saves kept under `CUSA15036`, apart from USA's. Not play-tested for this release |
| Offline start-up above 30 FPS | USA 1.00: the game's "continue without the network?" question is answered by the runtime only after the check is located in the executable by its instructions and the dialog is identified as the game's own message 8; automated checks and a Unicorn execution of the game's start-up code. Europe 1.00 and 1.01: no executable was available to demonstrate this; if the check is not located the runtime refuses the question and the log says so, and start-up stays on the sign-in dialogs. Not play-tested |
| Online | 30 FPS only; a match between two instances on one PC; no match between two PCs over the Internet yet |
| Save commit model | synthetic tests (interrupted commits at each step, failed swaps, autosave cycles, read-only and concurrent mounts, regions, reinstall); needs a save, quit and reload test |
| Bug Report through `cfb` | tested against the local development service; the production `cfb` Worker is deployed by hand in three stages (server/online/README.md) |

## Known limits

- Windows only. Linux, Steam Deck and an AppImage are not part of this release, and Windows/Linux parity is not claimed.
- The self-updater is Windows only and has had no run against a published release: it is checked by automated tests
  with a synthetic 0.1.1 package; the first real update is the manual acceptance step below. No RecompLauncher manifest.
- Online play is 30 FPS only and has had no Internet play test.
- The game prints `s_eError : 0x1` and `syncReadAutoSaveDatat : 0x1` after loading and after saving. In every log
  examined they follow successful operations (each read-only load of an existing save, each `SYSTEM.DAT` write), but
  their meaning in the game's code has not been confirmed.
- See [ONLINE.md](ONLINE.md) "Known limits" for the online details.

## Manual acceptance (USA 1.00)

1. Unzip into a new folder, start the launcher, install from the `.pkg`, start the game at 30 FPS.
2. New game; play to the first save; quit from the menu; start again and continue from that save. Repeat once with an
   autosave, and once by closing the window during a later save, then confirm the previous save still loads.
3. 60 FPS: play one stage and a cutscene; the launcher's Online page shows the 30 FPS notice and the game logs
   `Online: multiplayer requires 30 FPS`.
4. Back at 30 FPS with Online on: two PCs meet and finish a match through `cfb` (after the Worker's stage 3).
5. File a Bug Report at 60 FPS and at 30 FPS; both appear in My reports and in the `cfb` dashboard's Bugs tab.
6. Movies play with sound at 30 and 60 FPS.
7. Update, before publishing: run `.\tools\test.ps1 -UpdaterUI`. It opens a test build of the launcher over a throwaway
   installation, with a synthetic 0.1.1 package served from this PC. Check the banner, version 0.1.1, the release notes
   link, **UPDATE NOW**, the download progress, **RESTART TO UPDATE** and the restart, then close the launcher and read
   the printed checks. The reopened test build still reports 0.1.0 (the same binary) and logs "The update address is not
   secure" for GitHub's address, which it refuses by design. This does not exercise the shipped launcher's GitHub
   download.
8. Update, once a later release exists: from a copy of the 0.1.0 package, open the launcher, check the banner,
   **UPDATE NOW**, **RESTART TO UPDATE**; the launcher reopens at the new version with settings, saves and the installed
   game unchanged.

Europe needs no separate run for this release; its status is the static evidence above.
