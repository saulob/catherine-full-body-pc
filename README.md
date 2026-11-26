# Catherine: Full Body – PC Port

A native Windows port of the PS4 release of Catherine: Full Body. The game's own x86-64 code runs directly on the PC
with a replacement for the PS4 system libraries and a Vulkan renderer derived from
[shadPS4](https://github.com/shadps4-emu/shadPS4). It follows the architecture of
[Odin Sphere Leifthrasir PC](https://github.com/saulob/odin-sphere-leifthrasir-pc) and
[Dragon's Crown Pro PC](https://github.com/saulob/dragons-crown-pro-pc).

**No game files are included.** Bring your own legally obtained, decrypted PS4 package.

## Status

Early bootstrap (`feature/bootstrap-first-boot`, version 0.1.0). The supported build is identified and accepted by the
boot image builder, and the runtime provides 644 of the game's 661 imports. The game starts on a PC (Vulkan, audio and file services come up); the H.264 movies are decoded through
`libSceVideodec2` with MSYS2's FFmpeg. See [docs/FIRST_BOOT.md](docs/FIRST_BOOT.md) for the milestones.

| | |
| --- | --- |
| Supported build | `CUSA14836`, `UP2611-CUSA14836_00-CATHERINEFBUS009`, `APP_VER` 01.00, `VERSION` 01.00 (USA) |
| `eboot.bin` SHA-256 | `715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d` |

## Building

1. Install [MSYS2](https://www.msys2.org) with the CLANG64 toolchain; `.\tools\setup.ps1` lists anything missing.
2. `.\tools\build.ps1` fetches the pinned dependencies and builds `build\cmake\clang64\bin\catherine_full_body.exe`.
3. `.\tools\test.ps1` builds and runs the focused headless tests.
4. Start the program, choose **Install game...** and select your `.pkg`; then **PLAY**.

The version is `CFB_PORT_VERSION` in `CMakeLists.txt`, the only place it is written.

## The launcher

- **Play**: install or reinstall the game from your `.pkg`, the readiness status, **Show this launcher**
- **Display**: Windowed or Borderless Fullscreen (F11 while playing), window size, monitor, graphics card, VSync
- **Controls**: Xbox controllers without setup; every keyboard binding and the window-mode hotkey
- **About**: version, folders, Reset all settings, Detailed logging and the logs folder

## Your data

Everything stays next to the program: `user\cfb.ini` (settings), `user\savedata\`, the shader cache under `user\`,
and one log per run in `logs\` (`build\logs\` for development builds). The installed game lives in `game\`; the `.pkg`
is only read.

## Controllers

Xbox, PlayStation and other controllers SDL knows work without setup. If a controller does nothing, look in the log for
`joystick without a gamepad mapping`: it names the device, its GUID and VID:PID. Add a
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) line for that GUID, ending in `platform:Windows,`,
to the optional `user\gamecontrollerdb.txt` (beside `cfb.ini`) and restart. Its lines add to SDL's own mappings and
replace them for the same GUID; a mapping in `SDL_GAMECONTROLLERCONFIG` keeps priority. The file is only read.

## Documentation

- [docs/GAME_INVENTORY.md](docs/GAME_INVENTORY.md): build identification, hashes, executable and middleware
- [docs/IMPORT_COVERAGE.md](docs/IMPORT_COVERAGE.md): PS4 imports and how each is provided
- [docs/FIRST_BOOT.md](docs/FIRST_BOOT.md): installing, reading the log, milestones
- [docs/REFERENCES.md](docs/REFERENCES.md): what was reused from which project, and what was not
- [gpu/VENDOR.txt](gpu/VENDOR.txt): the video core's upstream commit and local changes

## License

GPL-2.0-or-later ([LICENSE](LICENSE)), as the shadPS4-derived video core requires. Bundled third-party sources keep their
own licenses.
