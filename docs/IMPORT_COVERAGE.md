# Import coverage

`CUSA14836` 1.00: 661 imports. Native means bound to the game's own `libc.prx` / `libSceFios2.prx` by the boot image
builder; Runtime means implemented by this port (`src/runtime_*.c`, or the video core for GnmDriver, VideoOut and kernel
event queues); From Odin/Dragon counts the runtime imports that already existed in Odin Sphere Leifthrasir PC or
Dragon's Crown Pro PC. Trapped imports stop the game with `STOP: first unsupported PS4 import: ...` when called.

| Library | Imports | Native | Runtime | From Odin/Dragon | Trapped |
|---|---:|---:|---:|---:|---:|
| libkernel | 130 | 0 | 130 | 115 | 0 |
| libSceGnmDriver | 87 | 0 | 87 | 87 | 0 |
| libc | 83 | 83 | 0 | 0 | 0 |
| libSceNpMatching2 | 31 | 0 | 31 | 21 | 0 |
| libSceFios2 | 29 | 29 | 0 | 0 | 0 |
| libSceFont | 27 | 0 | 27 | 17 | 0 |
| libSceRudp | 20 | 0 | 4 | 0 | 16 |
| libSceNpScore | 20 | 0 | 20 | 15 | 0 |
| libSceNpManager | 16 | 0 | 16 | 15 | 0 |
| libSceLibcInternal | 16 | 15 | 1 | 1 | 0 |
| libSceSaveData | 14 | 0 | 14 | 9 | 0 |
| libSceVoiceQoS | 14 | 0 | 13 | 0 | 1 |
| libSceVideoOut | 11 | 0 | 11 | 11 | 0 |
| libSceVideodec2 | 9 | 0 | 9 | 0 | 0 |
| libSceSaveDataDialog | 8 | 0 | 8 | 8 | 0 |
| libSceNet | 8 | 0 | 8 | 8 | 0 |
| libSceNpTrophy | 8 | 0 | 8 | 7 | 0 |
| libSceNpTus | 8 | 0 | 8 | 8 | 0 |
| libSceRtc | 7 | 0 | 7 | 6 | 0 |
| libSceMsgDialog | 7 | 0 | 7 | 7 | 0 |
| libSceUserService | 6 | 0 | 6 | 6 | 0 |
| libSceErrorDialog | 6 | 0 | 6 | 5 | 0 |
| libSceInvitationDialog | 6 | 0 | 6 | 0 | 0 |
| libSceSystemService | 6 | 0 | 6 | 5 | 0 |
| libSceNetCtl | 6 | 0 | 6 | 5 | 0 |
| libScePad | 6 | 0 | 6 | 6 | 0 |
| libSceFiber | 6 | 0 | 6 | 6 | 0 |
| libSceImeDialog | 5 | 0 | 5 | 5 | 0 |
| libSceNpFriendListDialog | 5 | 0 | 5 | 0 | 0 |
| libSceZlib | 5 | 0 | 5 | 0 | 0 |
| libSceNpCommerce | 5 | 0 | 5 | 4 | 0 |
| libSceSigninDialog | 5 | 0 | 5 | 2 | 0 |
| libScePosix | 5 | 0 | 5 | 0 | 0 |
| libSceAudioOut | 5 | 0 | 5 | 5 | 0 |
| libSceSysmodule | 4 | 0 | 4 | 4 | 0 |
| libSceAppContent | 4 | 0 | 4 | 3 | 0 |
| libSceGameLiveStreaming | 4 | 0 | 4 | 2 | 0 |
| libSceScreenShot | 4 | 0 | 4 | 0 | 0 |
| libSceMouse | 4 | 0 | 4 | 4 | 0 |
| libSceSharePlay | 3 | 0 | 3 | 0 | 0 |
| libSceCommonDialog | 2 | 0 | 2 | 2 | 0 |
| libSceFontFt | 2 | 0 | 2 | 2 | 0 |
| libSceDiscMap | 2 | 0 | 2 | 1 | 0 |
| libSceVideoRecording | 1 | 0 | 1 | 0 | 0 |
| libSceLibcInternalExt | 1 | 0 | 1 | 1 | 0 |
| **Total** | **661** | **127** | **517** | **403** | **17** |

## Added for Catherine (114 imports)

| Source | Imports |
| --- | --- |
| MediEvil PC `runtime_extra.c` contracts | the SDK 5.x libc start-up calls (`_sceKernelSetThreadDtors`, `_sceKernelRtldThreadAtexit*`, `_sceKernelSetThreadAtexit*`, sanitizer queries, `sceKernelInternalMemoryGetModuleSegmentInfo`), `_nanosleep`, POSIX rwlock names, `scePthreadGetname`, VoiceQoS, offline Invitation/Signin/Commerce dialogs, ScreenShot, SharePlay, live streaming, video recording |
| Dragon's Crown Pro PC `runtime_content.c` | Sysmodule load/unload/is-loaded/internal, AppContent (offline: no add-ons, without Dragon's parameter profile) |
| Odin Sphere Leifthrasir PC patterns | NpScore, Matching2 and NpManager `A` variants (signed out), NetCtl result (never connected), ErrorDialog close, SaveData param/backup calls (no backups are kept), RFC 3339 time format |
| shadPS4 `videodec2` (860a47716) | libSceVideodec2 with MSYS2's FFmpeg (libavcodec H.264 and HEVC decoders, libswscale NV12 conversion): real decoding, NV12 output with picture info, in `gpu/shadps4/core/libraries/videodec` |
| shadPS4 semantics | Zlib (asynchronous inflate on one worker), POSIX semaphores (`sem_t` holds a pointer), Font file/instance/point/DPI/slant/scissor on the existing FreeType backend |
| Dragon's Crown Pro PC bootstrap | NpTrophy offline contract (contexts and handles exist, nothing is unlocked or stored) instead of Odin's local trophies |

## Trapped on purpose (17)

| Imports | Why |
| --- | --- |
| Rudp (16 of 20) | Linked but unreachable: its only user, `cvPS4RUdpSocketP2p`, is never constructed; online play uses a raw DGRAM_P2P socket (docs/ONLINE.md). `sceRudpInit`, `End`, `EnableInternalIOThread` and `SetEventHandler` are accepted so the library can start. |
| `sceVoiceQoSGetStatus` (1) | Its status semantics are not known; it is only reachable after a voice connection, which cannot exist offline. |

Regenerate the names with `python scripts/gen_import_names.py <prepared game> --aerolib <shadPS4 scripts/aerolib.inl>`;
`catherine_full_body.exe <boot.bin> --app0 <game> --cpu-only --check-imports` lists what the built runtime lacks.
