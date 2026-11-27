# Application icon

`app-icon.svg` is the source of truth: the gamepad of the family's application icon (SVG Repo, "Ecommerce Duotone Filled
Icons", svgrepo.com/svg/425126, CC0) with its two fills set to the launcher accent `#D12A78` (`src/cfb_accent.h`) and the
action edge `#5C0F37` (`launcher/launcher_theme.h`); the shape is unchanged. `app-icon-<size>.png` and `app-icon.ico`
(16 to 256 pixels, 32-bit with alpha) are renderings of it, compiled into the executable as its first icon
(`src/catherine_full_body.rc`): Explorer, the taskbar and the launcher and game windows show it.

```powershell
python tools\make-app-icon.py           # renders with Edge or Chrome, headless
python tools\make-app-icon.py --check   # verifies the committed ICO and PNGs and their colours
```

The committed files were rendered with nanosvg at 96 dpi and pass `--check`.
