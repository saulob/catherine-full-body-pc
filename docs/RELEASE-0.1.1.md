# Catherine Full Body PC v0.1.1

v0.1.1 is a hotfix release. It fixes a crash during Vulkan start-up on affected NVIDIA graphics drivers. Nothing else in
how the game plays changes from v0.1.0.

**No game files are included.** You need your own legally obtained, decrypted PS4 package (`.pkg`) of a supported build:
USA `CUSA14836` **1.00**, or Europe `CUSA15036` **1.00** or **1.01**.

## Highlights

- **Fixed a start-up crash on affected NVIDIA drivers.** The game could close right after selecting the graphics card
- **Safe fallback**: when the driver misbehaves, the port turns off its pipeline binary cache for that session and the
  game starts normally

## Fixes

### Crash during Vulkan initialization

While the Vulkan device was being set up, a driver call that reads the pipeline binary cache key could return with a CPU
register that Windows requires it to preserve already overwritten. The program then crashed with an access violation.

The problem was reproduced and confirmed fixed with an **NVIDIA GeForce RTX 4070** on the driver the log reports as
**621.1.0.0**. It does not mean that every NVIDIA driver or card is affected.

The port now makes that one call through a small guard that restores the registers and checks what the driver changed:

- **Driver behaves correctly**: the pipeline binary cache works as before
- **Driver changed a register**: the pipeline binary cache stays off for that session and the log says so:
  `GPU: vkGetPipelineKeyKHR changed callee-saved registers: ...; the pipeline binary cache is off this session`

With the cache off, pipelines are compiled the normal way. The game works as usual, but compiling the same pipelines can
take longer than with the cache.

## Updating from v0.1.0

Use the update offered by the launcher, or extract the new Windows ZIP over your installation with the program closed. On
Linux, the new AppImage replaces the old one. Your game, saves, settings, trophies and logs are kept.

If v0.1.0 closes on start-up, the launcher still opens before the game starts, so you can update from there. If the
launcher is turned off, hold **Shift** while starting, or start with `--launcher`.

This is the first release the v0.1.0 self-updater can install, so it has not been confirmed in real use yet. A failed or
interrupted update is undone; if it does not work, use the manual way above.

Online play between v0.1.0 and v0.1.1 uses the same protocol.

## Windows

`CatherineFullBodyPC-v0.1.1-windows-x64.zip`: Windows 10 (1903 or newer) or 11, 64-bit, a Vulkan 1.3 graphics driver, a
processor with AVX and LZCNT, and about 13 GB for the installed game. Extract the ZIP into a folder you can write to, run
`catherine_full_body.exe` and choose **Install game...**

The release is not digitally signed. Windows SmartScreen may ask you to confirm the first start (**More info**, **Run
anyway**).

## Linux and Steam Deck (experimental)

`CatherineFullBodyPC-v0.1.1-x86_64.AppImage`: a native Linux x86-64 program, with no Proton or Wine. It is built on Ubuntu
20.04, so it runs on glibc 2.31 or newer, and needs a Vulkan 1.3 driver, X11 or Wayland, and `curl` for updates and Bug
Report. FUSE is not required.

Linux and Steam Deck are **experimental**: the AppImage has **not yet been played on a Linux desktop** and has **not been
tested on a Steam Deck**. The driver guard above is specific to Windows; the Linux program makes the same call as before.

## Known limitations

- High frame rates are available on USA 1.00 only; above 60 FPS they need more play testing
- Online play is 30 FPS only, between the same game build. No match between two PCs over the Internet, and none between
  Windows and Linux, has been played yet
- Only Ranked Match leaderboards are online; there is no voice chat
- Parts of the Brazilian Portuguese translation can still appear in English, more of it on the European builds
- With the Brazilian Portuguese translation, start-up takes noticeably longer while the translated resources are built
- 4K needs a powerful graphics card
- On Linux, a stack overflow ends the program without a crash report

## Validation

Focused automated test groups were run on the release sources. The complete test suite was **not** run again.

| System | Test group | Result |
| --- | --- | --- |
| Windows | Graphics (driver call guard, pipeline cache, device loss, presentation, crash detection) | 7 of 7 suites passed |
| Windows | Packaging and hardening | 7 of 7 passed |
| Windows | Updater | 7 of 7 passed |
| Linux (Ubuntu 20.04) | Graphics | Passed |
| Linux (Ubuntu 20.04) | Packaging | Passed |
| Linux (Ubuntu 20.04) | Updater and downloads | Passed |

The fix was confirmed in gameplay on Windows with a development build of the same source change: RTX 4070, driver
621.1.0.0, 1440p, 60 FPS and Brazilian Portuguese, from start-up to a normal exit. The final v0.1.1 packages were not
launched or played as part of this validation.

The AppImage was inspected without being started: its highest required glibc symbol version is 2.30, within the 2.31
baseline.

## Security

**Unresolved antivirus detection:** Microsoft's scanning engine has flagged `catherine_full_body.exe` with a heuristic
(machine-learning) detection, named `Trojan:Win32/Wacatac.B!ml` and, in an earlier scan of the same file,
`Program:Win32/Wacapew.C!ml`. A review of this build found no irregularity that explains it. The detection has not been
cleared: it has not been proven to be a false positive, and this is not a guarantee that the file is free of malware.
Microsoft Defender on the maintainer's computer raised no alert during the maintainer's test.

Use these SHA-256 values to check that your download is exactly the published file:

| File | SHA-256 |
| --- | --- |
| `CatherineFullBodyPC-v0.1.1-windows-x64.zip` | `6ddde8268b8c2cc6bfebceed3f2bfd9d5c6e2713953d9967e8c883a827d897c7` |
| `CatherineFullBodyPC-v0.1.1-x86_64.AppImage` | `9156c18dc0a3097b07d1aeee12c14140229044d13470bcee9238ecb29cbbe198` |
| `catherine_full_body.exe` | `d978c164fe7584ced1d5d27466f42aa267659c67940609690a884e523ceff273` |
| `trg-updater.exe` | `c9067e56afd25a13536569c1746a5c94e26d40f3b14e17da7445eb1a71a17639` |

The `.sha256` files attached to the release hold the ZIP and AppImage hashes. `catherine_full_body.exe` and
`trg-updater.exe` are the programs inside the Windows ZIP.

## Downloads

- [CatherineFullBodyPC-v0.1.1-windows-x64.zip](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.1/CatherineFullBodyPC-v0.1.1-windows-x64.zip)
  ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.1/CatherineFullBodyPC-v0.1.1-windows-x64.zip.sha256))
- [CatherineFullBodyPC-v0.1.1-x86_64.AppImage](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.1/CatherineFullBodyPC-v0.1.1-x86_64.AppImage)
  ([SHA-256](https://github.com/saulob/catherine-full-body-pc/releases/download/v0.1.1/CatherineFullBodyPC-v0.1.1-x86_64.AppImage.sha256))

Full instructions are in the [README](https://github.com/saulob/catherine-full-body-pc#installing).

## Thank you

Thank you to everyone who played v0.1.0 and sends Bug Reports and logs. To support the project:
[GitHub Sponsors](https://github.com/sponsors/saulob).

## Full comparison

[View the complete v0.1.0 to v0.1.1 comparison](https://github.com/saulob/catherine-full-body-pc/compare/v0.1.0...v0.1.1)
