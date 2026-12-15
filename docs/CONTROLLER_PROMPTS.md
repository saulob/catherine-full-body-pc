# Controller prompts

Controls, **Controller prompts**: `controller_prompts = auto | xbox | playstation` in `cfb.ini`, Automatic by default
(a missing or invalid value is Automatic). The choice is presentation only: bindings are untouched.

| Requested | Controller at game start | Prompts |
| --- | --- | --- |
| Automatic | Xbox, generic, none | Xbox |
| Automatic | DualShock 3/4, DualSense | PlayStation |
| Xbox / PlayStation | any | as requested |

Automatic follows the controller that plays Player 1 (Controller Assignment), else the first connected SDL gamepad.
Prompts are independent of **Nintendo Controls** (`nintendo_controls = 1` in `cfb.ini`, Off by default), which trades
the positions of Cross with Circle and Square with Triangle for every controller: with Xbox prompts and Nintendo
Controls On the prompts name the buttons of a Nintendo controller (confirm is **A**, east). There are no Nintendo
prompts: they need Switch Pro artwork under a compatible licence and a regenerated pack checked in the game.

The game loads its textures and messages once, so the style is chosen at start and kept
for the session; a controller change applies at the next start. Prompts show the default layout: with custom
bindings in `cfb.ini` the log says so and the Xbox art still names the default buttons. View is the Touchpad button
(`pad_touchpad = back`); Share has no host binding and is never named.

## Where the PlayStation prompts are

All in the CRI CPK archives (`data/Base.cpk`, `Puzzle.cpk`, `keyfree.cpk`; plain TOC, no TOC/file CRC, ITOC or ETOC,
entries CRILAYLA-compressed, 2048-byte alignment). Containers inside them:

- **SPR0 sprite sheets** (`.spd`): a texture table (0x30-byte entries, each an embedded DDS) and a sprite table
  (0xA0-byte entries: texture id, rectangle at +0x20, Shift-JIS name at +0x70). Textures are linear DXT5 (BC3), one mip
  level, straight alpha.
- **PAC** (`panel.pac`, `rpzl_panel.pac`): 252-byte name, u32 size, 64-byte aligned, uncompressed members.
- **APK** (`title/setting.APK`, `makaimura.APK`): 0xB0-byte entries (size at +0x80, offset at +0x98), members packed
  without padding, each a **ZZZ1** stream (64 KiB zlib chunks behind a chunk table).
- **Messages** (`.bmd`, and `.bf` scripts with a message section): UTF-16LE with 0xD8xx-0xDBxx control codes; button
  names are words highlighted with colour code `D901 0004`. No inline icon glyphs exist; the font (`font0.fnt`) has no
  button glyphs.

Resources (English names; French, German, Italian and Spanish copies are `F_`/`G_`/`I_`/`S_` files, `_F` folders or
`F/` folders, and are all handled):

| Resource | What changes |
| --- | --- |
| `tuto_image/image045, 048, 051, 055.dds` (1024², DXT5) | The DualShock 4 of the puzzle tutorials (D-pad, L1/Undo, right stick, R1/Autoplay) redrawn whole as the Xbox Series X controller with D-pad, LB, right stick and RB lit |
| `puzzle/panel/pzl_2d01/02/03`, `babel_pzl_2d01`, `RAPUNZEL_01` (standalone and inside `panel.pac`, `rpzl_panel.pac`) | Puzzle HUD: face buttons, Autoplay (RB Start), Undo (LB), Menu (Stop, MENU), touchpad (View), Grab and item prompts |
| `keyfree/kfsprite/cath_main01/02`, `skillmemo_01` | Bar (Stray Sheep) and techniques: face buttons in all states (normal, disabled, mail highlight, the sprites named after Xbox 360 that draw PlayStation shapes), Menu |
| `cellphone/cellphone.APK > catherine_keitai01` | Phone and mail help: face buttons (named in hiragana and after Xbox 360) |
| `config/config_03`, `voice_01` | Options: face buttons, LB and RB category labels (`Ｌ1` is named with a full-width L) |
| `event/event_skiphelp02` (English), `event_F/G/I/S/event_skiphelp02` | Event and movie pause: the face buttons beside Pause, Chapter Skip, Subtitles and the movie player's Resume and Skip (those words are the executable's own text) |
| `saveload/saveload_01`, `title/userpolicy`, `title/setting.APK > s_select01`, `vs/matching`, `vs/roomsearch`, `ranking/netrecord_01`, `makaimura.APK > makai_qa01`, `puzzle/panel/GoodEscape_02` | Confirm/back and other face buttons, LB/RB labels |
| `puzzle/script*/p01_01.bf`, `kflounge/message/*lgmsg.bmd`, `makaimura/*makaimura.bmd` | Button names in the puzzle tutorial, bar and Q&A messages, highlighted or not, five languages |

Glyph sprites are found by their sprite names; what each one shows is read from its pixels (sprite names give the
role, not the shape: Western sheets swap the confirm button, and sprites named A, B, X, Y or XBOX draw PlayStation
shapes). Which sheets the game loads comes from the resource paths in the executable.

### Coverage

| State | Resources |
| --- | --- |
| Replaced | Every sheet, picture and message above, in every language copy; checked against the player's archives by `cfb-controller-prompts-tests` |
| Shared | Sheets without a language prefix are read by every language (`tuto_image`, `config_03` and `voice_01` in English, `puzzle/panel/*`); the HUD sheets exist both alone and inside `panel.pac` / `rpzl_panel.pac`, and both are replaced |
| Verified unused | `test/kato/*`, `test/mizuno/*` and `puzzle/tutorial/Thelp*.spd` (named nowhere in the executable); `vita` sprites and the PS Vita pictures `tuto_image/image046, 049, 050, 052, 056` (the PS4 build draws the DualShock 4 ones) |
| Not prompts | D-pad shapes, Vita `L`/`R` labels, decorative circles, coins, glows, the `×` multiplication sign and `○○` name placeholders in messages, `data/system/image/*overlay.png` (copyright line) |
| Unresolved | None known; every screen still needs to be seen in game |

## How they are replaced

`assets/controller_prompts/xbox-prompts.cfbp`, compiled into the executable, lists for each archive entry its size and
CRC32 and the changes: rectangles of a texture with the image to draw there (by sheet, PAC/APK member and texture id)
and button names with the bytes they replace. Messages keep their length, since their offsets are fixed: a shorter
highlighted name is padded with repeated highlight codes and, for an odd difference, a space; an unhighlighted name is
highlighted when that fills its length exactly, else followed by spaces (no colour code is added where the colour in force
is not known). The set holds only the new art and words.

At start, before the game reads anything (`cfb_controller_prompts_install`, `src/loader.c`), for Xbox prompts each entry
of the selected text language and the shared ones is read from the player's archives, decompressed, checked against its
size and CRC32, changed (only the BC3 blocks a rectangle touches are decoded and encoded again; APK members are
recompressed) and checked again. Then every archive is served through a runtime file overlay (`runtime_file_overlay`):
the changed entries appended past the archive's end and the table of contents rows pointed at them. Reads, seeks, sizes
and concurrent reads see the overlaid archive; the files on disk are only read. If any entry fails, nothing is overlaid
and the game keeps its PlayStation prompts; PlayStation prompts register nothing. About 74 MiB (English) or 133 MiB
(other languages) of changed entries stay in memory; building them takes about a second.

## Rebuilding the set

Python 3.11+ with Pillow and NumPy, from the prepared game (read only):

```
gcc -O2 -Ilauncher/third_party/nanosvg tools/prompts/svg_raster.c -o <tmp>/svg_raster.exe -lm
py -3.13 tools/prompts/build_xbox_prompts.py --game game/prepared/CUSA14836-1.00 --rasterizer <tmp>/svg_raster.exe --preview-dir <tmp>/previews
```

`--preview-dir` (outside the repository) receives the controller, each tutorial picture before and after, every
changed glyph before and after, and each changed English atlas before and after. `cfb-controller-prompts-tests` applies
the embedded set to the prepared game for every text language when `CFB_GAME_ROOT` names it (tools\test.ps1 does).
