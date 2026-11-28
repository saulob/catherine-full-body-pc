# Game patches

In-memory changes to the supported executable (CUSA14836 1.00, `eboot.bin` SHA-256 `715325ea…f96d`). The European
builds share its executable family (`launcher/game_profile.cpp`): their code and every site below are byte-identical,
which `cfb-build-compat-tests` checks on the real images. The loader plans
them on the boot image as read and writes them after relocations, before guest code is protected and run
(`src/loader.c`). Every change is checked against the bytes it replaces, and every anchor must occur exactly once in the
image. A feature whose check fails, or whose bytes a relocation would rewrite, is left off and the log says why. Changes
are written as one set or not at all (`src/game_patch.c`). If that write fails, the game also sees the retail direct
memory size again. Offsets below are image offsets, equal to the executable's virtual addresses. `tools\test.ps1`
(`cfb-game-patch-tests`) runs every check on a synthetic image. The unsupported-build diagnostics count every pattern in
any executable they inspect (`launcher/build_diagnostics.cpp`, PRODUCTION LOCATORS).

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

## Frame rate (`src/frame_timing.c`, `src/cfb_frame_rate.h`)

Every choice but 60 FPS (Experimental) keeps the original 30 FPS gameplay and only adds presents of the last finished
frame (`gpu/shim/cfb_frame_pacing.h`).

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

A faster game rate would therefore run the whole game faster. That is why 60 FPS gameplay is not offered.

**Presentation.** The vblank stays at 60 Hz, and the game's flips and events are unchanged. A flip completes only on a
vblank that is a multiple of `flip_rate + 1`, as in shadPS4. The game starts its next frame when its flip completes, so
this rule is guest timing. A host too slow for 33.3 ms frames therefore runs the game at 15 FPS (in slow motion), as
the guest paces it; the presentation shows every completed flip.

Above 30, the present thread shows the last finished frame again in the rest of each vblank interval, as in Alienation.
The repeats are spread evenly and capped at the display's refresh (480 a second when it is unknown). A repeat is
skipped while the swap thread is busy, and missed slots are dropped. A repeat never flips, signals a vblank or adds guest
GPU work.

The frame counter and the title show the game's flips, then the presents when they differ:
`FPS: 30.00 (presented 144.00)`. The log names the choice and the timing check at start, the pacing and each change of
the game's flip rate, and once a minute (and when the window closes) the game and presented rates and the vblank stalls.

| Check (read only) | Offset |
| --- | --- |
| start-up request of 30 FPS | `0xe17b6` |
| engine default 30 and its store | `0x40a058` |
| per-frame flip rate request | `0x40ce0c` |
| flip rate setter (30 -> 1) and its import stub | `0x4157a0` |
| game process step | `0xdff6e` |

## 60 FPS (Experimental) (`src/frame_timing.c`, `src/game_timing.c`)

One byte of the flip rate setter, `cmp esi, 30` at `0x4157a7` becomes `cmp esi, 31`, so the engine's 30 asks for flip
rate 0 and the whole original engine frame runs every 60 Hz vblank. Scripts, WaitFrame and every fiber run as the
game made them; only these values change, in groups planned on their own (all of them by default):

| Group | Change | Offset | Original | New |
| --- | --- | --- | --- | --- |
| step | app step: base, current, eased, target | `0xddd34`, `0xddd42`, `0xddd48` | 1/30 | 1/60 |
| easing | slow-motion easing gain | `0xddd4c` and the six resets (`0x2044fc`, `0x2cafe4`, `0x2cb3d2`, `0x2d9848`, `0x2dfd32`, `0x2fb29d`) | 0.1 a frame | 1 - sqrt(0.9) a frame |
| counter | play-time counter (`+0x7c`) | `0xde6bd` | `call` of the native-60 flag (`0x149540`, never set), so +2 | `mov al, 1`, so +1 |
| script-waits | flow-script `SYNC` | `0x33496f` | done when frames >= argument | done when frames >= 2 x argument |
| player-ticks (default) | the character update's action loop (`0x19e7f7`) | 14 bytes | run the action step `+0x240` times | on 30 Hz ticks only; between them the character stays busy, as during a step |
| player-actions (not default; excludes player-ticks) | action completion and motion length (`0x234e70`, `0x234f80`) | `0x234f39`, `0x23504a` | length x 30.0 | length x 60.0 (`0x629094`) |
| player-actions | 21 action windows on the counter `+0x17c` (`0x18ee6d`...`0x1a7308`) | their imm8 | `< N`, `> N`, `== N` | `< 2N`, `> 2N+1`, `== 2N` |
| script-timers | `SCR_TIME`, `GET_TIME`, `IFTIME_START` | `0xab5bb`/`0xab5d7`, `0xaba4b`/`0xaba67`, `0x129fde`/`0x12a00b` | act at frame 2, poll from 11 | 4, 22 |
| native-60 | event overlay fade (`0x805f0`) | `0x8061a`, `0x80627` | counter / 20 | counter / 40 (the table's native-60 value) |
| native-60 | per-frame spin step (`0xd2980`) | `0xd29bf` | speed x 1/30 a frame | speed x 1/60 (the table's native-60 value) |
| event-frames | event actor durations (`0xa1fe5`, `0xa22a9`, `0xa27d6`) | `je` after the flag call | doubled only with the native-60 flag | always doubled |
| event-frames | event actor sway (`0xa2cce`) | `0xa2cf5` | frames x 0.9 | frames x 0.45 (the table's native-60 value) |

The app object (`[0xb3cd28]`) holds the game's step: `+0x64` base, `+0x68` current, `+0x70`/`+0x74`/`+0x78` a
slow-motion easing; each frame `+0x6c += step` (`0xde9b3`). About 450 game sites subtract or add that step to their
timers and deadlines. The play-time counter `+0x7c` counts 60 Hz units: its readers copy it into save data
(`0x33b19`, `0x3328fd`) and keep its highest value (`0x335360`). The script VM (`0x3372f0`) counts the frames its
command has waited at `+0x214`; `SYNC` waits a number of them, while `SCR_TIME`, `GET_TIME` and `IFTIME_START` act once
at exactly 2 and then wait for a time-based fade, so a halved count would act twice and they are left alone. GFD
animation, the pad repeat (`0x3f12d0`), fades (`FADE_IN`, `FADE_SYNC` convert frames to seconds) and the logo and title
waits (`WaitFrame` then the frame's elapsed time, `0x3a9da0`) already use the elapsed time and are not changed. The
native-60 flag also halves motion multipliers that GFD already applies per elapsed time, so it is not set.

**Puzzle character actions.** Sessions 020 (60 FPS) and 021 (30 FPS) measured the character update `0x199310` and
the action step `0x19e9c0` once per engine frame for the one character of stage 1, floor 1: 60 and 30 a second. That
character is not the manager's `+0x88` object but another object of the same class whose player id (`+0xe0`) is 0;
both the probe and the Switch port of the game identify player 1 that way. The step does the frame-counted work (the
action counter, its windows, per-step movement and state changes); animation is real time. `player-ticks` runs the
step loop (`0x19e7c0`) on a 30 Hz tick decided once per engine frame, only when the character steps once an update
(`+0x240` = 1, set at `0x192bd6`), for every puzzle character; on the other frames the loop is skipped and the busy flag
set, which is what the Switch port does for its held states. The update itself, input, the exit routine `0x1b1850`
and everything drawn still run every frame. With player-ticks the counter keeps its original thresholds;
`player-actions`, the earlier alternative, doubles them instead, and the two are refused together.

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
known: the DEBUG_SAULO gameplay probe (`src/gameplay_probe.c`) measures it where it runs.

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
| player input hold repeat: 3 frames | `0x18ea14` | unchanged (50 ms instead of 100 ms) |
| the sheep patrol and the facing request the Switch port holds per tick | | not mapped to PS4 code |

`CFB_DEV_TIMING_GROUPS` (`all`, `none`, or names joined by `+`: `step`, `easing`, `counter`, `script-waits`,
`player-actions`, `script-timers`, `native-60`, `event-frames`, `player-ticks`; `default` is every group but
`player-actions`) narrows the groups for a test run; it is read once at
start-up and is not offered in the launcher. `CFB_DEV_GAMEPLAY_PROBE=1` adds the DEBUG_SAULO gameplay probe to a 30 FPS
run for comparison; 60 FPS (Experimental) always has it.

**Why the engine frame cannot be split.** The main loop (`0x414790`) runs, in order:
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

Before reusing a GPU context (`+0xe8` + index x `0xcbd8`), the flip waits until its label (`+0xcbc8`) reads
`0xdeadbeef` (`0x415950`). The render jobs flip only once `sceVideoOutIsFlipPending` is 0 (`0x415a10`). WaitFrame
(`0xdebf0`) waits for flag `0x10`, which the loop sets only around its yield.

## Engine probe (`src/engine_probe.c`)

Hang reports and the `DEBUG_SAULO Engine` line read the engine's own state without hooks: the frame count, flags, render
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
- **Gameplay above 30 FPS:** the game's logic advances one fixed step a frame (Frame rate, above). It runs in fibers
  that the engine loop resumes once a frame (`0x414b77`, `0x4315f0`), and in the process task (`0xdff50`). GFD's
  animation controller (`0x3ab620`) advances by the elapsed time or by its caller's step. Holding whole tasks or fibers
  to 30 Hz drops their drawing from the other frames (60 FPS (Experimental), above). Correct speed at 60 needs every
  authored frame counter, 1/30 step and per-frame filter held or rescaled per site, each as a verified detour, with the
  whole frame still running. None exists yet.
- **Xbox button prompts:** the prompts are Atlus SPD sprite sheets (DXT5) inside obfuscated CPKs and APK/PAC packs. No
  Xbox art ships with the game. Replacing them needs a file overlay for those archives and new art for each sheet and
  language.
- **Asian menu buttons:** the system parameter for the confirm button (1000) is never read by the executable.
