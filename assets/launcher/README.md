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

The header is the launcher's own gradient with the title, version and author. It draws no picture: no artwork ships
with the port and none is read from the installed game.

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
