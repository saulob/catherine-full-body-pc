#!/usr/bin/env python3
"""Builds assets/controller_prompts/xbox-prompts.cfbp, the Xbox controller prompt set the game process applies at start
(launcher/controller_prompts.h), from the Xbox Series X artwork in assets/source/controller and the player's own prepared
game files. The set holds only new art and words: rectangles of the game's textures to redraw, the images drawn into
them, button names in messages, and the size and CRC32 of every archive entry they apply to.

    py -3.13 tools/prompts/build_xbox_prompts.py --game game/prepared/CUSA14836-1.00 --rasterizer <svg_raster.exe>
        [--preview-dir <folder outside the repository>]

Python 3.11+, Pillow and NumPy. tools/prompts/svg_raster.c is built with:
    gcc -O2 -Ilauncher/third_party/nanosvg tools/prompts/svg_raster.c -o <folder>/svg_raster.exe -lm
"""
from __future__ import annotations

import argparse
import colorsys
import hashlib
import re
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zlib
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cfb_formats as fmt  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
SVG = ROOT / 'assets' / 'source' / 'controller' / 'xbox-series-x-black-alienation.svg'
FONT = ROOT / 'third_party' / 'fonts' / 'NotoSans-Regular.ttf'
OUT = ROOT / 'assets' / 'controller_prompts' / 'xbox-prompts.cfbp'
INKSCAPE_LABEL = '{http://www.inkscape.org/namespaces/inkscape}label'

ARCHIVES = ('data/Base.cpk', 'data/Puzzle.cpk', 'data/keyfree.cpk')
SHEETS = re.compile(r'^(config|event(_[FGIS])?|keyfree/kfsprite|makaimura|cellphone|puzzle/panel|ranking|saveload|title|vs)/'
                    r'.*\.(spd|pac|apk)$', re.I)
MESSAGES = re.compile(r'^(puzzle/script(_[FGIS])?/p01_01\.bf|kflounge/message/([FGIS]_)?lgmsg\.bmd|'
                      r'makaimura/([FGIS]_)?makaimura\.bmd)$', re.I)

XBOX = {'A': (124, 187, 0), 'B': (232, 44, 44), 'X': (20, 132, 232), 'Y': (246, 196, 0)}
PS_TO_XBOX = {'cross': 'A', 'circle': 'B', 'square': 'X', 'triangle': 'Y'}
GLOW, CORE = (226, 18, 74), (255, 238, 244)

# The tutorial pictures of the DualShock 4 (tuto_image), by the button they light, and the labelled group of the Xbox
# Series X artwork that replaces it.
TUTORIALS = {
    'tuto_image/image045.dds': ('Xbox Series Controller D-PAD', None),
    'tuto_image/image048.dds': ('Bumpers', 'left'),
    'tuto_image/image051.dds': ('Right Stick', None),
    'tuto_image/image055.dds': ('Bumpers', 'right'),
}
# Where the DualShock 4 sits in those 1024 x 1024 textures, shadow included; the Xbox controller fills the same place.
TUTORIAL_BOX = (150, 222, 620, 540)
BUMPER_SPLIT = 0.352

# Sprites whose icon shares the sprite with a word, by name (the names say what the sprite is for, not what it shows).
COMBINED = {
    'Bヘルプ　オプション　スタート': ('pill', 'RB'),
    'Bヘルプ　オプション　ストップ': ('menu', ''),
    'optionsボタン': ('menu', ''),
    'タッチパッド': ('view', ''),
    '◆PS3-MENU': ('menu', ''),
    'MENU_PS用': ('menu', ''),
    '◆PS3-UNDO': ('pill', 'LB'),
}
SKIP_NAMES = re.compile(r'vita|下地|裏地|ライン|枠|PSN?ID|Room|ＧＲＤ|Win|十字|閲覧|操作|J_|STAGE|RANK|ﾍﾟｼﾞ|^【×】$|^×$|^PS3$', re.I)
# Face buttons are also named in hiragana (phone) or after the Xbox 360 sheets they came from; the pixels decide.
FACE_NAMES = re.compile(r'[○×△□]|ボタン|ﾎﾞﾀﾝ|PS|360|XBOX|XBO|まる|ばつ|さんかく|しかく|^●[ABXY]$')
SHOULDER = re.compile(r'([LRＬＲ])[1１]')

# Button names in the messages, per language: the PlayStation word, then the Xbox one. Only the highlighted names
# (colour code 4) are touched, and a line naming an Xbox button already is left alone.
WORDS = {
    'en': [('X button', 'A button'), ('circle button', 'B button'), ('○ button', 'B button'), ('□ button', 'X button'),
           ('square button', 'X button'), ('triangle button', 'Y button'), ('L1 button', 'LB button'),
           ('R1 button', 'RB button'), ('OPTIONS button', 'Menu button'), ('START button', 'Menu button'), ('○', 'B')],
    'fr': [('touche X', 'touche A'), ('touche Cercle', 'touche B'), ('touche Carré', 'touche X'),
           ('touche Triangle', 'touche Y'), ('touche ○', 'touche B'), ('touche □', 'touche X'), ('bouton ○', 'bouton B'),
           ('bouton □', 'bouton X'), ('touche L1', 'touche LB'), ('touche R1', 'touche RB'),
           ('touche OPTIONS', 'touche Menu'), ('touche START', 'touche Menu'), ('triangle', 'Y')],
    'de': [('Kreuz-Taste', 'A-Taste'), ('Kreis-Taste', 'B-Taste'), ('Quadrat-Taste', 'X-Taste'),
           ('Dreieck-Taste', 'Y-Taste'), ('Dreieck', 'Y'), ('L1-Taste', 'LB-Taste'), ('R1-Taste', 'RB-Taste'),
           ('OPTIONS-Taste', 'Menütaste'), ('START-Taste', 'Menütaste')],
    'it': [('tasto X', 'tasto A'), ('tasto Cerchio', 'tasto B'), ('tasto cerchio', 'tasto B'), ('tasto Quadrato', 'tasto X'),
           ('tasto quadrato', 'tasto X'), ('tasto triangolo', 'tasto Y'), ('tasto L1', 'tasto LB'),
           ('tasto R1', 'tasto RB'), ('tasto OPTIONS', 'tasto Menu'), ('pulsante START', 'pulsante Menu')],
    'es': [('botón equis', 'botón A'), ('botón círculo', 'botón B'), ('botón cuadrado', 'botón X'),
           ('botón triángulo', 'botón Y'), ('botón L1', 'botón LB'), ('botón R1', 'botón RB'),
           ('botón OPTIONS', 'botón Menú'), ('botón START', 'botón Menú')],
}
# Button names the game writes without the highlight, by language: the text that must precede them, the PlayStation
# name and the Xbox one.
PLAIN_WORDS = {
    'en': [('Press ', 'X', 'A'), ('press ', 'START', 'Menu')],
    'fr': [('sur ', 'X', 'A'), ('touche ', 'START', 'Menu')],
    'de': [('die ', 'Kreuz-Taste', 'A-Taste'), ('die ', 'START-Taste', 'Menütaste')],
    'it': [('tasto ', 'X', 'A'), ('Premendo ', 'START', 'Menu')],
    'es': [('Pulsa ', 'X', 'A'), ('botón ', 'START', 'Menú')],
}
XBOX_WORDS = re.compile(r'\b(A|B|Y|LB|RB)( button|-Taste|\b)|D-pad|touche A\b|pulsante A\b')
COLOR, HIGHLIGHT = 0xD901, 0x0004


@dataclass
class Region:
    member: str
    texture: int
    rect: tuple[int, int, int, int]
    image: Image.Image


@dataclass
class Target:
    archive: str
    entry: str
    data: bytes
    regions: list[Region] = field(default_factory=list)
    words: list[tuple[str, int, bytes, bytes]] = field(default_factory=list)


# ------------------------------------------------------------------ the Xbox controller artwork

def rasterize(rasterizer: Path, svg: Path, width: int) -> Image.Image:
    with tempfile.TemporaryDirectory() as folder:
        raw = Path(folder) / 'out.rgba'
        done = subprocess.run([str(rasterizer), str(svg), str(raw), str(width)], check=True, capture_output=True, text=True)
        w, h = (int(v) for v in done.stderr.split())
        return Image.frombytes('RGBA', (w, h), raw.read_bytes())


def group_svg(label: str, folder: Path) -> Path:
    """The artwork with every element hidden but the labelled group, for its exact outline."""
    for prefix, uri in (('', 'http://www.w3.org/2000/svg'), ('inkscape', 'http://www.inkscape.org/namespaces/inkscape'),
                        ('sodipodi', 'http://sodipodi.sourceforge.net/DTD/sodipodi-0.dtd'),
                        ('xlink', 'http://www.w3.org/1999/xlink')):
        ET.register_namespace(prefix, uri)
    tree = ET.parse(SVG)
    parents = {child: parent for parent in tree.iter() for child in parent}
    target = next(e for e in tree.iter() if e.get(INKSCAPE_LABEL) == label)
    node = target
    while node in parents:
        parent = parents[node]
        for sibling in parent:
            if sibling is not node and not sibling.tag.endswith(('defs', 'style', 'namedview')):
                sibling.set('style', (sibling.get('style', '') + ';display:none').lstrip(';'))
        node = parent
    out = folder / (re.sub(r'\W+', '_', label) + '.svg')
    tree.write(out)
    return out


def controller_art(rasterizer: Path) -> tuple[Image.Image, dict[str, Image.Image]]:
    art = rasterize(rasterizer, SVG, 2048)
    masks = {}
    with tempfile.TemporaryDirectory() as folder:
        for label, _ in TUTORIALS.values():
            if label not in masks:
                masks[label] = rasterize(rasterizer, group_svg(label, Path(folder)), 2048).getchannel('A')
    return art, masks


def highlight_mask(masks: dict[str, Image.Image], label: str, side: str | None) -> Image.Image:
    mask = masks[label]
    if side:
        half = Image.new('L', mask.size, 0)
        # The bumper band's own separators end LB and RB.
        cut = round(mask.width * BUMPER_SPLIT)
        ImageDraw.Draw(half).rectangle((0, 0, cut, mask.height) if side == 'left'
                                       else (mask.width - cut, 0, mask.width, mask.height), fill=255)
        mask = ImageChops.multiply(mask, half)
    return mask


def tutorial_picture(art: Image.Image, mask: Image.Image) -> Image.Image:
    """The Xbox controller in the DualShock 4's place, lit like the game lights a button: a pale core in a crimson glow,
    over a soft shadow like the one under the original drawing."""
    left, top, right, bottom = TUTORIAL_BOX
    scale = min((right - left) / art.width, (bottom - top) / art.height) * 0.94
    size = (round(art.width * scale), round(art.height * scale))
    body = art.resize(size, Image.LANCZOS)
    lit = mask.resize(size, Image.LANCZOS)
    at = (left + (right - left - size[0]) // 2 + 8, top + (bottom - top - size[1]) // 2)
    canvas = Image.new('RGBA', (1024, 1024), (0, 0, 0, 0))
    shadow_alpha = body.getchannel('A').filter(ImageFilter.GaussianBlur(5)).point(lambda v: v * 0.75)
    shadow = Image.new('RGBA', size, (14, 22, 14, 0))
    shadow.putalpha(shadow_alpha)
    canvas.alpha_composite(shadow, (at[0] - 14, at[1] + 12))
    canvas.alpha_composite(body, at)
    glow_alpha = lit.filter(ImageFilter.MaxFilter(5)).filter(ImageFilter.GaussianBlur(7)).point(lambda v: min(255, v * 2))
    glow = Image.new('RGBA', size, GLOW + (0,))
    glow.putalpha(glow_alpha)
    canvas.alpha_composite(glow, at)
    core = Image.new('RGBA', size, CORE + (0,))
    core.putalpha(lit.point(lambda v: v * 0.92))
    canvas.alpha_composite(core, at)
    # The lit button keeps its outlines.
    lines = body.copy()
    bright = body.convert('L').point(lambda v: 255 if v > 120 else 0)
    lines.putalpha(ImageChops.multiply(ImageChops.multiply(body.getchannel('A'), bright), lit))
    canvas.alpha_composite(lines, at)
    return canvas


# ------------------------------------------------------------------ glyphs

def font(size: float) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(str(FONT), max(6, round(size)))


def centered_text(draw: ImageDraw.ImageDraw, box, text: str, size: float, fill, stroke: int = 0, stroke_fill=None):
    f = font(size)
    l, t, r, b = draw.textbbox((0, 0), text, font=f, stroke_width=stroke)
    x = (box[0] + box[2]) / 2 - (l + r) / 2
    y = (box[1] + box[3]) / 2 - (t + b) / 2
    draw.text((x, y), text, font=f, fill=fill, stroke_width=stroke, stroke_fill=stroke_fill)


def supersample(w: int, h: int, paint, factor: int = 4) -> Image.Image:
    big = Image.new('RGBA', (w * factor, h * factor), (0, 0, 0, 0))
    paint(big, factor)
    return big.resize((w, h), Image.LANCZOS)


def classify_face(crop: Image.Image):
    """(shape, coloured, ring, glow, centre, radius) of a PlayStation face button, or None when the sprite is not one."""
    a = np.asarray(crop).astype(np.float32)
    alpha = a[..., 3]
    ys, xs = np.nonzero(alpha > 128)
    if len(xs) < 40:
        return None
    x0, x1, y0, y1 = xs.min(), xs.max(), ys.min(), ys.max()
    w, h = x1 - x0 + 1, y1 - y0 + 1
    if not 0.75 < w / h < 1.33:
        return None
    cx, cy, r = float(x0 + x1) / 2, float(y0 + y1) / 2, float(min(w, h)) / 2
    yy, xx = np.mgrid[0:alpha.shape[0], 0:alpha.shape[1]]
    d = np.hypot(xx - cx, yy - cy) / r
    disc = d < 0.8
    if (alpha[disc] > 128).mean() < 0.85:
        return None
    rgb = a[..., :3]
    lum = rgb.mean(axis=2)
    sat = (rgb.max(axis=2) - rgb.min(axis=2)) / np.maximum(rgb.max(axis=2), 1)
    ring = lum[(d > 0.8) & (d < 0.98) & (alpha > 128)]
    has_ring = ring.size > 0 and ring.mean() > 150
    inner = (d < (0.6 if has_ring else 0.82)) & (alpha > 128)
    symbol = inner & ((lum > 140) | (sat > 0.35))
    if symbol.sum() < 6:
        return None
    outside = (d > 1.12) & (alpha > 20)
    glow = None
    if outside.sum() > 0.15 * (d > 1.12).sum():
        glow = tuple(int(v) for v in rgb[outside].mean(axis=0))
    coloured = sat[symbol].mean() > 0.3
    if coloured:
        hues = [colorsys.rgb_to_hsv(*(rgb[y, x] / 255))[0] * 360 for y, x in zip(*np.nonzero(symbol & (sat > 0.3)))]
        hue = float(np.median(hues))
        shape = ('triangle' if 80 <= hue < 190 else 'cross' if 190 <= hue < 255 else 'square' if 255 <= hue < 320
                 else 'circle')
    else:
        shape = match_shape(symbol)
    return shape, coloured, has_ring, glow, (cx, cy), r


def match_shape(symbol: np.ndarray) -> str:
    """The PlayStation shape a light symbol is closest to, each drawn in the symbol's own bounds."""
    ys, xs = np.nonzero(symbol)
    x0, x1, y0, y1 = xs.min(), xs.max(), ys.min(), ys.max()
    wd = max(1, round(min(x1 - x0, y1 - y0) * 0.16))
    best, best_score = 'circle', -1.0
    for shape in ('circle', 'cross', 'square', 'triangle'):
        ideal = Image.new('L', (symbol.shape[1], symbol.shape[0]), 0)
        dr = ImageDraw.Draw(ideal)
        if shape == 'circle':
            dr.ellipse((x0, y0, x1, y1), outline=255, width=wd)
        elif shape == 'cross':
            dr.line((x0, y0, x1, y1), fill=255, width=wd)
            dr.line((x0, y1, x1, y0), fill=255, width=wd)
        elif shape == 'square':
            dr.rectangle((x0, y0, x1, y1), outline=255, width=wd)
        else:
            dr.polygon(((x0 + x1) / 2, y0, x1, y1, x0, y1), outline=255, width=wd)
        m = np.asarray(ideal) > 0
        score = (m & symbol).sum() / max(1, (m | symbol).sum())
        if score > best_score:
            best, best_score = shape, score
    return best


def face_glyph(size, info) -> Image.Image:
    shape, coloured, has_ring, glow, (cx, cy), r = info
    letter = PS_TO_XBOX[shape]

    def paint(img, k):
        dr = ImageDraw.Draw(img)
        x, y, rr = cx * k + k / 2, cy * k + k / 2, r * k
        if glow:
            halo = Image.new('L', img.size, 0)
            ImageDraw.Draw(halo).ellipse((x - rr * 1.15, y - rr * 1.15, x + rr * 1.15, y + rr * 1.15), fill=255)
            layer = Image.new('RGBA', img.size, glow + (0,))
            layer.putalpha(halo.filter(ImageFilter.GaussianBlur(rr * 0.25)))
            img.alpha_composite(layer)
        if has_ring:
            dr.ellipse((x - rr, y - rr, x + rr, y + rr), fill=(242, 242, 242, 255))
            rr *= 0.84
        dr.ellipse((x - rr, y - rr, x + rr, y + rr), fill=(36, 36, 40, 255))
        colour = XBOX[letter] + (255,) if coloured else (245, 245, 245, 255)
        centered_text(dr, (x - rr, y - rr, x + rr, y + rr), letter, rr * 1.35, colour, stroke=max(1, round(rr * 0.06)),
                      stroke_fill=colour)
    return supersample(size[0], size[1], paint)


def icon_columns(crop: Image.Image, min_width: int = 0) -> tuple[int, int, int, int] | None:
    """The bounding box of the sprite's first cluster of columns: the icon of an icon-and-word sprite."""
    # The drop shadow joins icon and word; their light strokes do not.
    a = np.asarray(crop).astype(np.float32)
    alpha = (a[..., 3] > 100) & (a[..., :3].mean(axis=2) > 110)
    cols = alpha.sum(axis=0) > 2
    if not cols.any():
        return None
    c0 = int(np.argmax(cols))
    c1, gap = c0, 0
    for c in range(c0, len(cols)):
        if cols[c]:
            c1, gap = c, 0
        else:
            gap += 1
            if gap >= 2 and c1 - c0 + 1 >= min_width:
                break
    rows = alpha[:, c0:c1 + 1].any(axis=1)
    r0, r1 = int(np.argmax(rows)), len(rows) - 1 - int(np.argmax(rows[::-1]))
    return c0, r0, c1 + 1, r1 + 1


def pill_like(crop: Image.Image, box) -> bool:
    a = np.asarray(crop.crop(box)).astype(np.float32)
    white = (a[..., 3] > 128) & (a[..., :3].mean(axis=2) > 200)
    return white.mean() > 0.45


def icon_glyph(kind: str, text: str, size, pill: bool) -> Image.Image:
    w, h = size

    def paint(img, k):
        dr = ImageDraw.Draw(img)
        W, H, m = w * k, h * k, k
        if kind == 'pill' or (kind == 'label' and pill):
            ph = min(H - 2 * m, W * 0.62)
            box = (m, (H - ph) / 2, W - m, (H + ph) / 2)
            dr.rounded_rectangle((box[0] + k, box[1] + k, box[2] + k, box[3] + k), radius=ph * 0.3, fill=(0, 0, 0, 150))
            dr.rounded_rectangle(box, radius=ph * 0.3, fill=(248, 248, 248, 255))
            centered_text(dr, box, text, ph * 0.72, (20, 20, 20, 255), stroke=max(1, k // 2), stroke_fill=(20, 20, 20, 255))
        elif kind == 'label':
            layer = Image.new('RGBA', img.size, (0, 0, 0, 0))
            ld = ImageDraw.Draw(layer)
            centered_text(ld, (2 * k, 2 * k, W + 2 * k, H + 2 * k), text, H * 0.72, (0, 0, 0, 200), stroke=k * 2,
                          stroke_fill=(0, 0, 0, 200))
            centered_text(ld, (0, 0, W, H), text, H * 0.72, (250, 250, 250, 255), stroke=k, stroke_fill=(250, 250, 250, 255))
            img.alpha_composite(layer.transform(img.size, Image.AFFINE, (1, 0.18, -H * 0.09, 0, 1, 0), Image.BICUBIC))
        else:
            s = min(W, H) - 2 * m
            x0, y0 = (W - s) / 2, (H - s) / 2
            dr.ellipse((x0 + k, y0 + k, x0 + s + k, y0 + s + k), fill=(0, 0, 0, 150))
            dr.ellipse((x0, y0, x0 + s, y0 + s), fill=(242, 242, 242, 255))
            i = s * 0.09
            dr.ellipse((x0 + i, y0 + i, x0 + s - i, y0 + s - i), fill=(36, 36, 40, 255))
            line = max(k, round(s * 0.07))
            if kind == 'menu':
                for f in (-0.17, 0, 0.17):
                    y = y0 + s / 2 + f * s
                    dr.line((x0 + s * 0.3, y, x0 + s * 0.7, y), fill=(245, 245, 245, 255), width=line)
            else:
                q = s * 0.2
                dr.rounded_rectangle((x0 + s * 0.28, y0 + s * 0.28, x0 + s * 0.28 + q * 1.3, y0 + s * 0.28 + q * 1.3),
                                     radius=q * 0.2, outline=(245, 245, 245, 255), width=line)
                dr.rounded_rectangle((x0 + s * 0.42, y0 + s * 0.42, x0 + s * 0.42 + q * 1.3, y0 + s * 0.42 + q * 1.3),
                                     radius=q * 0.2, fill=(36, 36, 40, 255), outline=(245, 245, 245, 255), width=line)
    return supersample(w, h, paint)


def sheet_regions(sheet: bytes, member: str, report: list) -> list[Region]:
    textures, sprites = fmt.spd_parse(sheet)
    by_id = {t.id: t for t in textures}
    images = {}
    regions = []
    for s in sprites:
        x, y, w, h = s.rect
        t = by_id.get(s.texture)
        if w <= 0 or h <= 0 or not t or SKIP_NAMES.search(s.name):
            continue
        w0, h0, mips, fourcc = fmt.dds_header(sheet[t.offset:t.offset + t.size])
        if fourcc != b'DXT5' or mips > 1 or x + w > w0 or y + h > h0:
            continue
        if s.texture not in images:
            images[s.texture] = fmt.dds_image(sheet[t.offset:t.offset + t.size])
        crop = images[s.texture].crop((x, y, x + w, y + h))
        combined = COMBINED.get(s.name)
        shoulder = SHOULDER.search(s.name)
        if combined or shoulder:
            box = icon_columns(crop, round(h * 0.7) if combined else w)
            if not box:
                continue
            kind, text = combined if combined else ('label', 'LB' if shoulder.group(1) in 'LＬ' else 'RB')
            bx = (max(0, box[0] - 1), max(0, box[1] - 1), min(w, box[2] + 1), min(h, box[3] + 1))
            image = icon_glyph(kind, text, (bx[2] - bx[0], bx[3] - bx[1]), pill_like(crop, box))
            regions.append(Region(member, s.texture, (x + bx[0], y + bx[1], bx[2] - bx[0], bx[3] - bx[1]), image))
            report.append((s.name, kind + (' ' + text if text else ''), crop, image, bx))
        elif FACE_NAMES.search(s.name):
            info = classify_face(crop)
            if not info:
                continue
            image = face_glyph((w, h), info)
            regions.append(Region(member, s.texture, (x, y, w, h), image))
            report.append((s.name, f'{info[0]} -> {PS_TO_XBOX[info[0]]}', crop, image, (0, 0, w, h)))
    # Sprites that share a rectangle are drawn once.
    unique = {}
    for r in regions:
        unique.setdefault((r.texture, r.rect), r)
    return list(unique.values())


# ------------------------------------------------------------------ messages

def language_of(path: str) -> str:
    m = re.search(r'(?:script_|/)([FGIS])(?:_|/|$)', path)
    return {'F': 'fr', 'G': 'de', 'I': 'it', 'S': 'es'}.get(m.group(1), 'en') if m else 'en'


def word_edits(data: bytes, language: str, report: list) -> list[tuple[str, int, bytes, bytes]]:
    units = list(struct.unpack(f'<{len(data) // 2}H', data[:len(data) // 2 * 2]))
    table = sorted(WORDS[language], key=lambda p: -len(p[0]))
    edits = []
    for i in range(len(units) - 1):
        if units[i] != COLOR or units[i + 1] != HIGHLIGHT:
            continue
        start = end = i + 2
        while end < len(units) and units[end] and not 0xD800 <= units[end] <= 0xDBFF:
            end += 1
        word = ''.join(chr(u) for u in units[start:end])
        line_start, line_end = start, end
        while line_start > 0 and units[line_start - 1]:
            line_start -= 1
        while line_end < len(units) and units[line_end]:
            line_end += 1
        line = ''.join(chr(u) for u in units[line_start:line_end] if not 0xD800 <= u <= 0xDBFF and u > 31)
        if XBOX_WORDS.search(line):
            continue
        for old, new in table:
            if word.strip() != old:
                continue
            spare = len(word) - len(new)
            if spare < 0:
                raise SystemExit(f'{language}: "{new}" is longer than "{old}"')
            # Shorter words keep the message's length: repeated colour codes, and a space for an odd count.
            pad = [COLOR, HIGHLIGHT] * (spare // 2) + [0x20] * (spare % 2)
            after = pad + [ord(c) for c in new]
            edits.append(('', start * 2, struct.pack(f'<{len(word)}H', *units[start:end]),
                          struct.pack(f'<{len(after)}H', *after)))
            report.append((language, old, new))
            break
    edits += plain_word_edits(units, language, report)
    edits.sort(key=lambda e: e[1])
    for a, b in zip(edits, edits[1:]):
        if a[1] + len(a[2]) > b[1]:
            raise SystemExit(f'{language}: overlapping message edits at {a[1]} and {b[1]}')
    return edits


def in_highlight(units: list[int], at: int) -> bool:
    """Whether the colour in force at `at` (since the start of its line) is the highlight."""
    i = at - 2
    while i >= 0 and units[i] and units[i + 1]:
        if units[i] == COLOR:
            return units[i + 1] == HIGHLIGHT
        i -= 1
    return False


def plain_word_edits(units: list[int], language: str, report: list) -> list[tuple[str, int, bytes, bytes]]:
    """Unhighlighted names: the same length, the new name highlighted when that fills the old length exactly, else
    trailing spaces; never a colour code whose surrounding colour is unknown."""
    text = ''.join(chr(u) if u < 0xD800 or u > 0xDBFF else '\0' for u in units)
    edits = []
    for prefix, old, new in PLAIN_WORDS[language]:
        for m in re.finditer(re.escape(prefix + old) + r'(?![\w-])', text):
            start = m.start() + len(prefix)
            if in_highlight(units, start):
                continue
            if len(new) + 4 == len(old):
                after = [COLOR, HIGHLIGHT] + [ord(c) for c in new] + [COLOR, 0x0001]
            elif len(new) <= len(old):
                after = [ord(c) for c in new] + [0x20] * (len(old) - len(new))
            else:
                raise SystemExit(f'{language}: "{new}" is longer than "{old}"')
            edits.append(('', start * 2, struct.pack(f'<{len(old)}H', *units[start:start + len(old)]),
                          struct.pack(f'<{len(after)}H', *after)))
            report.append((language, old + ' (plain)', new))
    return edits


# ------------------------------------------------------------------ the set

def write_pack(targets: list[Target], out: Path) -> int:
    images, image_index = [], {}
    body = bytearray()
    for t in targets:
        for r in t.regions:
            raw = r.image.tobytes()
            key = (r.image.size, hashlib.sha256(raw).digest())
            if key not in image_index:
                image_index[key] = len(images)
                images.append((r.image.size, zlib.compress(raw, 9)))

    def string(text: str) -> bytes:
        b = text.encode('utf-8')
        return struct.pack('<H', len(b)) + b
    for t in targets:
        body += string(t.archive) + string(t.entry) + struct.pack('<II', len(t.data), zlib.crc32(t.data))
        body += struct.pack('<I', len(t.regions))
        for r in t.regions:
            key = (r.image.size, hashlib.sha256(r.image.tobytes()).digest())
            body += string(r.member) + struct.pack('<I4HI', r.texture, *r.rect, image_index[key])
        body += struct.pack('<I', len(t.words))
        for member, offset, before, after in t.words:
            body += string(member) + struct.pack('<IH', offset, len(before)) + before + after
    head = bytearray(b'CFBXPRM1') + struct.pack('<I', len(images))
    for (w, h), packed in images:
        head += struct.pack('<HHI', w, h, len(packed)) + packed
    head += struct.pack('<I', len(targets)) + body
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_suffix('.tmp')
    tmp.write_bytes(head)
    tmp.replace(out)
    return len(images)


def preview_sheet(rows: list, path: Path, scale: int = 2):
    if not rows:
        return
    cw = max(max(c.width, g.width) for _, _, c, g, _ in rows) * scale * 2 + 24
    ch = max(max(c.height, g.height) for _, _, c, g, _ in rows) * scale + 22
    cols = max(1, 1600 // cw)
    sheet = Image.new('RGBA', (cols * cw, ((len(rows) + cols - 1) // cols) * ch), (60, 60, 60, 255))
    d = ImageDraw.Draw(sheet)
    for n, (name, label, crop, image, box) in enumerate(rows):
        x, y = (n % cols) * cw, (n // cols) * ch
        after = crop.copy()
        after.paste(Image.new('RGBA', image.size, (0, 0, 0, 0)), box[:2])
        after.alpha_composite(image, box[:2])
        for i, im in enumerate((crop, after)):
            big = im.resize((im.width * scale, im.height * scale), Image.NEAREST)
            bg = Image.new('RGBA', big.size, (34, 70, 40, 255))
            sheet.alpha_composite(Image.alpha_composite(bg, big), (x + 4 + i * (cw // 2), y + 18))
        d.text((x + 4, y + 2), label[:40], fill=(255, 255, 0, 255))
    sheet.save(path)


def preview_atlas(sheet: bytes, regions: list[Region], path: Path):
    """Each changed texture of a sheet, before and after, on one picture."""
    textures, _ = fmt.spd_parse(sheet)
    for t in textures:
        mine = [r for r in regions if r.texture == t.id]
        if not mine:
            continue
        before = fmt.dds_image(sheet[t.offset:t.offset + t.size])
        after = before.copy()
        for r in mine:
            after.paste(r.image, r.rect[:2])
        pair = Image.new('RGBA', (before.width * 2 + 16, before.height), (34, 70, 40, 255))
        pair.alpha_composite(before, (0, 0))
        pair.alpha_composite(after, (before.width + 16, 0))
        pair.thumbnail((2400, 1200))
        pair.save(path.with_name(f'{path.stem}_t{t.id}.png'))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True, type=Path, help='prepared game folder (read only)')
    ap.add_argument('--rasterizer', required=True, type=Path)
    ap.add_argument('--out', type=Path, default=OUT)
    ap.add_argument('--preview-dir', type=Path)
    args = ap.parse_args()
    if args.preview_dir:
        preview = args.preview_dir.resolve()
        if ROOT in (preview, *preview.parents) or args.game.resolve() in (preview, *preview.parents):
            raise SystemExit('--preview-dir must be outside the repository and the game folder')
        preview.mkdir(parents=True, exist_ok=True)
    art, masks = controller_art(args.rasterizer)
    targets, glyph_rows, word_rows = [], [], []
    for archive in ARCHIVES:
        cpk = fmt.Cpk(args.game / archive)
        for key, entry in sorted(cpk.entries.items()):
            path = entry.path
            if key in TUTORIALS:
                data = cpk.read(path)
                w, h, mips, fourcc = fmt.dds_header(data)
                if (w, h, fourcc) != (1024, 1024, b'DXT5') or mips > 1:
                    raise SystemExit(f'{path}: unexpected texture {w}x{h} {fourcc}')
                label, side = TUTORIALS[key]
                picture = tutorial_picture(art, highlight_mask(masks, label, side))
                targets.append(Target(archive, path, data, [Region('', 0, (0, 0, 1024, 1024), picture)]))
                if args.preview_dir:
                    before = fmt.dds_image(data)
                    pair = Image.new('RGBA', (2048, 1024), (34, 70, 40, 255))
                    pair.alpha_composite(before, (0, 0))
                    pair.alpha_composite(picture, (1024, 0))
                    pair.save(preview / f'tutorial_{Path(path).stem}.png')
            elif MESSAGES.match(path):
                data = cpk.read(path)
                edits = word_edits(data, language_of(path), word_rows)
                if edits:
                    targets.append(Target(archive, path, data, words=edits))
            elif SHEETS.match(path) and not key.startswith('test/'):
                data = cpk.read(path)
                rows: list = []
                if data[:4] == b'SPR0':
                    regions = sheet_regions(data, '', rows)
                elif key.endswith('.pac'):
                    regions = []
                    for name, (off, size) in fmt.pac_members(data).items():
                        if data[off:off + 4] == b'SPR0':
                            regions += sheet_regions(data[off:off + size], name, rows)
                else:
                    regions = []
                    for name, (off, size) in fmt.apk_members(data).items():
                        member = data[off:off + size]
                        member = fmt.zzz1_decompress(member) if member[:4] == b'ZZZ1' else member
                        if member[:4] == b'SPR0':
                            regions += sheet_regions(member, name, rows)
                if regions:
                    targets.append(Target(archive, path, data, regions))
                    glyph_rows += [(path,) + r for r in rows]
                    if args.preview_dir and not re.search(r'(^|/)[FGIS]_|_[FGIS]/|/[FGIS]/', path):
                        preview_sheet(rows, preview / ('glyphs_' + re.sub(r'\W+', '_', path) + '.png'))
                        if data[:4] == b'SPR0':
                            preview_atlas(data, regions, preview / ('atlas_' + re.sub(r'\W+', '_', path) + '.png'))
    count = write_pack(targets, args.out)
    if args.preview_dir:
        full = Image.new('RGBA', art.size, (34, 70, 40, 255))
        full.alpha_composite(art)
        full.save(preview / 'xbox_controller.png')
        for name, (label, side) in TUTORIALS.items():
            tutorial_picture(art, highlight_mask(masks, label, side)).save(preview / f'xbox_{Path(name).stem}_alone.png')
    regions = sum(len(t.regions) for t in targets)
    words = sum(len(t.words) for t in targets)
    print(f'{args.out}: {len(targets)} entries, {regions} texture regions, {count} images, {words} words, '
          f'{args.out.stat().st_size} bytes')
    for language, old, new in sorted(set(word_rows)):
        print(f'  {language}: "{old}" -> "{new}"')


if __name__ == '__main__':
    main()
