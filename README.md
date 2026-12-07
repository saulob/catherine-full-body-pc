# Catherine: Full Body – PC Port

A native Windows port of the PS4 release of Catherine: Full Body. The game's own x86-64 code runs directly on the PC
with a replacement for the PS4 system libraries and a Vulkan renderer derived from
[shadPS4](https://github.com/shadps4-emu/shadPS4). It follows the architecture of
[Odin Sphere Leifthrasir PC](https://github.com/saulob/odin-sphere-leifthrasir-pc) and
[Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc).

**No game files are included.** Bring your own legally obtained, decrypted PS4 package.

## Status

Version 0.1.0, for Windows x64 only ([release notes](docs/RELEASE-0.1.0.md)). The supported build is identified and accepted by the
boot image builder, and the runtime provides 644 of the game's 661 imports. The game starts on a PC (Vulkan, audio and file services come up); the H.264 movies are decoded through
`libSceVideodec2` with an LGPL FFmpeg built from the pinned source release (`gpu\ffmpeg.txt`: only the H.264 and HEVC
decoders and `swscale`). See [docs/FIRST_BOOT.md](docs/FIRST_BOOT.md) for the milestones.

| | |
| --- | --- |
| Supported build | `eboot.bin` SHA-256 |
| --- | --- |
| `CUSA14836` USA, `UP2611-CUSA14836_00-CATHERINEFBUS009`, `APP_VER` 01.00 | `715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d` |
| `CUSA15036` Europe, `EP0177-CUSA15036_00-CATHERINEFBEU009`, `APP_VER` 01.00 | `c60bf0f29d5000f385c4cc53c43173c1d80d496e1794bd6b7e2b3f668a328942` |
| `CUSA15036` Europe, SDK 5.05 backport package, `APP_VER` 01.01 | `77082df94e4ee69650a7d456c41fb26307f1d76927698158c8e8bc01de99bef0` |

The European executables are the USA code with regional NP data (title ID, NP title secret, age rating 18); the
backport only lowers the SDK version stamps. They share the USA patch sites, archives (`data/*.cpk`) and trophy set
`NPWR17582_00`. Saves are kept per title ID. A package is recognized by its metadata and executable, never by its
file name.

On Intel processors the game's vector math gets the PS4's results for its two estimate instructions, RSQRTPS and RCPPS
(`docs/GAME_PATCHES.md`). Without that, a block pulled over an edge could leave Vincent falling instead of hanging. This
correction is not yet validated in play.

## Building

1. Install [MSYS2](https://www.msys2.org); nothing else is installed by hand.
2. `.\tools\build.ps1` installs the MSYS2 packages that are missing (NASM included), fetches the pinned dependencies,
   downloads, verifies and builds the LGPL FFmpeg once into `cache\deps\ffmpeg` (MSYS2's own FFmpeg is GPL and never
   used), and builds `build\cmake\clang64\bin\catherine_full_body.exe`. Later runs reuse whatever is current.
3. `.\tools\test.ps1` prepares the same way, then builds and runs the focused headless tests; `.\tools\package-release.ps1`
   does too, for the release. `.\tools\setup.ps1` only reports what is missing.
4. Start the program, choose **Install game...** and select your `.pkg`; then **PLAY**.

Any other build of Catherine: Full Body (another region, version, update or executable revision) is refused before
anything is unpacked or changed. The launcher reads the package or folder in place and writes a technical report
between `UNSUPPORTED BUILD DIAGNOSTICS BEGIN` and `END` to the log, which is kept even with Detailed logging off;
**Open logs folder** shows it. A package encrypted for a console is reported from its metadata alone, and the report
lists the executable's imports the runtime does not implement.

The version is `CFB_PORT_VERSION` in `CMakeLists.txt`, the only place it is written.

## The launcher

- **Play**: install or reinstall the game from your `.pkg`, the readiness status, **Show this launcher**
- **Display**: Windowed or Borderless Fullscreen (F11 while playing), window size, monitor, graphics card, VSync,
  Letterbox or Stretch, FSR 1 upscaling, RCAS sharpening and its strength
- **Graphics**: Render resolution (see below), SMAA anti-aliasing and texture filtering (2x to 16x)
- **Gameplay**: Frame rate (30 FPS (Original), the default; 60, 90, 120, 144, 165 and 240 FPS render every frame
  natively with the whole game running at that rate and timing corrections that keep its original speed, including
  block moves and falls and the puzzle input and commands. 60 FPS has been played through; 90 to 240 FPS are checked by
  emulation and still need play testing. Unlimited is not offered; a settings file from an older version that still holds
  it shows it by name, and PLAY stays refused until another rate is chosen. Rates above 30 FPS
  need the Windows build; elsewhere the game runs at 30 FPS and the log says why), Text Language (English, French, Italian, German, Spanish;
  voices are chosen in the game's own options),
  the frame rate and render resolution in the window title, the frame counter, Skip Intro, Enable DLC Content (see
  below), Trophy notifications and, on Windows, Allow overlay programs
- **Controls**: connected controllers, Controller prompts (Automatic, Xbox, PlayStation), the optional `gamecontrollerdb.txt`, a binding for every PS4
  button (press the controller button to use; Esc cancels) and the default controller layout; every keyboard binding
  and the window-mode hotkey
- **Trophies**: the game's 56 trophies with their progress, kept on this PC (see below)
- **Bug Report**: send a report and follow **My reports**
- **About**: version, folders (game, user, saves), Reset all settings, Detailed logging and the logs folder

For a short frame-rate comparison, record a run at **30 FPS (Original)**, then repeat the same
first-puzzle movements at the desired setting. The normal exit log ends with a `TIMING VALIDATION` report.
See [the timing validation steps](docs/GAME_PATCHES.md#timing-validation).

Every new graphics option is off by default, so the game looks as it did until one is changed; all of them apply at the
next game start. The launcher shares its look with the author's other PS4 ports: sidebar icons, Catherine's pink on a
dark plum palette and the application icon (`assets/launcher/README.md`, `packaging/icons/README.md`,
[docs/THIRD-PARTY.md](docs/THIRD-PARTY.md)).

The launcher does not need Vulkan to open. Its window is drawn with Direct3D 11 on Windows (SDL's software renderer if
Direct3D 11 cannot present a first frame) and with SDL's first working renderer, then software, on Linux. The graphics
card list is detected in the background after the window appears; until then the saved card is shown. If Vulkan cannot
run the game, **PLAY** explains why and the launcher stays open.

**Software recovery mode.** If the launcher window does not open, start it with SDL's software renderer only:

```
catherine_full_body.exe --launcher --launcher-renderer software
```

`--launcher-renderer` takes `auto` (the default order above) or `software`. It applies to that run's launcher windows only
and is never saved. Recovery mode only changes how the launcher draws: it does not detect graphics cards on its own, but
**PLAY** still checks that Vulkan can run the game and explains why when it cannot.

Graphics card detection runs in a separate background process, so a driver that hangs or crashes there cannot freeze or
close the launcher; it is stopped after 15 seconds or when the launcher closes. If it hung or crashed, later starts do not
detect on their own (`user\gpu_probe.pending` records why) until a **PLAY** check succeeds.

The **Bug Report** page sends a description and one session log, after a privacy filter, to the developer, only when
**Send report** is pressed; the optional preview shows exactly what goes out. A crash report (minidump) of that session goes along
unless unticked; it is not filtered. The log chosen by default is the last session that played the game, not the
launcher session the report is sent from. Its first line names the session, build, frame rate and how complete its
puzzle capture is.

A log up to 1 MiB (1048576 bytes, session line included) is sent whole. A larger one keeps these parts in full:
- the capture's records;
- `TIMING VALIDATION`;
- the encoded whole capture.

A first line names whatever was left out. An encoded capture that is damaged, or that holds a user name, a computer
name or a private folder, is never sent. **My reports** follows each report's status and the developer's replies, and asks
whether a fix worked. Builds without an online service (`CFB_ONLINE_SERVICE_URL` empty, see `server/online`)
prepare and preview reports but never send them.

Online play (the launcher's **Online** page and the game's own online versus menus) and Bug Report use one service, the
`cfb` Worker (`https://cfb.saulobenigno.workers.dev`, dashboard at `/admin`); see
[docs/ONLINE.md](docs/ONLINE.md) and [server/online/README.md](server/online/README.md). Friends are added on the
launcher's Online page and invited inside the game: in its Online menu, Y (Triangle) opens the friend picker.

Online multiplayer runs at **30 FPS (Original)** only in 0.1.0. With a higher Frame rate the game starts offline,
the Online page says so, and the lobby refuses rooms, searches and joins from a game at another rate; choose
**Gameplay, Frame rate, 30 FPS (Original)** and restart the game to play online. Single player keeps every rate, and Bug
Report works at any rate.

### Enable DLC Content

The six additional content sets are already inside the supported builds' game files (`data/Base.cpk`). **Gameplay,
Enable DLC Content** makes them available in the game on this PC; nothing is installed or downloaded, and no DLC
package is needed. It is **off** by default, and a change applies the next time the game starts.

- Playable Character Set
- Catherine Ideal Voice: Pretty Set
- Catherine Ideal Voice: Lovely Set
- Catherine Ideal Voice: Sexy Set
- Persona 5: Joker and Phantom Thieves Commentary
- Horn-Rimmed Glasses

The option only affects this game on this PC: it is not a PlayStation Network purchase, ownership record or online
entitlement. With it off, the game behaves as the base game. Saves are never changed by it.

## Render resolution and Skip Intro

**Render resolution** sets the size the game draws its picture at: Native (1920x1080, the game as made), 480p (854x480),
720p, 1440p, 1800p or 4K. The game's menus, text, logos and movies are laid out on a 1920x1080 screen; at every size
they are scaled to cover the picture as they do at Native. Above Native the game's graphics memory grows to hold the
larger picture (up to 950 MiB more at 4K). Sizes other than Native are experimental. **Skip Intro**
skips the ATLUS and CRI logos and the opening movie at start; story movies and the title screen's demo movie still
play. Both change the supported game in memory only, after checking every instruction they touch; on any other build,
or if a check fails, the game runs as made and the log says why. `docs/GAME_PATCHES.md` describes both.

## Exit Game

The main menu has a sixth entry, **Exit Game**, on the empty piano key below Config, with the game's own cursor,
sounds and description. The label is in the game's text language (Exit Game, Quitter le jeu, Esci dal gioco, Spiel
beenden, Salir del juego; the voice language does not matter). Confirming it closes the game the way closing the window
does: the game waits at most 5 seconds for save data being written, leaves the online room and ends its log normally.
The label is cut from letters of your own menu art when the game starts and the file is only read, so nothing of the game's art is stored in this program. It is added only to a verified game
build: on any other build, or if a check fails, the menu keeps its five entries and the log says why
(`docs/GAME_PATCHES.md`).

## Trophies

Trophies the game unlocks are kept in `user\trophies\<NP Communication ID>\`, apart from the saves, and survive a
reinstall of the same build. The trophy names, descriptions and icons come from the game's own `trophy00.trp`, whose
lists are encrypted: the **Trophies** page asks for your own Trophy Key (32 hexadecimal digits, or imported from a shadPS4
`keys.json` or `config.toml`). No key is included, generated or sent anywhere; without one, unlocks are still recorded
and listed by number. On PS4 the system, not the game, announces a trophy; on PC a short notice in the top right corner
does instead (its icon, and its name and grade when the Trophy Key is set). **Trophy notifications** on the Gameplay
page turns that notice off; trophies are still unlocked and saved.

## Overlay programs

With **Allow overlay programs** on, PLAY starts the game as a separate process of the same program, so recording, chat
and performance overlays attach to the game alone. It continues the launcher's log; settings, saves and Bug Report are
unchanged. Off (the default) starts the game in the launcher's process as before.

## Your data

Everything stays next to the program: `user\cfb.ini` (settings), `user\savedata\`, the shader cache under `user\`,
`user\bug_reports.json` (My reports and their private receipts) and `user\bug_report_pending.json` (sent reports not yet
confirmed), both readable by your Windows account only, and one log per run in `logs\` (`build\logs\` for development
builds). The installed game lives in `game\`; the `.pkg`
is only read.

## Updates

When the launcher opens it asks GitHub, in the background, whether a newer stable release exists; offline, with no
release or on any error it says nothing and nothing waits for it. A newer release shows a banner with its version and
notes. **UPDATE NOW** downloads the package with a progress bar (**RETRY** after a failure), checks its SHA-256 and unpacks
it into a private folder; **RESTART TO UPDATE** closes the launcher, replaces the program files with a backup that is
restored if anything fails, and reopens the launcher. Nothing is installed without that confirmation. Your settings,
saves, trophies, shader cache, Bug Report receipts, online identity, logs and installed game are never touched. Prereleases
are ignored, a release is never installed over a newer version, and a development build or a folder with no
`trg-updater.exe` is never updated: use a release package. An update is refused when the disk is too full for it and its
backup, when the installation folder is reached through a link or junction, or when the package lacks a DLL the program
needs. If the update is cut off (a crash, power loss or a killed process), the files it had replaced are put back from
the backup the next time the program starts, which then restarts at the previous version; if it no longer
starts, run `trg-updater.exe` from the game folder to do the same. Should that fail, unzip the release package into a new folder and
move `user\`, `game\` and `logs\` into it: player data is still untouched.

## Controllers

Xbox, PlayStation and other controllers SDL knows work without setup. If a controller does nothing, look in the log for
`joystick without a gamepad mapping`: it names the device, its GUID and VID:PID. Add a
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) line for that GUID, ending in `platform:Windows,`,
to the optional `user\gamecontrollerdb.txt` (beside `cfb.ini`) and restart. Its lines add to SDL's own mappings and
replace them for the same GUID; a mapping in `SDL_GAMECONTROLLERCONFIG` keeps priority. The file is only read.

Controller bindings set on the Controls page are saved as `pad_cross = b` lines in `cfb.ini` and applied at the next game
start, in the same `CFB_PAD_MAP` format; a `CFB_PAD_MAP` environment variable still overrides the buttons it names. A
bound PS4 button no longer answers its default button; L2 and R2 also keep their triggers.

## Documentation

- [docs/GAME_INVENTORY.md](docs/GAME_INVENTORY.md): build identification, hashes, executable and middleware
- [docs/IMPORT_COVERAGE.md](docs/IMPORT_COVERAGE.md): PS4 imports and how each is provided
- [docs/FIRST_BOOT.md](docs/FIRST_BOOT.md): installing, reading the log, milestones
- [docs/REFERENCES.md](docs/REFERENCES.md): what was reused from which project, and what was not
- [docs/GAME_PATCHES.md](docs/GAME_PATCHES.md): render resolution and Skip Intro: verified sites, memory, limits
- [gpu/VENDOR.txt](gpu/VENDOR.txt): the video core's upstream commit and local changes
- [docs/RELEASE-0.1.0.md](docs/RELEASE-0.1.0.md): what 0.1.0 holds, what is validated and its known limits
- [docs/RELEASE_SECURITY.md](docs/RELEASE_SECURITY.md): packaging, release checks, licences and VirusTotal
- [docs/BACKLOG.md](docs/BACKLOG.md): work planned after 0.1.0

## License

GPL-2.0-or-later ([LICENSE](LICENSE)), as the shadPS4-derived video core requires. Bundled third-party sources keep their
own licenses. The online service in `server/online` is GPL-2.0-only, as declared by the service it comes from; it runs on
Cloudflare and is not part of the Windows package.
