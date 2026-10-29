# Catherine: Full Body (PS4) – technical inventory

Read-only inspection of the user's own package with `scripts/pkg_info.py`, `scripts/pkg_extract.py --list/--only`,
`scripts/prepare_image.py` and `scripts/game_report.py`. No game data is stored in this repository; only metadata and
hashes are recorded here.

## Supported build

| | |
| --- | --- |
| Title | Catherine: Full Body |
| Title ID | `CUSA14836` (the dump's file name says `CUSA13836`; `param.sfo` and the PKG header say `CUSA14836`) |
| Content ID | `UP2611-CUSA14836_00-CATHERINEFBUS009` (USA, Atlus) |
| Category | `gd` (base game), `APP_TYPE` 1, `FORMAT` obs |
| `APP_VER` / `VERSION` | `01.00` / `01.00` |
| `SYSTEM_VER` | `0x05508000` |
| SDK | `sdk_ver=05508000` (PUBTOOLINFO), procparam `0x05508001`, publishing tool `0x03380000`, created 2020-07-24 |
| `ATTRIBUTE` | `0x00800002`: Cross is the enter button; PS4 Pro (Neo) mode supported. The runtime reports a base PS4. |
| `ATTRIBUTE2` | `0x00000400` |
| Parental level | 9 |
| Add-on service ids | `SERVICE_ID_ADDCONT_ADD_1..7` present, all empty |
| NP | communication id `NPWR17582_00`, NP title `CUSA14836_00` |
| PlayGo | 1 chunk, 1 scenario (the whole game installs at once) |
| Trophies | `sce_sys/trophy/trophy00.trp`, 65 entries (metadata only; trophies are not implemented) |

### Hashes (SHA-256)

| File | SHA-256 |
| --- | --- |
| `Catherine.Full.Body.v1.00-USA-CUSA13836.pkg` (13,124,173,824 bytes) | `ebd462e88e2e4b60779fe2b1f704f3baacb2812d83966663872379faf589cc60` |
| `eboot.bin` (12,582,885 bytes) | `715325ea0a2adec640fa65bab0138de01a11b5bb85d552aba0f3d722eeacf96d` |
| `sce_module/libc.prx` | `5f40313a8df26c151dcd9030be5e16beac5f39be765b7ad5a5db4efd6e304090` |
| `sce_module/libSceFios2.prx` | `fc738742255a798d12854e8d960f7f4cef115515c5d17f27537e241a16b825bd` |
| `sce_sys/param.sfo` | `345634cf610fd37ebce96a253c1da6e9e5726f1a735f5a5e5c5d677c271b685f` |
| `sce_discmap.plt` | `b24ddee7c171ad1e72a6f609af9bfbb780780428f731ce1a402120f7a92635d2` |

The launcher and `scripts/game_profiles.py` identify the build by `TITLE_ID`, `CONTENT_ID`, `APP_VER`, `VERSION` and the
`eboot.bin` hash. Any other build is refused.

## Package

Fake PKG (image key index 3), so it unpacks with the public keys. PFS image 13.1 GB at `0x1280000`, PFSC-compressed,
782 files, 12.4 GB unpacked.

```
eboot.bin                      the game executable
sce_module/libc.prx            SDK libc, linked into the boot image
sce_module/libSceFios2.prx     SDK Fios2 file I/O, linked into the boot image
sce_discmap.plt                disc map
sce_sys/                       param.sfo, icons, pic0/pic1, snd0.at9, npbind/nptitle, playgo, trophy00.trp, about/right.sprx
data/Base.cpk Model.cpk Patch.cpk Puzzle.cpk Shader.cpk keyfree.cpk     CRI CPK archives (2.9 GB)
data/movie/  data/movie2/      100+ CRI Sofdec2 USM movies
data/sound/  data/sound_JP/    CRI ADX2 banks (.acf, .acb, .awb): English and Japanese voices
data/system/font/font0.fnt     the game's own font
data/system/image/*_overlay.png
```

## Executable

| | eboot.bin | libc.prx | libSceFios2.prx |
| --- | --- | --- | --- |
| ELF type | `0xFE10` ET_SCE_DYNEXEC (relocatable) | `0xFE18` PRX | `0xFE18` PRX |
| Entry | `0x39B010` | – | – |
| Code (R X) | `0x000000`, `0x7DA6BC` bytes | `0x0EBFA4` | `0x05C150` |
| RELRO (R) | `0x7DC000`, `0x68000` | `0x08000` | `0x04000` |
| Data (RW) | `0x844000`, `0x5057F0` (file `0x2CB740`) | `0x0BA30` | `0x12852C` |
| TLS | none | `0x490` (init `0x1A0`) | `0x40` |
| `.eh_frame_hdr` | `0x7A7998`, `0x32D24` bytes | yes | yes |
| `DT_INIT_ARRAY` / `DT_PREINIT_ARRAY` | present | present | present |
| `DT_TEXTREL` | set | – | – |
| Relocations | 38,743 RELATIVE, 560 JUMP_SLOT, 60 64-bit | 1,755 (13 TPOFF) | 325 (3 TPOFF) |

The boot image (`scripts/prepare_image.py`, `launcher/boot_image.cpp`) maps the eboot at offset 0 and links libc.prx at
`0xD50000` and libSceFios2.prx at `0xE50000`: 16,631,084 bytes in all. No initial-exec `mov rax, fs:[0]` sequences
exist in any of the three modules. libc's `_init_env` is a bare `RET`, as the runtime's start-up contract requires.

The eboot is ordinary x86-64 code for the PS4's Jaguar CPU: it runs directly on the host, as in the reference ports.
Hosts without MOVBE or BMI1 are covered by the emulation taken from Dragon's Crown Pro PC (`src/isa_emulate.c`).

### Imports

661 distinct imports (eboot 563, libc.prx 91, libSceFios2.prx 81) from 48 `DT_NEEDED` modules. 127 are bound to the
game's own libc.prx and libSceFios2.prx; 534 are left to the host runtime. Coverage per library is in
[IMPORT_COVERAGE.md](IMPORT_COVERAGE.md).

## Middleware and engine

| Area | Finding |
| --- | --- |
| Engine | Atlus GFD (the Persona 5 engine family): `GFD_*` shader constants, `.GMD` models, `.GFS`, `.GAP` animations, `.EPL` effects |
| Archives | CRI File System PS4 Ver.2.76.07 (Jul 19 2018): CPK archives |
| Audio | CRI ADX2 (Atom Ex): ACF/ACB/AWB banks, HCA Codec 1.04.02, HCA Mixer 2.00.02, ADX Codec 1.07, RawPCM 0.50. Decoded in software and played through `libSceAudioOut` (5 imports); no libSceAjm, ATRAC9 or NGS2 imports |
| Video | CRI Sofdec2 (`SofdecDecoderConfig_PS4`, Sofdec.Prime): USM movies with **H.264** video (High profile, level 3.1), decoded by the PS4 hardware through `libSceVideodec2` |
| Fonts | `libSceFont` + `libSceFontFt` (29 imports) with the game's `font0.fnt` |
| Graphics | GNM (`libSceGnmDriver`, 87 imports) and `libSceVideoOut` (11); compiled shaders are likely in `Shader.cpk` (by name, not yet verified) |
| Input | `libScePad` (6), `libSceMouse` (4), `libSceImeDialog` (5) |
| Saves | `libSceSaveData` (14) and `libSceSaveDataDialog` (8) |
| Network / PSN | Np Manager, Matching2, Score (leaderboards), Tus, Commerce, Trophy, Rudp, VoiceQoS, Net, NetCtl, plus Invitation, FriendList and Signin dialogs |
| Other | Zlib (async inflate), Rtc, AppContent (add-ons), Sysmodule, ScreenShot, SharePlay, GameLiveStreaming, VideoRecording, DiscMap |

No touchpad, motion or light-bar API is imported: the generic pad path is enough.

## Languages

`data/sound` (English voices) and `data/sound_JP` (Japanese voices) are both present; the in-game option chooses. No
launcher language option is offered.
