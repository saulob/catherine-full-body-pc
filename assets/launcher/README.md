# Launcher assets

## Page icons

`icons/` holds the sidebar's SVGs, the source of truth, one per page. They are compiled into the launcher
(`launcher/page_icons.cpp`, rasterized with nanosvg at the size the sidebar asks for), so no package ships them as loose
files. `icons/SOURCES.md` records where each one came from and its license.

## Sponsor heart

`sponsor-heart.svg` is the source of the heart in the Sponsor on GitHub buttons (CC0, see `docs/THIRD-PARTY.md`).
`sponsor-heart.png` is a white 64x64 rendering of it with a transparent background; regenerate it after changing the SVG
(MSYS2 `mingw-w64-clang-x86_64-librsvg`):

```sh
rsvg-convert -w 64 -h 64 -f png -o assets/launcher/sponsor-heart.png assets/launcher/sponsor-heart.svg
```

The build copies it beside the executable (`assets/launcher/`); without it the button keeps its label alone.

## Header

The header is the launcher's gradient with `header-art.png` over it and the title, version and author on top. The
picture is abstract magenta hearts and waves (2172x724, no characters or logos); nothing is read from the installed game.

The launcher reads it from `assets/launcher/` beside the executable and builds it at the header's size in pixels
(`launcher/header_art.cpp`): the largest part with the header's shape is cropped, never stretched, taken from near
the top of the picture where the hearts and waves are, and area-averaged down because the launcher's software renderer
samples without filtering. It is darkened to the plum of the palette and fades from faint under the title to full on
the right, and slightly towards the bottom edge, so the title, version and links stay readable. It is drawn in 128 px strips, which that renderer needs for
wide textures. Replace the PNG with any picture of the same shape; without the file the header keeps its gradient.

The build copies it beside the executable and `tools\package.ps1` ships it with the sponsor heart.

## Palette

Catherine's pink on a dark plum night (`launcher/launcher_theme.h`; the accent itself is `src/cfb_accent.h`, shared with
the game's frame counter and dialogs):

| Use | Colour |
| --- | --- |
| Action fill / hover / pressed | `#D12A78` / `#E74791` / `#A81F5D` |
| Action edge (selected page, PLAY, accent buttons) | `#5C0F37` |
| Links, focus, slider grabs, subtitle | `#F59AC6` |
| Page / panel / controls | `#0E0A12` / `#161019` / `#251A2B` |
| Header gradient | `#0A060D`, `#4C1233`, `#2A0D20`, `#07040A` |

Warnings stay red-orange (`#782E1A`, `#FF8A4D`) so they are never mistaken for the accent.
