# Game patches

In-memory changes to the supported executable (CUSA14836 1.00, `eboot.bin` SHA-256 `715325ea…f96d`). The loader plans
them on the boot image as read and writes them after relocations, before guest code is protected and run
(`src/loader.c`). Every change is checked against the bytes it replaces, and every anchor must occur exactly once in the
image. A feature whose check fails, or whose bytes a relocation would rewrite, is left off and the log says why. Changes
are written as one set or not at all (`src/game_patch.c`). If that write fails, the game also sees the retail direct
memory size again. Offsets below are image offsets, equal to the executable's virtual addresses. `tools\test.ps1`
(`cfb-game-patch-tests`) runs every check on a synthetic image. The unsupported-build diagnostics count every pattern in
any executable they inspect (`launcher/build_diagnostics.cpp`, PRODUCTION LOCATORS).

## Render resolution (`src/render_resolution.c`)

The game's GFD engine takes its render size from a start-up settings block that the function at `0xe1770` copies with
`vmovups ymm0, [0x5acd60]` (`0xe17a0`). The block holds 0, 1920, 1080, 32, 30 (frame rate), 0, 1 GiB and 32 MiB. The
engine (`0x409fd0`) stores the size in its graphics globals (`0xba3e90 + 0x50/0x54`, aligned pitch at `+0x58`). From
that size it creates the display and draw surfaces, the depth buffer, `captureSurface`, `outlineSurface`, `GBuffer`,
`LBuffer` and the full-screen targets. The bright-pass and DOF buffers are half that size, and the bloom and star
buffers a quarter. It also uses that size for its VideoOut buffers (pitch aligned to 64) and its safe area.

| Change | Offset | Native | New |
| --- | --- | --- | --- |
| render width, height | `0x5acd64`, `0x5acd68` | 1920, 1080 | the preset |
| `reflectionMap` width, height (`mov edi/esi` before `call 0x413df0`) | `0x40a855`, `0x40a85a` | 1920, 1080 | the preset |
| GFD GPU heap (qword, read at `0x415c32` and `0x4024c3`) | `0x970158` | 2 GiB | 2 GiB + growth, above Native only |

**Coordinates.** Everything 2D reaches the GPU in pixels of a 1920x1080 screen:
- the cv2D layer (menus, text, panels, fades) normalizes by its logical size `0xb3cd30` and multiplies back by it
  (`0xbc150`);
- the logos are drawn at the literal `0, 0, 1920, 1080` (`0x387f10`);
- movies are drawn at the movie's own size, or the larger of that and the screen getters when full screen (`0x14e030`).

The 2D vertex shaders (in `GFDPS4PRESET.GSC`) read shader constants `0x10..0x1f` = (1.0, 0.5, w/2, h/2) and compute
`clip = pixel / half - 1`. The engine fills `w/2, h/2` from the bound render target's size: per frame at `0x40bb00`,
and at every target bind at `0x417df0` (called from `0x419e40` and `0x419ed0`, 50 sites). Above or below Native this
put the 1920x1080 layer into a 75% corner at 1440p, or past the edge at 720p. That was the cause of the off-centre
logos, the short movies and fades, and the misplaced text in gameplay testing.

The engine's screen getters `0x40cf00/0x40cf10` feed only 2D-space work:
- the full-screen quads `0x3bad60`, `0x3baeb0`, `0x3bb170`, `0x3bb340`;
- world-to-screen and back (`0x3bd650`, `0x3bd870`, `0x3bda90`), which the cv2D layer bounds against its logical size
  (`0xb70c0`);
- the lens flare (`0x3b99c0`) and the full-screen movie;
- debug text, the PS4 mouse cursor and the shader cache's `SCRWIDTH/SCRHEIGHT` text.

Their other callers are unused (`0x413ff0`, `0x414310`) or feed an unused safe area query (`0x40cf20` via `0x414790`).
Render targets, the hardware viewport (`0x40b990`, `0x472f20`) and VideoOut read the size directly and stay physical.
Post-processing draws a full-screen triangle with its own shader. The scissor is the whole target; the game's scissor
command (`0x3e0280`) is unreferenced.

| Change | Offset | Native | New |
| --- | --- | --- | --- |
| screen width, height getters | `0x40cf00`, `0x40cf10` | `mov eax, [graphics+0x50/0x54]` | `mov eax, 1920` / `1080` |
| frame 2D half size loads | `0x40bb65`, `0x40bb79` | `mov eax, [r12+0x50/0x54]` | `mov eax, 1920` / `1080` |
| target-bind screen size | `0x417df0` | the engine's routine | `jmp` to `cfb_ui_screen_size` |

`cfb_ui_screen_size` writes the same constants as the routine it replaces. A target of the render size takes the
1920x1080 canvas's half size; every other target keeps its own pixels. The pixel shaders' screen size and its
reciprocal (`0x360..0x36c`) stay the target's real size. The getter pair has an unused twin at `0x412790`; the locator
includes the safe area query after the real pair to tell them apart.

**Fixed-size buffers.**
- **`reflectionMap`** was created at 1920x1080 and rendered with the main depth buffer (`0x40c930`), which follows the
  render size. It now follows the render size too, which keeps the original invariant that the two sizes match.
- **Kept at their fixed sizes:** the tone-map chain (512 to 4), the 1x1 luminance buffers and the 3072x3072 shadow maps.
- **Shader pair 0x72** (loaded at `0x412a4d`) has 1/1920 and 1/1080 tap offsets as literals. They are kept, so that
  filter covers the same fraction of the screen at every size.

**Memory.** The engine allocates the GPU heap as `[0x970158]` bytes of write-combined direct memory. It gives its system
heap all direct memory less the GPU heap and 1 MiB. Above Native the heap grows by 160 bytes for every pixel above
1920x1080, in 2 MiB steps. That covers 16.75 full-size targets at 8 bytes a pixel, plus tile padding. The runtime's
direct memory grows by the same amount (`runtime_memory_set_direct_extra`), so the system heap keeps its retail size.

| Preset | Size | GPU heap |
| --- | --- | --- |
| Native | 1920x1080 | 2048 MiB (no change written) |
| 480p | 854x480 | 2048 MiB |
| 720p | 1280x720 | 2048 MiB |
| 1440p | 2560x1440 | 2296 MiB |
| 1800p | 3200x1800 | 2612 MiB |
| 4K | 3840x2160 | 2998 MiB |

**VideoOut.** The engine raises a 4K flag (`0xba3e90 + 0x60`, bit 4) when VideoOut reports a mode taller than 1080 lines.
It raises a Neo flag (bit 2) on a PS4 Pro. No read of either flag was found in the executable. The video core accepts any
buffer size whose pitch is at least its width. SMAA, FSR 1 and RCAS run on the game's picture at its new size. FSR 1
upscales only when the window is larger than that picture. The title readout shows the size of the picture the game
presents.

**Log.** The log names the requested and effective size, the changes applied or why a feature was left off. Temporarily
(`DEBUG_SAULO`), it also prints each distinct render target size once (at most 16), with its viewport and whether 2D
is drawn from the canvas, and each movie's decoded size when it changes.

**Needs testing in the running game:** every preset in the puzzles, the story scenes, movies, menus and fades. The
checks above are static. Likely places for a difference:
- a 2D draw that builds its positions from a render-sized target's own size rather than the getters;
- the reflections and the outline pass.

## Skip Intro (`src/skip_intro.c`)

The first title sequence (`0x387690`) does the following:
1. Loads `title/ATLUS_logo.dds` (`0x3878be`) and `title/cri_logo.dds` (`0x38792c`).
2. Shows each logo with `0x387f10`, called at `0x387970` and `0x3879ca`. Each call fades in, holds, fades out and returns
   with the screen black.
3. Starts loading `title/title_filter.GMD`.
4. Plays movie 150 (mov150) with `0x388120` (`0x387a31`).

The movie player returns 1 when the player skipped (`0x388596`) and 0 when the movie played to its end (`0x38848a`). On
0 the sequence goes to `0x387b43`: it resets the title menu cursors and waits for the title model. A return to the title
from the game takes the same path without logos or movie (the flag at `this + 0xac`).

With Skip Intro on:

| Change | Offset | Original | New |
| --- | --- | --- | --- |
| ATLUS logo | `0x387970` | `call 0x387f10` | 5-byte `nop` |
| CRI logo | `0x3879ca` | `call 0x387f10` | 5-byte `nop` |
| opening movie | `0x387a31` | `call 0x388120` (movie 150) | `xor eax, eax` + `nop` (played to its end) |

The logo textures still load and are released as before. The other call of the movie player is left alone: the attract
movie mov023 at `0x387cfd`, verified unchanged. Story and ending movies are played elsewhere and are not touched. Off is
the default: the sequence is then unchanged.

## Trophy notices

The game draws no trophy notice. It only calls `sceNpTrophyUnlockTrophy` and the unlock state, and
`sceNpTrophyShowTrophyList`, which this runtime answers with nothing. On PS4 the system software shows the popup. None of
the reference ports has an in-game notice. So the notice below is this PC version's own stand-in, and only it can show a
trophy: there is nothing to duplicate. **Trophy notifications** Off returns before any icon is read or anything is
queued; unlocking and saving are unchanged.

`sceNpTrophyUnlockTrophy` (`src/trophies`) queues one notice per trophy earned. A platinum follows the trophy that
completed the set. When the trophy list cannot be read the notice has no name or grade. The runtime hands each notice to
the video core on the unlocking thread (`cfbgpu_trophy_notice`), which returns at once. A thread of its own reads and
decodes the icon (`gpu/shim/cfb_trophy_toast.cpp`). The present thread records the icon upload into its own frame,
without waiting on the queue. It draws the notice on the foreground draw list, which takes no input or focus, for 5.75 s.
It frees the icon after the GPU is done with it, or at renderer teardown.

## Investigated and not implemented

- **Aspect ratios and ultrawide:** the camera's aspect is fixed at 16/9 in its constructor (`0x3bdd27`). The UI's
  logical size is also 16:9. A wider picture would need the camera, the 2D layer and the movie framing changed together.
- **Frame rates above 30:** the engine asks for 30 frames a second in the same settings block (`0x5acd70`), and the
  game's timers count frames.
- **Xbox button prompts:** the prompts are Atlus SPD sprite sheets (DXT5) inside obfuscated CPKs and APK/PAC packs. No
  Xbox art ships with the game. Replacing them needs a file overlay for those archives and new art for each sheet and
  language.
- **Asian menu buttons:** the system parameter for the confirm button (1000) is never read by the executable.
