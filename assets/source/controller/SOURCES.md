# Xbox Series X controller illustration

`xbox-series-x-black.svg` is unmodified from the Gamepad Asset Pack:

- Source: https://github.com/AL2009man/Gamepad-Asset-Pack
- File: `Controller Asset Pack/Xbox Wireless Controller Images/Default Theme/Theme SVG/Xbox Series X Color/Xbox Series X Controller VSCView Black.svg`
- Author: Al. Lopez
- License: MIT, Copyright (c) 2024 Al. Lopez. See `LICENSE-Gamepad-Asset-Pack.txt`.

`xbox-series-x-black-alienation.svg` is the adaptation made for Alienation PC (https://github.com/saulob/alienation-pc,
same path), copied unchanged: a dark body, light outlines and no local export paths. Its labelled groups (`A Button`,
`Bumpers`, `Right Stick`, `Xbox Series Controller D-PAD`...) give the exact outline of each lit button.

The upstream README notes that parts of the pack are based on official controller graphics. The artwork is used under
its MIT terms, is not presented as original work of this port, and implies no endorsement by Microsoft.

`tools/prompts/build_xbox_prompts.py` draws the four tutorial pictures from the SVG at 2048 px with
`tools/prompts/svg_raster.c` (nanosvg, `launcher/third_party/nanosvg`); see `docs/CONTROLLER_PROMPTS.md`.
