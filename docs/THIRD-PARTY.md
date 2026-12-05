# Third-party components of the launcher

The port is GPL-2.0-or-later ([LICENSE](../LICENSE)). The launcher also includes these components, each under its own
license. The video core's components are listed in [gpu/VENDOR.txt](../gpu/VENDOR.txt). The game runtime's
`src/jaguar_recip_tables.inc` and the XOR values in `src/jaguar_recip.c` are compacted from shadPS4's AMD RSQRT/RCP
index tables and `src/core/cpu_patches.cpp` (https://github.com/shadps4-emu/shadPS4, GPL-2.0-or-later).

| Component | License | Source |
| --- | --- | --- |
| TRG Launcher 1.1.0 | MIT, Copyright (c) 2026 TekRantGaming | https://github.com/TekRantGaming/trg-launcher at `b384a28c`, patched by `gpu/patches/trg-launcher` |
| nanosvg | zlib, Copyright (c) 2013-14 Mikko Mononen | https://github.com/memononen/nanosvg (`launcher/third_party/nanosvg`, `LICENSE.txt` beside it). Altered: one cast in `nsvgParseFromFile`, marked in `nanosvg.h` |
| Dear ImGui | MIT, Copyright (c) 2014-2025 Omar Cornut | `gpu/third_party/imgui` |
| SDL3 | zlib, Copyright (c) 1997-2025 Sam Lantinga | MSYS2 `mingw-w64-clang-x86_64-sdl3` |
| Noto Sans, Noto Sans TC | SIL Open Font License 1.1, Copyright (c) Google LLC | `third_party/fonts` |

## Launcher icons

Compiled into the executable from `assets/launcher/icons`; `assets/launcher/icons/SOURCES.md` records each source and
change.

- `display.svg`: "Display Television Tv Screen Gadget" by nickylimyeanfen, collection Inc Device Icons, SVG Repo,
  https://www.svgrepo.com/svg/381247/display-television-tv-screen-gadget. CC Attribution License,
  https://creativecommons.org/licenses/by/ (not CC0). Adapted: renamed and drawn scaled, in the sidebar's colours.
- `play.svg`, `graphics.svg`, `controls.svg`, `about.svg`: SVG Repo, CC0 (522228, 348105, 524665, 486929).
- `bug-report.svg`: "Bug File" by Vectopus, collection Atlas Variety Line Icons, SVG Repo,
  https://www.svgrepo.com/svg/456346/bug-file. MIT License. Adapted: renamed and drawn scaled, in the sidebar's colours.

  Copyright (c) Vectopus

  Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
  documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
  rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
  persons to whom the Software is furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
  Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
  WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
  COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
  OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Xbox controller prompts

Compiled into the executable as `assets/controller_prompts/xbox-prompts.cfbp` (`docs/CONTROLLER_PROMPTS.md`);
`assets/source/controller/SOURCES.md` records the source and the changes.

- Xbox Series X controller illustration: Gamepad Asset Pack by Al. Lopez, https://github.com/AL2009man/Gamepad-Asset-Pack,
  `Controller Asset Pack/Xbox Wireless Controller Images/Default Theme/Theme SVG/Xbox Series X Color/Xbox Series X
  Controller VSCView Black.svg`. MIT License (`assets/source/controller/LICENSE-Gamepad-Asset-Pack.txt`). Adapted as
  in Alienation PC (dark body, light outlines), then placed, lit and shadowed for the game's tutorial pictures. The pack
  notes that parts of it are based on official controller graphics; Xbox and the controller's design are Microsoft's
  trademarks, and this port is not endorsed by Microsoft.

  Copyright (c) 2024 Al. Lopez

  Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
  documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
  rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
  persons to whom the Software is furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
  Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
  WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
  COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
  OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

- Button letters and names: drawn with Noto Sans (SIL Open Font License 1.1, `third_party/fonts`).

## Other artwork

- Sponsor heart (`assets/launcher/sponsor-heart.svg`, `.png`): SVG Repo, https://www.svgrepo.com/svg/532473/heart, CC0.
  Modified to a white filled heart; the path is unchanged.
- Application icon (`packaging/icons/app-icon.svg` and its renderings): SVG Repo, svgrepo.com/svg/425126, collection
  "Ecommerce Duotone Filled Icons", CC0. Its fills became `#D12A78` and `#5C0F37`; the shape is unchanged.
