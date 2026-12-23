# Game patches

In-memory changes to the supported executable (CUSA14836 1.00, `eboot.bin` SHA-256 `715325ea…f96d`). The European
builds share its executable family (`launcher/game_profile.cpp`): their code and every site below are byte-identical,
which `cfb-build-compat-tests` checks on the real images. The loader plans
them on the boot image as read and writes them after relocations, before guest code is protected and run
(`src/loader.c`). Every change is checked against the bytes it replaces, and every anchor must occur exactly once in the
image. A feature whose check fails, or whose bytes a relocation would rewrite, is left off and the log says why. Changes
are written as one set or not at all (`src/game_patch.c`). If that write fails, the game also sees the retail direct
memory size again. Offsets below are image offsets, equal to the executable's virtual addresses. `tools\test.ps1`
(`cfb-game-patch-tests`, `cfb-exit-game-tests`) runs every check on a synthetic image. The unsupported-build diagnostics count every pattern in
any executable they inspect (`launcher/build_diagnostics.cpp`, PRODUCTION LOCATORS).

## Jaguar RSQRTPS/RCPPS results (`src/jaguar_recip.c`)

The game runs directly on the host processor. RSQRTPS and RCPPS return an approximation whose exact bits depend on the
processor: the PS4's Jaguar gives AMD's, Intel processors give others. The game's vector library (`0x432c30`-`0x43949e`)
refines these estimates with Newton steps, so the difference survives. On Intel, normalizing `(-1, 0, 0)` gives
`-0.99999994` (`0xbf7fffff`) instead of `-1.0`. The puzzle's pull end (`0x1a1557`) computes the hang cell as
`target + (int)(-direction)`, which truncates that to 0. Vincent then hangs from the empty cell he was pulled into
rather than the block, and drops one cell further out. Session 065 captured exactly that vector at `actor + 0x160` in all
four pulls.

On an Intel processor (`CPU estimates:` in the log), each of the 49 VEX RSQRTPS/RCPPS of the game jumps to a thunk:

- The thunk keeps the instruction, so the result is still the host's estimate.
- It then corrects each lane to the Jaguar result: XOR with a value selected by the source bits >> 11, from shadPS4's
  AMD tables (`src/jaguar_recip_tables.inc`, compacted: only the 12 mantissa bits, plus the exponent's parity for
  RSQRTPS, select an entry; zero, negative, infinite and NaN inputs keep the host result).
- It needs no AVX2.

| Item | Detail |
| --- | --- |
| Sites | Leaf functions without branches, register operands only |
| Change | The site and its neighbouring instructions (14 to 16 bytes, none RIP-relative and none a branch target) become `jmp [rip]` to the thunk. The thunk runs them around the corrected instruction and jumps back. |
| Relays | `0x436c87` and `0x436d37` have no such window. A 5-byte `jmp` reaches function padding (`0x436db1`, `0x437181`) that holds the long jump. |
| Thunk stack use | Only below the red zone. Every other register and the flags are unchanged. |
| Host check | At start the host's estimates of 1, 2, 3 and 0.5 are compared with Intel's and Jaguar's. A processor that already gives Jaguar's results is left unchanged. Unknown results are logged and left unchanged, which means that vector normalization may still differ from the PS4. |

`cfb-jaguar-recip-tests` runs every patched window on the host against the original instructions with the correction
applied. It also checks that the game's normalize returns exactly `-1.0` for session 065's pull directions.
`tools\test.ps1 -Unicorn` replays the real executable's normalize and pull end for those pulls, unpatched and patched.

Limitations:
- The tables are shadPS4's AMD results. Identity with the Jaguar of a real PS4 is not measured here. The evidence is
  that with them `(-1, 0, 0)` normalizes to exactly `-1.0` and the pull anchors on the pulled block.
- AMD hosts are assumed to match Jaguar, as in shadPS4.

## Render resolution (`src/render_resolution.c`)

The game's GFD engine takes its render size from a start-up settings block that the function at `0xe1770` copies with
`vmovups ymm0, [0x5acd60]` (`0xe17a0`). The block holds 0, 1920, 1080, 32, 30 (never read; see Frame rate), 0, 1 GiB and 32 MiB. The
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
(`UI:` lines), it also prints each distinct render target size once (at most 16), with its viewport and whether 2D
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

## Remove Cutscene Borders (`src/cutscene_borders.c`)

The bars of real-time cutscenes are two opaque black rectangles on the 1920x1080 UI canvas, drawn over the finished 16:9
picture. No viewport, scissor or projection belongs to them.

- The task `evtHelp` (`0x7f510`) slides them in and out by 0.1 a frame (amount at `0xb3b0e4`) and draws `131 x amount` at
  the top (`0x7f7da`) and `132 x amount` at the bottom (`0x7f810`).
- `0x804e0` keeps them up for a frame. The event scenes (`0x81da0`), the Nightmare landing events (`0x11c940`) and the
  puzzle script scenes (`0x2f15f0`) call it.
- The screen fade (`0xc76f0`) covers only the area between the bars.

The game leaves out the bars and fades the whole canvas when its game flag 4 is set. With the option on, both places
always take that path; the flag itself, which belongs to the game's scripts, is not touched:

| Change | Offset | Original | New |
| --- | --- | --- | --- |
| cutscene bars | `0x7f7a8` | `jne 0x7f815` | `jmp 0x7f815` |
| screen fade area | `0xc789f` | `je 0xc78ed` | 2-byte `nop` |

The two are planned together: without the second one, a fade would leave two bright strips. The slide's state, the skip
prompt, subtitles and fade colours and timing are unchanged, and a fade without bars draws the same rectangle as before.

`tools\test.ps1 -Cutscenes` runs the game's bar task and fade under Unicorn with the option off and on.

**Not covered:** movies with the bars in the video. Of the 147 movies, a keyframe scan found 2.35:1 bars in mov000 (opening
credits), mov025, mov029, mov037, mov329, mov430 to mov441, mov505, mov507 and mov516, and in several 608x464 ones from
mov303 to mov327. They are played as they are.

**Needs testing in the running game:** scenes were framed for the bars, so something at the top or bottom edge may be
visible that they used to hide.

## Exit Game (`src/exit_game.c`, `launcher/exit_game_art.cpp`)

The main menu (Golden Playhouse, Babel, Colosseum, Online Arena, Config) gets a sixth row, **Exit Game**, on the sixth
piano key. The game already has that key: the title scene model (`field/bg/f091_001.GMD`) holds keys `k00` to `k16`,
and `k00` carries the label plane `6`, the key animations 1 and 31, and the description message `MSG_06_00` of a cut
Upload / Download save data row. Nothing is added to the model; the plane's slot in the label atlas and the message are
filled.

**The menu.** The title task (`0x389220`) runs its menu with three routines, each given a table and a row count:
`0x38c9f0` (cursor, wrap-around, Confirm sound, description; returns the confirmed row), `0x38bf70` (colours each row's
label node black or pink by the table's name) and the dispatch at `0x38a1d0` (`call [table + row * 40 + 8]` with the
title object plus the row's offset; 0 keeps the menu). The table (`0x83b4d0`, 5 rows of 40 bytes, relative relocations on
the name and handler cells) holds per row: label node name (`"1"` to `"5"`), handler, offset (0), description message,
voice state, key animation and two key sounds.

| Row | Message | Voice state | Animation (+30 when selected) | Sounds |
| --- | --- | --- | --- | --- |
| 1 to 5 | 0, 13, 18, 19, 25 | 101, 102, 103, 26100, 104 | 6, 5, 4, 3, 2 | 3107 to 3111, 3333 to 3337 |
| 6 (Exit Game) | 26 | 104 (Config's, so moving between the two starts no other voice) | 1 | 3112, 3338 |

The animation of a row is its key's index plus one, so the sixth key (`k00`) is animation 1; the sounds count on from
the fifth key's. Nothing else indexes by the main menu's row: its other readers are the five handlers, which run only for
their own rows.

| Change | Offset | Original | New |
| --- | --- | --- | --- |
| table loads `lea r13, [rip + table]` | `0x389245`, `0x389fe1`, `0x38a0f9` (disp32 at +3) | `0x83b4d0` | `0xd49800` |
| row counts `mov ecx, 5` (`0x38bf70` at `0x389730`, `0x389cf5`, `0x389d1c`, `0x389edf`, `0x389fe8`; `0x38c9f0` at `0x38a117`; imm8 at +1) | | 5 | 6 |
| the Exit Game description (message 26) in the five message resources | `0x98e220` English, `0x98ff10` French, `0x991e10` Italian, `0x993bf0` German, `0x9959d0` Spanish | the Upload / Download text | the Exit Game text, its end mark, zeros to the old length |
| the six-row table (built after the relocations, from the relocated first five rows) | `0xd49800` (256 bytes) | zeros | rows 1 to 5, row 6 and `"6"` |

The `0xd49800` page tail lies past the executable's own memory (the data segment ends at `0xd497f0`); the loader maps
the segment to its page end (`0xd4a000`) and the boot image holds zeros there. Every site is checked against the bytes
it replaces (the three loads and six counts against their whole instruction sequence and call target; the table row by
row, each handler by its prologue; each message by its header, name, control words and the CRC32 of its text and end
mark), the three locators must occur once, the changes may not overlap each other or a relocation, and the table's tail
must be zero; otherwise the menu keeps its five rows (the log says why). The online hook accepts the table of either
size as the main menu (`cfb_exit_game_main_menu`).

**Description.** Each message resource (BMD, `0x12345678`, 39 messages) starts a message block at its offset table entry
plus `0x18`: name, control words `0xd841 0xd901 0x0001`, the UTF-16 text, `0x0000 0xd821`. The descriptions are one line;
the new text is shorter in every language: English "Exit the game and return to the desktop.", French "Quitter le jeu
et retourner au bureau.", Italian "Esci dal gioco e torna al desktop.", German "Spiel beenden und zum Desktop
zurückkehren.", Spanish "Salir del juego y volver al escritorio.". The French, Italian, German and Spanish wording is
the port's own and has not been reviewed by a native speaker.

**Label.** The lettering of all menus is one 1024 x 4096 DXT5 atlas (`titlemenu.dds`, the model's first texture, identical
layout in the English, French, German, Italian and Spanish models). The planes `1` to `6` map 764 x 153 pixel slots
(`v` 0, 152, 304, 450, 600 and 751 to 904); the sixth is empty in every language. At start
(`cfb_exit_game_art_install`, before the guest runs) the label is cut from the player's own menu atlases and set in
rows 752 to 895, columns 0 to 767 (whole 4x4 blocks, free in every language), then the model of the text language is
served through a file overlay of `data/Model.cpk` (changed entry appended past the archive's end, its table of contents
row pointed at it). The letters are connected pixels of alpha above 8 around a seed in the game's own words: E of "Easy",
x and i (with its dot) of "Remix", t of "Safety" (cut from the y it touches), G and "ame" of "New Game". They are set on
the baseline of the other labels, each placed against the ink before it. The label is in the text language the game uses
(not the voice language): Exit Game, Quitter le jeu, Esci dal gioco, Spiel beenden, Salir del juego. Those four are cut from the letters of
that language's own atlas by recipes of stretches of its menu words (`Piece` in `launcher/exit_game_art.cpp`): the pixels of rows
y0 to y1 whose column, `x` less 0.6 of the pixel's height above the word's baseline (the lettering's slant), lies in [from, to),
so a cut follows the strokes and keeps a word's own joins; fragments of neighbouring letters of 60 pixels or fewer are dropped.
The stretches are laid side by side in that sheared column, and the label keeps the baseline of the other labels unless a
descender or the text's width would leave the slot (rows 2 to 141, columns 12 to 751): it then moves up and, if that is not
enough, is scaled down in proportion. Letters the language's own atlas lacks come from another atlas of the same lettering: the
Italian E from the English `Easy` and the French j from the Spanish `Ajustes`; there is no capital Q in any atlas, so the
French Q is the lowercase q of `Classique`. `CFB_EXIT_GAME_PREVIEWS` names a folder where `cfb-exit-game-tests` writes
`label_E/F/I/G/S.bmp`.
Each entry is checked against its size and CRC32 first, the slot must be empty, nothing else of the atlas changes, and
nothing of the game's art is stored in this program. Any failure registers no overlay and keeps the five rows.

**Exit.** Confirm on the sixth row calls the row's handler on the guest's thread: it asks the video core for the window's
own close once (`cfbgpu_request_close`) and returns 0. The window's close button and Alt+F4 make the same request. The
window thread then waits at most 5 s for the game to finish saving (`runtime_savedata_pending`: a save is mounted, or
was written less than 1.5 s ago, since one save is several mounts in a row) and closes the window: the frame
summary, `Window closed by user`, leaving the online room and lobby, the clean-exit mark, the log, `_Exit(0)`. Nothing
else ends the process.

**Needs testing in the running game:** the key, label colours and animation of the sixth row (black and pink), the
character and camera on it, the description at the bottom right in every language, wrap-around from Golden Playhouse and
Exit Game, the Confirm sound, keyboard, Xbox and PlayStation controllers, Exit Game with and without Online play and
right after Config, and the log's end. Headless tests do not run the guest's menu code.

## Frame rate (`src/frame_timing.c`, `src/cfb_frame_rate.h`)

The choices are 30 FPS (Original, the default), 60, 90, 120, 144, 165 and 240 FPS, and Unlimited. 30 FPS runs the game
as made. Every other fixed rate runs the whole engine at that rate with the timing corrections of
the next section: every presented frame is one the game rendered, and gameplay keeps
its original speed. Unlimited is listed but unavailable: the corrections convert frame counts and need a fixed rate, so
Play refuses it and a loader given it runs the original 30 FPS and says so. Every rate above 30 needs executable memory
for its thunks, which only the Windows build allocates; elsewhere the game runs the original 30 FPS and the log names
the reason.

**The game's timing.**
- Start-up: the settings passed to the engine hold 30 FPS in the high half of `movabs rax, 0x0000001e04000000`
  (`0xe17b6`). The engine stores it at `0xd45740 + 0x2c`, or 30 when it is 0 (`0x40a058`). Its setter (`0x3a9dd0`) has no
  caller. The 30 in the block at `0x5acd70` is copied to `0xd45764`, which nothing reads.
- Each frame: the flip routine (`0x40cda0`) calls `0x4157a0` with that rate at `0x40ce0c`. It turns 30 into
  `sceVideoOutSetFlipRate` 1, 15 into 2 and anything else into 0, so the game flips on every second 60 Hz vblank.
- The main loop (`0x414790`) measures the elapsed time with `sceKernelGetProcessTime`. It stores it at `0xd45748` and
  passes it only to the engine's task manager (`0x3f22f0`).
- All game logic (puzzles, movement, scripts, menus) runs as processes stepped by one shared task (`0xdff50`). It calls
  each process's step (`[process + 0x150]`, `0xdff6e`) without the elapsed time: one fixed step a frame.
- Fixed-frame timing elsewhere: the frame wait `0xdebf0` (`WaitFrame`) and `seconds x 30.0` frame counts (110 sites,
  the logos at `0x387f10` among them). `GetDeltaTime` (`0x3a9da0`) has 7 callers in game code.

A faster engine rate without timing corrections advances frame-based gameplay faster.

**Presentation.** A flip completes only on a vblank that is a multiple of `flip_rate + 1`, as in shadPS4. The game
starts its next frame when its flip completes, so this rule is guest timing. A host too slow for 33.3 ms frames
therefore runs the original game at 15 FPS (in slow motion), as the guest paces it; the presentation shows every
completed flip. At 30 and 60 FPS the vblank is 60 Hz; above 60 it runs at the engine rate (flip rate 0), on absolute
deadlines that carry the remainder of each period, so 144 and 165 FPS keep their exact rate without drift. Nothing
repeats a frame: when the display or VSync cannot show every frame, a newer game frame replaces one still waiting to be
presented (above 60 FPS only) and the game keeps its rate and speed.

The frame counter and the title show the game's flips, then the presents when they differ:
`FPS: 120.00 (presented 60.00)`. The log names the choice and the timing check at start, the vblank, engine rate and
pacing and each change of the game's flip rate, and once a minute (and when the window closes) the game and presented
rates and the vblank stalls.

| Check (read only) | Offset |
| --- | --- |
| start-up request of 30 FPS | `0xe17b6` |
| engine default 30 and its store | `0x40a058` |
| per-frame flip rate request | `0x40ce0c` |
| flip rate setter (30 -> 1) and its import stub | `0x4157a0` |
| game process step | `0xdff6e` |

## Frame rates above 30 FPS (`src/frame_timing.c`, `src/game_timing.c`)

One byte of the flip rate setter, `cmp esi, 30` at `0x4157a7` becomes `cmp esi, 31`, so the engine's 30 asks for flip
rate 0 and the whole original engine frame runs on every vblank, at the chosen rate H (60 to 240). Scripts, WaitFrame
and every fiber run as the game made them; only these values change, in groups planned on their own (all of them by
default). A count of n frames at 30 FPS becomes the first frame at or after the same instant, ge(n) = ceil(n x H / 30),
and a `> n` check becomes gt(n) = ge(n + 1) - 1. At a whole multiple of 30 both land on the 30 FPS instant; at 144 and
165 FPS they land less than one engine frame after it, never before. Conversions that fit the original instruction
are written in place (the 60 FPS bytes are those of the approved 60 FPS sessions); the others jump to a thunk
(`CFB_TIMING_TICK_THUNK_BYTES`), and the fade, spin and sway factors are read from 32 bytes written after the image.

| Group | Change | Offset | Original | At H (60 FPS) |
| --- | --- | --- | --- | --- |
| step | app step: base, current, eased, target | `0xddd34`, `0xddd42`, `0xddd48` | 1/30 | 1/H (1/60) |
| easing | slow-motion easing gain | `0xddd4c` and the six resets (`0x2044fc`, `0x2cafe4`, `0x2cb3d2`, `0x2d9848`, `0x2dfd32`, `0x2fb29d`) | 0.1 a frame | 1 - 0.9^(30/H) a frame (1 - sqrt(0.9)) |
| counter | play-time counter (`+0x7c`) | `0xde6bd` | `call` of the native-60 flag (`0x149540`, never set), so +2 | 60 units a second: `mov al, 1` (+1) at 60, else a thunk carrying the remainder |
| script-waits | flow-script `SYNC` | `0x33496f` (in place) or `0x334961` (thunk) | done when frames >= argument | frames >= ge(argument) (2 x argument; also 3, 4, 5 and 8 x in place) |
| player-ticks (default) | the character update's action loop (`0x19e7f7`) | 14 bytes | run the action step `+0x240` times | on 30 Hz ticks only (engine frame s is a tick when s x 30 mod H < 30); between them the character stays busy, as during a step |
| input-repeat | held puzzle direction (`0x18ea18`) | one byte | repeat from count 3 | ge(3) (6) |
| player-ticks and input-repeat | Vincent's short direction release in puzzle stages (`0x18ea27`) | release check | counts 1–2 | the counts of 1–2 ticks (2–5) |
| player-ticks | puzzle PBD command dispatch (`0x2bf889`) | call-site guard | dispatch when eligible each engine frame | use the original waiting path between 30 Hz ticks |
| puzzle-frames (default) | block move step (`0x1c1a10`): counter `+0x1d0` against `(int)(10 / speed x 15)` | `0x1c1b16`, 14 bytes to a thunk | commit at N board updates | commit at ge(N) (2N), the easing fraction counter / ge(N) |
| puzzle-frames | stage timer (`+0x781d4`, `0x22a0f6`) | `0x22a11c`, 15 bytes to a thunk | fires at count > T | fires at count > gt(T) (2T + 1) |
| puzzle-frames | unsupported-block fall delays (`+0x78068`...`+0x78078`) | `0x22a2f6`, `0x22a350`, `0x22a3b0`, `0x22a410`, `0x22a470` | fall once the count was 24 (slot 4: 60) | gt(24), gt(60) (49, 121); a thunk past 127 |
| player-actions (60 FPS only, not default; excludes player-ticks) | action completion and motion length (`0x234e70`, `0x234f80`) | `0x234f39`, `0x23504a` | length x 30.0 | length x 60.0 (`0x629094`) |
| player-actions | 21 action windows on the counter `+0x17c` (`0x18ee6d`...`0x1a7308`) | their imm8 | `< N`, `> N`, `== N` | `< 2N`, `> 2N+1`, `== 2N` |
| script-timers | `SCR_TIME`, `GET_TIME`, `IFTIME_START` | `0xab5bb`/`0xab5d7`, `0xaba4b`/`0xaba67`, `0x129fde`/`0x12a00b` | act at frame 2, poll from 11 | ge(2), ge(11) (4, 22) |
| native-60 | event overlay fade (`0x805f0`) | `0x8061a`, `0x80627` | counter / 20 | counter / (20 x H / 30) (40, the table's native-60 value) |
| native-60 | per-frame spin step (`0xd2980`) | `0xd29bf` | speed x 1/30 a frame | speed x 1/H (1/60, the table's native-60 value) |
| event-frames | event actor durations (`0xa1fe5`, `0xa22a9`, `0xa27d6`) | `je` after the flag call | doubled only with the native-60 flag | ge(duration) (always doubled) |
| event-frames | event actor sway (`0xa2cce`) | `0xa2cf5` | frames x 0.9 | frames x 0.9 x 30 / H (0.45, the table's native-60 value) |
| menu-input (default) | menu game pad repeat (`0x169c20`): delay `[0x97014c]` 7, interval `[0x970150]` 3, one count a call | four sites, to a thunk | first repeat after 7 frames, then every 3 | counted in 1/(30 x H) s of measured frame time, the remainder kept: each repeat falls at its 30 FPS instant |
| tweens (default) | shared tween update (`0x80a40`, 11 callers: title, main menu, menus, cameras) | to a thunk | one step a call | one step on each 30 Hz tick; every frame answers that value moved toward the next step's by the time since the tick |
| ui-frames (default) | 105 frame-counted windows: dialog opening, closing, frames, input and auto close; Autoplay pulse, blink and banner; options cursor pulse, glow and fades; saving icon; cellphone effect; tutorial prompt; title intro and exit; puzzle trails; replay ticker and result; message pop; save screen intro, wait, fades, shake and fall; popup open, close and scale; gauge; banner; the ranking name entry's held up and down; the save list's highlight delay and the save slot's pulse delay; the option selector's and a panel's blinks; the game over panel's fades; an arcade fade; the motion trails' history; the title filter's and the cellphone pulse's start delays; a material colour fade; the game over panel's letters; the Rapunzel stage map's 34 frame-driven steps (state machine, sub-states, counters, scroll, walk and walk frames, trail, arrival, markers, fades, effects, sparkles, actor, component motion and particles, each behind the game's own pause test); the ranking windows' four open and close delays, their two background loops and the Coliseum ranking's start delay | the first 14 bytes of each window, to a thunk; a call inside a window is made from the thunk to its original target | one count a frame | counted on 30 Hz ticks; between them the stored state is drawn and any test of a count sees the original's value; on the Rapunzel map a frame between ticks takes the game's paused path, so its random draws, walk and effects follow the 30 Hz ticks; the Coliseum delay counts on the last frame before each tick, so it ends on the original's instant |
| tweens | shared widget tween (`0x10300`, 26 callers) | 17 bytes, to host code | one frame of the duration a call | the original runs on 30 Hz ticks; other frames write the same curve at the time since the tick, completion unchanged |
| tweens | 86 per-frame float steps of widgets and effects (cellphone, save and load, boxes, scrolling, sea particles, bounce, ranking reveal, title scene, event overlays, net sync icon, game over, puzzle spirits, countdown) | the `rip` displacement of each 8-byte instruction | a fixed step a frame | the step x the frame's time in 30 Hz updates, from a per-frame cell after the rate constants |
| tweens | 18 windows stepping by a field or register (box open and close, scroll, spring, slide, list rise and fall, particles, bounce, ranking entries, sea, save screen fades) | their windows, to a thunk | value +/- step a frame | the step scaled by the same frame time |
| tweens | widget frame counters: the base update (`0xf5`, `0x14b`) and six tests of a frames-in-state value | their windows, to a thunk | one count a frame, acting at one value | counted on 30 Hz ticks (entering a state counts at once); a test acts on its tick only |
| tweens | interface clock (`0x169c20`, the game pad module's entry, once an engine frame) | 17 bytes, to a thunk | - | advances the clock and the step cells |
| ui-frames | Autoplay panel slide in and out | `0x2f6e0d`, `0x2f70de` (load and step, 14 bytes, to a thunk) | 32 units an update, the last update the rest (16 from -400: 13 updates, 433.33 ms) | the same path by the frame's share of an update (its measured time x 30, at most one update), so every frame moves; the panel arrives within the clock's quarter-frame tolerance of the 13th update and the game's own clamp ends the slide |
| ui-frames | banner fade (`0xf123a`) | 14 bytes, to a thunk | 16 x its frame count | 16 x its frame count x 30 / H |

The app object (`[0xb3cd28]`) holds the game's step: `+0x64` base, `+0x68` current, `+0x70`/`+0x74`/`+0x78` a
slow-motion easing; each frame `+0x6c += step` (`0xde9b3`). About 450 game sites subtract or add that step to their
timers and deadlines. The play-time counter `+0x7c` counts 60 Hz units: its readers copy it into save data
(`0x33b19`, `0x3328fd`) and keep its highest value (`0x335360`). The script VM (`0x3372f0`) counts the frames its
command has waited at `+0x214`; `SYNC` waits a number of them, while `SCR_TIME`, `GET_TIME` and `IFTIME_START` act once
at exactly 2 and then wait for a time-based fade, so a halved count would act twice and they are left alone. GFD
animation, the framework pad repeat (`0x3f12d0`), fades (`FADE_IN`, `FADE_SYNC` convert frames to seconds) and the logo and title
waits (`WaitFrame` then the frame's elapsed time, `0x3a9da0`) already use the elapsed time and are not changed. The
native-60 flag also halves motion multipliers that GFD already applies per elapsed time, so it is not set.

**Puzzle character actions.** Sessions 020 (60 FPS) and 021 (30 FPS) measured the character update `0x199310` and
the action step `0x19e9c0` once per engine frame for the one character of stage 1, floor 1: 60 and 30 a second. That
character is not the manager's `+0x88` object but another object of the same class whose player id (`+0xe0`) is 0;
both the probe and the Switch port of the game identify player 1 that way. The step does the frame-counted work (the
action counter, its windows, per-step movement and state changes); animation is real time. `player-ticks` runs the
step loop (`0x19e7c0`) on a 30 Hz tick decided once per engine frame, only when the character steps once an update
(`+0x240` = 1, set at `0x192bd6`), for every puzzle character; on the other frames the loop is skipped and the busy flag
set. In a puzzle stage, Vincent's observed idle action (`1`, state `2/0`) with no pending command can run between ticks. This lets the game
decide whether he is busy before processing directional input. The Gameplay line counts those extra native idle passes.
The PBD command interpreter checks its queue and stage flags each frame. On an intermediate frame it can take its
existing waiting path before dispatching the next command. The Gameplay line reports dispatches and deferrals.
Walking, climbing, hanging and queued character actions keep the previous authored cadence. The update itself, input, the exit routine `0x1b1850`
and everything drawn still run every frame. With player-ticks the counter keeps its original thresholds;
`player-actions`, the earlier alternative, doubles them instead, and the two are refused together. The action gate
identifies an engine iteration by the native integer frame counter. During the fiber yield it uses the preceding
counter value, since the engine increments it before the yield. Both phases therefore use the same action decision
even when the accumulated floating-point clock rounds adjacent updates to the same value.

**Block moves and the board's frame counters.** The board update (`0x22a0c0`, once an engine frame) steps every
moving block through `0x1c1a10`: it adds one to the block's `+0x1d0`, eases the block's offset by that count over
`(int)(10.0 / speed x 15.0)` (`0x1b7c00`, or `0x1b7ba0` for ice) and, once the count reaches that total
(`0x1c1b67`), commits the move (`0x1c2e80`, applied by the board at `0x22aadc`): the destination cell, which the block
reserved as its secondary object when the move started (`0x1c3f60`), becomes its primary cell and the source is
cleared. Pulls, pushes and falls (speed 15.0) all go through it. At 60 updates a second the commit came after half the
time: Autoplay sessions 067 (30 FPS) and 068 (60 FPS) pull the same block, and 068 committed it at the eighth of the
player's 14 ticks (233 ms) where 067 committed it with the player's completion (467 ms), while the player's own pull
took 467 ms in both. puzzle-frames converts the total in the move step's own register, which the commit compare also
reads, so the commit, the source clearing and the easing fall at the 30 FPS instants (at 144 and 165 FPS within one
engine frame after them). The board's stage
timer (a stage time in seconds x 30, plus a difficulty bonus) and its unsupported-block fall delays count board
updates the same way and are kept at their 30 FPS times. The block wobble before a fall is timed on the game clock and
is not changed. Other frame counters of special blocks, enemies and bosses are not verified.

**Menus, dialogs and interface animation.** The interface keeps its own 30 Hz clock, advanced once each engine frame
from the frame's measured time (framework `+0x8`) by the first interface thunk that runs in it, so the menus keep 30
ticks a second as long as the engine reaches 30 FPS, whatever the selected rate; below 30 FPS it ticks once a frame, as
the original slows under 30 FPS, and a frame of over 0.25 s (a pause, a load, a stall) is one tick without catch-up.
A tick may come up to a quarter of an engine frame (4 ms at most) before its instant, so jittered frames keep an even
cadence. The game pad module (`0x169c20`) counts its repeat delay and interval in calls; menu-input counts them in the
measured time instead, so a short stick tilt moves one item and holding repeats after 233 ms and then every 100 ms for
the stick, the D-pad and the keyboard, which reach the same module. The shared tween (`0x80a40`) integrates one step a
call and its eased modes depend on the number of steps, so it still steps on 30 Hz ticks; each frame answers the
committed value moved toward the next step's (computed on a copy of the tween) by the time since the tick, so
transitions move every frame with the original's values at every tick and its end at the same instant. The answer
reaches 1.0 only once the committed value has, and the callers test the value against 1.0 only, so nothing they
trigger comes earlier. Frame-counted windows run on the ticks: a count read after its update ticks on the first frame
of each interval, one read only before it on the last (predicted from the frame's time, a missed prediction is taken
with the next tick, never twice in an interval). Where a test of a count runs before its update (the dialog and the
popup taking input), the frames between ticks test the stored count less one, so input opens at the original's
instant. A cyclic pulse restarted by an event starts on the next tick, as the original starts it on its next frame.
The banner fade's counter is incremented at an exit two paths share, with no window that fits, so its reader converts
frames to 30 Hz frames at the selected rate; below the rate that one fade slows with the frames. Counters checked and
left unchanged: `0x46195` (a voice sample index, one step per button press), `0x37c4` (written, never read),
`0x17a5c7`/`0x17a604` (a list cursor moved by input), `0x2b6289`/`0x2b6339` (a state index), `0x32ad47` (written,
never read in its module), `0x56bee` (the debug menu's cursor, moved by input). On the Rapunzel stage map the
process's own pause and resume (`0x129346`, `0x12939e`), the step `0x137624` already scaled by the step cells and the
tests whose blocks read the app step (`0x139325`..`0x139419`, `0x13fcac`..`0x13fdcb`) stay as they are. The Rapunzel
puzzle's title, begin, result and game over processes run on the app step, and its stages on the puzzle corrections.
Checked and left unchanged: `0x34e850` (a subtitle process whose only creator, `0x34e7a0`, nothing calls or refers to),
`0x49a850` (the movie player's playback statistics, measured times only) and the ranking screens' selection, which
reacts to button edges.

The puzzle characters (Vincent, the other climbers
and the sheep share `pzlCharacterGame`; their update `0x199310` runs the action step `0x19e9c0` `+0x240` times a frame)
count each action in frames: `0x195230` adds one to `+0x17c` every update, and `0x234e70` ends the action when the counter
reaches the motion's length in seconds x 30. Walking, climbing, shimmying, hanging, pulling up, pushing and pulling
blocks all end when that count is reached, while their animation plays by elapsed time. At 60 updates a second each
action ended halfway through its animation and the next one started. The counter now counts 60 Hz frames: every
threshold is doubled by its comparison (`< N` to `< 2N`, `> N` to `> 2N+1`, `== N` to `== 2N`, so an event that fired on
one 30 Hz frame fires on one 60 Hz frame at the same time) and the length scale becomes 60.0. The counter's readers are
only these comparisons and `0x234e70`; nothing converts it to a position. Session 018 still played too fast with this
group on, and its vblank sampler never saw a completed action, so whether this path moves the controlled Vincent is not
known: the gameplay probe (`src/gameplay_probe.c`) measures it where it runs.

Animation does follow real time: the task manager passes the frame's measured time (`0x3a9ab0`, framework `+0x8`) to
the scene update (`0x3a99f0` -> `0x3e3230`, times the scene's scale `+0x148`, set only to constants), which reaches every
model's animation (`0x3d1570` -> `0x3d1620` -> `0x39cea0`, time += dt x the track's speed `+0x18`). The event actor
(`0xa2910`) advances its animation with the same frame time (`0xa2f68`).

The native-60 flag (`0xb3f880`, getter `0x149540`, no setter) is read at 13 places: the play counter (`0xde6bd`, the
counter group), the event overlay fade (`0x80609`) and a per-frame spin step (`0xd29b5`) (the native-60 group), and
ten places in the event actor (`0xa13c0`, `0xa2910`). Four of those count frames: `+0x3c` gains one an update
(`0xa1a6b`) until the duration `+0x40` that three of them double, and the sway phase is `+0x3c` x 0.9 or 0.45; they are
the event-frames group. The other six halve the motion speed passed to the animation request (`0xc2eb0`, `0x3d5bd0`),
whose time already advances by the frame's real time, so they stay off.

| Inventory | Where | State |
| --- | --- | --- |
| app step consumers (about 450), enemy and boss timers on the eased step (`0x20xxxx`-`0x21xxxx`), boss durations seeded with 1/30 and 1/15 s (`0x213d1c`, `0x2192ef`, counted down by the step at `0x219a8c`) | | step group |
| puzzle character actions, all characters of `pzlCharacterGame` | `0x18ed30`, `0x1948a0`, `0x194b70`, `0x19e9c0`, `0x1a6430` | player-actions group |
| cubes (`pzlCube*`, `0x1b4000`-`0x1d3000`): 34 reads of the game clock, no frame-counted threshold found | | step group (not traced further) |
| character counters `+0x5d0`, `+0x5d4` (trophy counts), `+0x87c`/`+0x880`, `+0x893c` | `0x1a4ac8`, `0x1a3fb4`, `0x19fd24`, `0x18ee0c` | not frame timers as far as traced; unchanged |
| script commands acting at frame 2 (`CALL_*`, `MSG`, `NEXT_DAY`, `ADD_TIMESTAMP`...) | 17 handlers | unchanged: a 33 ms earlier start |
| `MSG_SYNC`, `PZL_SET_SUBMAP`, `RPZL_GET_RANK_IN` | frame 0 only | unchanged (no time) |
| native-60 motion speed branches of the event actor | `0xa165d`, `0xa16bf`, `0xa20aa`, `0xa22ed`, `0xa234e`, `0xa2b29` | unchanged (animation already in real time) |
| short-release check on the held-input counter | `0x18ea2c` | input-repeat group |
| the sheep patrol and the facing request the Switch port holds per tick | | not mapped to PS4 code |

`CFB_DEV_TIMING_GROUPS` (`all`, `none`, or names joined by `+`: `step`, `easing`, `counter`, `script-waits`,
`player-actions`, `script-timers`, `native-60`, `event-frames`, `player-ticks`, `input-repeat`, `puzzle-frames`, `menu-input`, `tweens`, `ui-frames`; `default` is every group but
`player-actions`) narrows the groups for a test run. The Timing, Phases, Gameplay and VideoOut lines use ten-second
windows at every rate. Phases reports engine elapsed time and counts task updates, process dispatches,
render preparation, scene draws, animation evaluations and final render worker jobs. The worker count measures native
CPU jobs. VideoOut reports processed graphics submissions, completed flips and presentations.
The original 30 FPS mode also samples morph writes and overlapping guest vertex or shader-buffer bindings.
`Native context` logs show the context label and a completed Vulkan submission tick covering it, plus any index
range from the same recorded draw. The size near the morph pointer is the written extent. A zero vertex range
means the probe did not correlate the write with a recorded binding in that sample.

### Timing validation

Normal exit writes a `TIMING VALIDATION` section to the game log. It includes guest flips carrying a frame,
successful swapchain presentations, repeated presentations, effective VSync, display refresh, median/p95/p99
frame times, VBlank stalls and GPU source-copy retirements. The rates span the session and frame-time percentiles
use the most recent 4,096 intervals. The stage line measures the last observed puzzle.

The story-puzzle probe measures one-cell travel and one-block elevation changes at the verified actor tick and grid
commit boundaries on stage 1, floor 1. It uses the actor passed to the step function. It excludes idle periods,
missing steps, interrupted actions and inconsistent grid changes. The sample can include animation advancement
when the active track and clip remain identifiable through the measured interval. In any puzzle stage, player 1's
authored states are timed from the action step reporting their first tick to the step that leaves them: pushing
(`5/0`), pulling (`b/0`), pulling into a hang (`c1/40000000`), hanging movement (`4081` and `8081`) and climbing up
from a ledge (`281`), each with its ticks, rendered frames and displacement. A skipped tick, a changed action, a
pause or a gap rejects the sample. Each push and pull also times its block, as **Block movement (reservation to
commit)**: from the step that sees the destination cell reserved by the block (flag 2, the block as secondary object)
to the step that sees the block as the destination's primary object, in player ticks. The Gameplay line counts where
that commit fell against the player's action: at its completion (as at 30 FPS), before it (premature), or after it,
and whether the source cell was cleared by then, so a premature commit shows even when the player's own timing
passes. Falling, landing, releasing a ledge, other movement variants, block falls and collapse, enemies,
bosses, event duration, the puzzle timer and camera timing still need runtime evidence. The script probes time SYNC, SCR_TIME, GET_TIME and IFTIME_START from their
first waiting call through completion. Script VM frames count waiting yields. The engine elapsed time, app game
clock, play counter and command waits are reported independently.

The interface probe observes, at any rate and always on, the pad module, the dialog and the Autoplay panel where the
game holds them in `r15`, the options fade, the options cursor pulse and glow, the title intro and exit, the puzzle
tutorial prompt, the saving icon, the popup opening, the save and load list's rows and the walk between two stages of
the Rapunzel stage map (at a higher rate inside their frame gates), and the tween before each update it commits with
the call site it came from. A save or load row is
timed from leaving a resting state to reaching the next one, one baseline per moving state, with the y it is drawn
at. Each element is measured on the property the game
draws: scale, alpha, offset, lit state or progress. A cycle records its period, the share of it spent rising (duty) and
the drawn range; a span records its duration, its curve and its first and last drawn values. Menu input reads the
game's own combined pad state: a direction's press starts a sequence and each repeat bit is one step, so the initial
repeat (7 ticks, 233.33 ms) and the interval (3 ticks, 100 ms) are kept per device. A step belongs to the D-pad, the
analog stick or the keyboard only when the game's button word agrees with the physical source the pad module recorded
(D-pad buttons, the stick past a quarter of its travel, or keys); otherwise, as with scripted input, it is
unattributed. Each press is classified as short (released before its first repeat is due) or held, with its duration,
the repeats due since the held buttons last changed against those the game produced (a missing one is a missed repeat,
one more than an update early is premature) and direction changes. An observation gap of over 0.25 s invalidates the
sample.

**Screens.** The probe names the screen from the game's task list (options, save and load, yes/no and list boxes, the
shown pause menu, game over, the puzzle menu, results and rankings), from the title menu routine's table (main menu,
mode select, online menu), from the title intro and exit, and from the Online play screen tracking (loading, saving,
story, Babel, Colosseum, versus, preparing, room). That tracking's hooks are installed for the probe with Online play
off too; nothing online runs then.

**Cursor.** A direction step is a move only when the screen's own selection changes. Readable selections: the title
menus (a press wraps, a held repeat stops at the ends), options (a ring over the rows shown; a hidden record shortens
it), the shown pause menu (four or five rows by the mode, two choices in its confirmations), list boxes (a ring, D-pad
only), yes/no boxes (the enabled choices), save and load (rows and pages, no wrap), the ranking name entry, and the
game's generic cursor (puzzle menu, Rapunzel title, game over). A step without a move is legitimately blocked (list
limit, screen change, busy menu, unused direction) or unexplained; when the limit or the state that would block it
cannot be read, it is `UNVERIFIED`, never a limit. Two moves for one step, the wrong direction and a jump are defects.
A held direction that changes a selection without a step (the ranking name entry) counts separately, and a second
change within one tick is a defect. The system sound routine (`0x33b470`, which some menus call directly) gives the
cursor sound of each step, to report a move without its sound and a sound without a move. Results and the puzzle and
Colosseum rankings have no readable selection: their steps are reported as `movement UNVERIFIED`, with or without the
sound.

**Screen changes** are timed from the confirm or cancel press to the arrived screen once it holds for 3 ticks, one
baseline for each origin and destination. A change without a press is listed with its duration and is not compared:
only the tasks change, so an animation cannot be told apart from disk or shader time. A change through a load, or of
over 5 s, is no sample; the report gives the time from the loading screen to the arrival. The tween, fade, dialog opening and closing and popup samples are also kept by the screens
they ran on. Updates the game skips in the middle of an animation (a suspended panel) leave its duration and are
reported; an animation suspended for at least as long as it was active is rejected, and updates that ran without moving
it stay in the duration, so a stall still reads slow. The dialog's automatic close counter (`+0x174`) is used by the
game only in dialog type `0x30`; in other types the field is never written and is not measured.

The final report lists them by name in five sections, `MENU INPUT VALIDATION`, `MENU ANIMATION VALIDATION`,
`DIALOG TIMING VALIDATION`, `PUZZLE ICON TIMING VALIDATION` and `RAPUNZEL MAP TIMING VALIDATION` (the walk between two
stages: 69 updates, 2300 ms), followed by `MENU NAVIGATION` (the current screen and selection, the screens entered, each screen's submenu and latest selection change,
each screen's steps, moves and blocked steps by device, and each screen change with its duration and cursor), each
line of the first five with the 30 FPS original, the current
median, the difference and speed, the samples, FPS, ticks, frequency, duty and drawn range, and a result: `BASELINE
SAMPLE`, `PASS`, `FAST`, `SLOW`, `MISMATCH` (same duration, different drawn shape or update count), `INSUFFICIENT
DATA` (one or two samples are a preliminary observation; a 30 FPS baseline of fewer than three is reported as such)
or, for an entry without a comparison, what the session showed of it: `NOT EXERCISED`, `OBSERVED WITHOUT COMPLETE
SAMPLES`, `REJECTED SAMPLES`, `INSTRUMENTATION FAILURE` (its reads failed), `INSUFFICIENT DATA` (for menu input, such
as "28 short presses, 0 held presses eligible for repeat") or `REPEAT DEFECT` (a missed or premature repeat above 30
FPS; at 30 FPS it is the telemetry's failure). Ticks are 30 Hz updates, reported apart from engine frames. `FAST`,
`SLOW`, `MISMATCH` and `REPEAT DEFECT` are confirmed regressions in the overall result, and an `Interface coverage` line
counts the entries approved, not exercised, observed without complete samples, with an insufficient baseline,
preliminary, rejected, failed and defective. Every 10 s the periodic report adds an `Interface` line (30 Hz ticks
against engine frames, stalls, tween updates, frame counters run and held, widget tween updates, step cell updates a
second, widget tweens completed with their measured time against their 30 Hz length, and the gated sites of the
interface, the Rapunzel map and the rankings run and held a second with the rate each site ran at, 30 Hz when the gates
hold, samples), one `Interface
telemetry` line per active element (samples, last period or duration, observer calls, visual changes, logical updates
a second and a tick, duplicate logical updates, which are logical updates repeated within one tick, and the drawn
range) and a `Menu navigation` line (screen, presses, repeats, cursor moves, menu sounds and extra passes of the pad module).
Interface elements without an observer, such as the puzzle trail and the gauges, are not named in the report.

Select **30 FPS (Original)** and play about 20–30 seconds on the first story puzzle. Use the same
difficulty on both runs. Walk left and right on flat blocks several times, climb at least three similar ledges
from the same direction, and try pushing, pulling and a short drop if the board allows it. Exit normally and
repeat the sequence at another frame rate. The baseline lives in the user's
local `timing-baseline-<build>.txt`. Comparisons require at least three matching samples per run and baseline,
with tolerance for a 30 Hz tick and observed variability. Unknown and unobserved actions remain `UNVERIFIED`.
Version 5 of the baseline format adds the drawn shape of each interface sample; a version 4 file is still read, and
its interface groups from the earlier telemetry are dropped. The entries whose measurement was revised since (menu
input, the Autoplay slides, the dialog's automatic close and the entries kept by screen) carry their own revision, so only their stored groups are
dropped (the next 30 FPS capture rewrites the file as version 5,
keeping the gameplay groups). Both record a gameplay identifier: `ps4-estimates.r1` when the game's RSQRTPS/RCPPS
give the PS4's results (the processor's own or the Jaguar correction). Earlier formats and other identifiers are
`incompatible`, and a session without the PS4's results (`host-estimates`) never updates the baseline; the report
names the identifier and why a capture was withheld. The baseline measures timing. Puzzle mechanics need their own
runtime evidence.

`scripts/timing_baseline_import.py <session .log> <user folder> --condition 0|1` adds the authored phases of an
earlier 30 FPS session's `PUZZLE CAPTURE` to the baseline, measured from its per-step timestamps exactly as the
probe measures them; walking and climbing samples come only from a 30 FPS session itself. The capture does not
record the alternate gameplay condition, so it is given explicitly. A baseline of another format or identifier is
replaced only with `--replace`. Block movement samples come from captures whose block and destination cells were
read.

`scripts/timing_baseline_import.py --compare <30 FPS reference .log> <session .log>` compares two captures of the same
Autoplay route episode by episode, from each episode's pull or push tick: action, tick, state, grid, target and block
cells and their occupancy flags, elapsed time, and the player's and the block's push or pull timing. It prints the
first divergence of each episode and exits 1 on any finding.

On USA 1.00, each pull (and the first push) starts a bounded `PUZZLE CAPTURE` episode: the 12 action steps
before it, up to 90 after it, every action start in between, and a snapshot of the actor and the 3x5x3 board
cells around it at the start and at the next action change. The newest six pulls and pushes are kept in memory; when full, the oldest one without an anomaly (event overflow, a block
that moved out of step, a window cut short) is dropped first, and the header counts what was dropped. The first sixteen
episodes are also written to the log as they complete. Cells are read from the board the native support check uses, at the address its cell
lookup (`0x228310`) gives: the board is a ring on every axis (x and z by 16, y by 48), so a coordinate past an edge
is the cell the game itself reads. An unreadable cell or a missing board is reported as such, never as empty. The capture leaves support
selection and the final rendered position unverified.

The capture lives in the session log itself; no file is written beside it. A `PUZZLE CAPTURE START` line names the
build, image base, layout and engine rate. Each episode is written as an `episode` section once it completes, at the
next periodic report. At a normal exit, after `TIMING VALIDATION`, a `final` section holds the whole capture. A hang
writes a `hang` section before any thread is suspended, and a crash writes a `crash` note without allocating,
compressing or locking. Each section is delimited by `=== CFB PUZZLE CAPTURE BEGIN | <kind> <n> | format 1 ===` and an
END line that holds the CRC-32 of its readable text. Its `PUZZLE PAYLOAD` line and the `PUZZLE DATA` lines after it
encode, losslessly, the exact bytes of the former `.puzzle.txt` and `.puzzle.bin`. The encoding is zlib, then base64
in 96-character lines, with the sizes and the CRC-32 given on the `PUZZLE PAYLOAD` line.

`scripts/puzzle_capture.py --verify <log>` checks every section. `--extract <log> <folder>` writes the two legacy
files into a new folder and never overwrites. The importer and the session regression read both the embedded form and
the side files of older sessions (067 to 074), and leave those logs unchanged.

**Simulation and rendering boundaries.** The main loop (`0x414790`) runs, in order:
1. the task manager's update phase (`0x3a9ab0` -> `0x3f22f0`, each task's `+0x30`), unless paused;
2. the app callback (`0xde8e0` -> `0xde6b0`);
3. render (`0x3a9ad0`): each task's render callback (`0x3f28b0`, `+0x38`), then the frame's draw lists;
4. the frame count (`+0xc`) and the fiber yield (`0x4315f0`), which resumes every script fiber and the app fiber
   (`0x414760` -> `0x401130`) once.

The draw lists (`0xd45740 + 0x118`, 64-byte list heads) and the frame heap (`+0x48`) are double-buffered by the render
buffer index `+0x154`. Render draws the current buffer, toggles the index and resets the new buffer's heap (`0x40b020`).
The lists are rebuilt from nothing every frame. Game process tasks have their step as their update (`0xdff50`), and only
two of their four constructors give them a render callback (`0xe0060`). Script fibers run after render and fill the next
frame's lists. Holding any of these on some frames leaves their drawing out of those frames, which then alternate. The
Switch port of this game holds individual counters instead, every frame still running whole.

The render routine submits list work through `0x402160`. In one of those jobs, `0x430e10` changes the list head and
node links, and `0x431190` relinks nodes in draw order. An extra render pass would need verified ownership of those
nodes and scratch memory throughout GPU submission. The animation evaluator (`0x39cea0`) advances live track time.
Sampling an extra pose through that evaluator requires restoring its state before the next gameplay update.

Before reusing a GPU context (`+0xe8` + index x `0xcbd8`), the flip waits until its label (`+0xcbc8`) reads
`0xdeadbeef` (`0x415950`). The render jobs flip only once `sceVideoOutIsFlipPending` is 0 (`0x415a10`). WaitFrame
(`0xdebf0`) waits for flag `0x10`, which the loop sets only around its yield.

### High refresh validation

`tools\test.ps1 -HighRefresh -Jobs 2` builds only the out-of-date test targets and validates 30, 60, 90, 120, 144, 165 and 240 FPS without the game: the native timing, patch-safety and frame pacing tests, the Unicorn run of the original and production instructions at equal elapsed time (game clock, slow motion, play counter over 10 s and from every reachable phase, SYNC, event frame checks and durations, held repeat, callee-saved registers, RSP and call alignment against the original, block moves, stage timer, unsupported-block delays, the menu pad repeat for short and held stick and D-pad input, the dialog's input instant, every tween mode against the original's curve with its interpolated frames, the interface counters, the interface clock with steady, jittered, 40 FPS, 20 FPS and stalled frames, every register across its host call, the uncorrected instructions, which must fail, and the earlier stepped tween, frame-counted ticks and early dialog input, which the checks must reject), and the regression of the approved sessions (30, 60 and 90 FPS actions, ticks, cells and block commit timing; a premature commit is rejected) against `tests\fixtures\timing_sessions.json`. The matrix and the failed, skipped, unsupported and runtime-only sections are printed at the end. A missing input, a stale binary or a skipped check is reported as incomplete, never as a pass. Unlimited stays unavailable and is checked as refused. Each run keeps the full output of every test under `build\logs\high-refresh\run_NNN`, and a failed test's output is also printed.

Gameplay stays at its original speed only while the host sustains the rate. The player clock follows real time; block moves, waits, events and the stage timer count engine frames. When frames take over 15% longer than the rate for a sustained period the 30 Hz ticks follow the frames instead, so the player and the board stay together at a lower speed, and the Frame rate report states the speed. Flips land on vblanks, so a host just under the rate runs at half of it. Only the USA 1.00 executable has timing sites; the EU builds run at 30 FPS. Real GPU throughput, monitor output and visuals are tested by hand.

**Known limitation:** a host that cannot sustain the selected rate slows the game. The engine itself runs at the selected rate with converted frame counts, so missed frames are lost game time; the reference port that avoids this keeps its simulation at the original tick and drops only extra rendered frames, which this engine does not allow without a redesign. The validation reports it as a limitation, never as a timing pass.

## Engine probe (`src/engine_probe.c`)

Hang reports and the `Engine` line read the engine's own state without hooks: the frame count, flags, render
buffer, frame heap, both GPU contexts' labels, the three job queues (`0xba3c70`: read `+0x54`, write `+0x58`, capacity
`+0x50`) and the fiber list (`0xba3e90 + 0x6e8`, next `+0x128`). Ten patterns verify every offset it reads. Without them
the reports keep the thread stacks only. The watchdog also writes a report when the frame count stays the same for 5 s
while the vblank runs.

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
- **Native rendering above 60 FPS:** the engine resumes the fibers once per frame (`0x414b77`, `0x4315f0`), and its
  process task (`0xdff50`) also advances gameplay. GFD's animation controller (`0x3ab620`) uses elapsed time or its
  caller's step. Holding whole tasks or fibers to 30 Hz drops their drawing from the intervening frames. Correct
  native high-refresh rendering requires verified timing for the remaining frame-based logic or a render path that can
  draw a new scene without advancing that logic.
- **Xbox button prompts:** the prompts are Atlus SPD sprite sheets (DXT5) inside obfuscated CPKs and APK/PAC packs. No
  Xbox art ships with the game. Replacing them needs a file overlay for those archives and new art for each sheet and
  language.
- **Asian menu buttons:** the system parameter for the confirm button (1000) is never read by the executable.
