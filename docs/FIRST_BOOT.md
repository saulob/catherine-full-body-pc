# First boot

## Build and checks (headless)

From a PowerShell prompt in the repository:

```powershell
.\tools\setup.ps1
.\tools\build.ps1
.\tools\test.ps1
```

`build.ps1` installs the MSYS2 packages that are missing (NASM included), fetches the pinned dependencies
(`gpu\deps.txt`), builds the LGPL FFmpeg once, configures CMake once and builds
`build\cmake\clang64\bin\catherine_full_body.exe`. `test.ps1` and `package-release.ps1` prepare the same way on their own;
`test.ps1` builds and runs the focused tests, none of which opens a window. `setup.ps1` only reports what is missing.

## Installing the game

The launcher installs the game from your own `.pkg`, as in the reference ports. Start the program once
(`build\cmake\clang64\bin\catherine_full_body.exe`), choose **Install game...** on the Play page, then
**From PKG file...** and select `game\Catherine.Full.Body.v1.00-USA-CUSA13836.pkg`. The package is only read.
**From extracted folder...** installs from an already extracted game folder instead (the one with `eboot.bin`,
`sce_module` and `sce_sys`), also only read. The development build writes:

| Folder | Contents |
| --- | --- |
| `game\prepared\CUSA14836-1.00` | the unpacked game, the guest's `/app0` (about 13 GB) |
| `build\image\CUSA14836-1.00` | `boot.bin` and `image.json`, the loader's boot image |
| `user\` | `cfb.ini`, saves, the shader cache |
| `build\logs\` | one `catherine_full_body_NNN.log` per run |

Headless alternatives:

```powershell
build\cmake\clang64\bin\catherine_full_body.exe --install game\Catherine.Full.Body.v1.00-USA-CUSA13836.pkg
build\cmake\clang64\bin\catherine_full_body.exe --check-game game\prepared\CUSA14836-1.00 build\image\CUSA14836-1.00
build\cmake\clang64\bin\catherine_full_body.exe build\image\CUSA14836-1.00\boot.bin --app0 game\prepared\CUSA14836-1.00 --cpu-only --check-imports
```

`--check-imports` should print the 17 trapped imports of [IMPORT_COVERAGE.md](IMPORT_COVERAGE.md) and
`Imports: 17 missing`.

## Reading the log

The boot path reports these stages in order. The first one missing is where to look.

| Line | Meaning |
| --- | --- |
| `[run] Catherine: Full Body PC 0.1.0, Windows ...` / `[run] CPU ...` | start, host and processor |
| `CPU: emulating MOVBE` (only on such CPUs) | the Jaguar instructions the host lacks are emulated |
| `Launcher: game files in ...: valid` / `Launcher: build CUSA14836 1.00 USA` | installation recognized |
| `CFB: game build CUSA14836 1.00 USA` | the boot image matches the supported eboot |
| `GPU: window and Vulkan presenter ready; SDK 0x05508001, N HLE symbols` | window, Vulkan device and presenter |
| `Boot image: 16631084 bytes, ...` / `Mapped ... applied ... relocations` | guest image mapped, imports bound |
| `Starting linked module 0 ...` / `Module 0 initializer returned 0` | SDK 5.5 `libc.prx` initialized (then `libSceFios2.prx`) |
| `Entering original x86-64 code at guest offset 0x39b010` | the first guest instruction is about to run |
| `Runtime: UserService initialized` / `Runtime: system module 0x... loaded` | the game's own start-up |
| `STOP: first unsupported PS4 import: ...` | the game called an import this runtime does not implement; the caller's return offset follows |
| `CRASH REPORT` | a fatal fault: exception, faulting module or guest offset, registers, stack |

## Milestones

| | Milestone | State |
| --- | --- | --- |
| A | Game identified, repository bootstrapped | done ([GAME_INVENTORY.md](GAME_INVENTORY.md)) |
| B | Executable accepted by the boot image builder | done with the Python builder (`scripts/prepare_image.py`); the native builder is the same code path, checked at the first install |
| C | Native host starts, runtime initializes | needs the first manual build and run |
| D | Major imports resolved | 644 of 661 statically; to be confirmed by `--check-imports` |
| E–J | GPU, VideoOut window, first frame, audio/input, title, gameplay | not reached yet |

## Movies

The game's movies are H.264 USM files decoded through `libSceVideodec2` (`gpu/shadps4/core/libraries/videodec`, from
shadPS4, with the LGPL FFmpeg of `gpu/ffmpeg.txt`, as in the other PS4 ports). Output is NV12 with the picture info after the frame.
Return the log from the first run past the first movie; the `STOP:` or `CRASH REPORT` line is the next gap.
