"""Finds the letters of the game's baked-text artwork, to write the numeric recipes of localization/pt-BR/artwork/*.json.

  py artwork_glyphs.py GAME "Base.cpk::config/config_03.spd" S 1 40 448 394 172 [--slant 0.45] [--base 600] [--png out.png]

Prints the connected ink components (alpha above --ink) of the region of texture TEX in the LANG variant (E, F, G, I, S)
with their bounding boxes, pixel counts and sheared column spans (x + slant * (y - base), the column a recipe cuts
on), and optionally writes the region enlarged with a column ruler. An entry may name an APK member: "a.APK|member"
(a variant's member is the one whose name ends with it); TEX of a GFS0 model is its texture's index from 1.
Reads the game files only; nothing it prints is pixels.
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "prompts"))
import cfb_formats as fmt  # noqa: E402


def variant_path(cpk, path, lang):
    if lang == "E":
        return path
    d, f = path.rsplit("/", 1)
    for cand in (f"{d}/{lang}_{f}", f"{d}/{lang}/{f}", f"{d}_{lang}/{f}"):
        if cand.lower() in cpk.entries:
            return cpk.entries[cand.lower()].path
    raise SystemExit(f"no {lang} variant of {path}")


def texture(game, key, lang, tex):
    archive, entry = key.split("::")
    member = None
    if "|" in entry:
        entry, member = entry.split("|")
    cpk = fmt.Cpk(Path(game) / "data" / archive)
    data = cpk.read(variant_path(cpk, entry, lang))
    if member:
        at, size = next(v for k, v in fmt.apk_members(data).items() if k.lower().endswith(member.lower()))
        data = data[at:at + size]
        if data[:4] == b"ZZZ1":
            data = fmt.zzz1_decompress(data)
    if data[:4] == b"SPR0":
        t = next(t for t in fmt.spd_parse(data)[0] if t.id == tex)
        data = data[t.offset:t.offset + t.size]
    elif data[:4] == b"GFS0":
        data = gmd_texture(data, tex)
    return fmt.dds_image(data)


def gmd_texture(g, index):
    """The DDS of texture `index` (from 1) of a GFS0 model's texture chunk."""
    import struct
    at = 0x24
    for i in range(1, struct.unpack_from(">I", g, 0x20)[0] + 1):
        n = struct.unpack_from(">H", g, at)[0]
        at += 2 + n + 2
        size = struct.unpack_from(">I", g, at)[0]
        at += 4
        if i == index:
            return g[at:at + size]
        at += size + 4
    raise SystemExit(f"no texture {index} in the model")


def components(alpha, w, h, ink):
    seen = bytearray(w * h)
    found = []
    for start in range(w * h):
        if seen[start] or alpha[start] <= ink:
            continue
        seen[start] = 1
        stack, pixels = [start], []
        while stack:
            p = stack.pop()
            pixels.append(p)
            x, y = p % w, p // w
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    nx, ny = x + dx, y + dy
                    if 0 <= nx < w and 0 <= ny < h:
                        q = ny * w + nx
                        if not seen[q] and alpha[q] > ink:
                            seen[q] = 1
                            stack.append(q)
        found.append(pixels)
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("game")
    ap.add_argument("key")
    ap.add_argument("lang")
    ap.add_argument("tex", type=int)
    ap.add_argument("rect", type=int, nargs=4)
    ap.add_argument("--slant", type=float, default=0.0)
    ap.add_argument("--base", type=int)
    ap.add_argument("--ink", type=int, default=24)
    ap.add_argument("--min", type=int, default=4)
    ap.add_argument("--png")
    ap.add_argument("--zoom", type=int, default=2)
    ap.add_argument("--grid", action="store_true", help="draw the sheared columns every 10 pixels")
    ap.add_argument("--bands", action="store_true", help="tint the ink by sheared column, alternating every 10")
    ap.add_argument("--cuts", default="", help="comma-separated sheared columns to draw")
    a = ap.parse_args()
    x0, y0, w, h = a.rect
    base = a.base if a.base is not None else y0 + h
    im = texture(a.game, a.key, a.lang, a.tex).crop((x0, y0, x0 + w, y0 + h))
    alpha = im.getchannel("A").tobytes()
    rows = []
    for pixels in components(alpha, w, h, a.ink):
        if len(pixels) < a.min:
            continue
        xs = [p % w + x0 for p in pixels]
        ys = [p // w + y0 for p in pixels]
        cols = [x + a.slant * (y - base) for x, y in zip(xs, ys)]
        rows.append((min(cols), max(cols), min(xs), min(ys), max(xs), max(ys), len(pixels)))
    for c0, c1, bx0, by0, bx1, by1, n in sorted(rows):
        print(f"cols {c0:7.1f}..{c1:7.1f}  box x {bx0}..{bx1} y {by0}..{by1}  px {n}")
    # Ink per sheared column: the thin places between letters are where a recipe cuts.
    counts = {}
    for i, v in enumerate(alpha):
        if v > a.ink:
            c = int(i % w + x0 + a.slant * (i // w + y0 - base))
            counts[c] = counts.get(c, 0) + 1
    if counts:
        line = []
        for c in range(min(counts), max(counts) + 1):
            line.append(f"{c}:{counts.get(c, 0)}")
        print("ink per column:", " ".join(line))
    if a.png:
        from PIL import Image, ImageDraw
        z = a.zoom
        bg = Image.new("RGBA", im.size, (40, 90, 40, 255))
        bg.alpha_composite(im)
        if a.bands:
            # Ink tinted by its sheared column, alternating every 10 columns, a band's first column written below it.
            px = bg.load()
            for i, v in enumerate(alpha):
                if v > a.ink:
                    x, y = i % w, i // w
                    band = int((x + x0 + a.slant * (y + y0 - base)) // 10)
                    r, g, b, _ = px[x, y]
                    px[x, y] = (r, g // 2, b // 3, 255) if band % 2 else (r // 3, g // 2, b, 255)
        out = Image.new("RGB", (w * z, h * z + 32), (0, 0, 0))
        out.paste(bg.convert("RGB").resize((w * z, h * z), Image.NEAREST), (0, 16))
        d = ImageDraw.Draw(out)
        for col in (int(c) for c in a.cuts.split(",") if c):
            top, bottom = (col - a.slant * (y0 - base) - x0) * z, (col - a.slant * (y0 + h - base) - x0) * z
            d.line([(top, 16), (bottom, 16 + h * z)], fill=(255, 255, 0), width=1)
            d.text((top + 2, 17), str(col), fill=(255, 255, 0))
        # Sheared columns along the bottom row.
        for col in range(int(x0 - a.slant * (y0 + h - base)) // 10 * 10, x0 + w + 200, 10):
            px_ = (col - a.slant * (y0 + h - 1 - base) - x0) * z
            if 0 <= px_ < w * z:
                d.line([(px_, h * z + 16), (px_, h * z + (22 if col % 50 else 26))], fill=(0, 255, 255))
                if col % 50 == 0:
                    d.text((px_ + 1, h * z + 20), str(col), fill=(0, 255, 255))
        for x in range(x0 - x0 % 10, x0 + w, 10):
            px = (x - x0) * z
            d.line([(px, 10 if x % 50 else 4), (px, 15)], fill=(255, 255, 0))
            if x % 50 == 0:
                d.text((px + 1, 0), str(x), fill=(255, 255, 0))
            if a.grid:
                # The sheared column x through the region: x + slant * (y - base) = const.
                top, bottom = (x - a.slant * (y0 - base) - x0) * z, (x - a.slant * (y0 + h - base) - x0) * z
                d.line([(top, 16), (bottom, 16 + h * z)], fill=(255, 0, 0) if x % 50 == 0 else (120, 60, 60))
        cuts = [int(c) for c in a.cuts.split(",") if c]
        if len(cuts) > 1:
            # Each stretch between two cuts alone, as a recipe's piece takes it, side by side under the region.
            strip = Image.new("RGB", (len(cuts) * (w * z // 3 + 8), h * z // 2 + 14), (0, 0, 0))
            sd = ImageDraw.Draw(strip)
            px = im.load()
            for k in range(len(cuts) - 1):
                piece = Image.new("RGBA", im.size, (40, 90, 40, 255))
                pp = piece.load()
                for y in range(h):
                    for x in range(w):
                        col = x + x0 + a.slant * (y + y0 - base)
                        if cuts[k] <= col < cuts[k + 1] and px[x, y][3] > 0:
                            r, g, b, al = px[x, y]
                            pp[x, y] = tuple((c * al + bgc * (255 - al)) // 255 for c, bgc in zip((r, g, b), (40, 90, 40))) + (255,)
                box = Image.new("L", im.size, 0)
                bp = box.load()
                for y in range(h):
                    for x in range(w):
                        col = x + x0 + a.slant * (y + y0 - base)
                        bp[x, y] = 255 if cuts[k] <= col < cuts[k + 1] and px[x, y][3] > 0 else 0
                bb = box.getbbox()
                if not bb:
                    continue
                crop = piece.crop(bb).convert("RGB")
                crop = crop.resize((max(1, crop.width * z // 2), max(1, crop.height * z // 2)), Image.NEAREST)
                at = k * (w * z // 3 + 8)
                strip.paste(crop, (at, 14))
                sd.text((at, 0), f"{cuts[k]}-{cuts[k + 1]}", fill=(255, 255, 0))
            full = Image.new("RGB", (max(out.width, strip.width), out.height + strip.height), (0, 0, 0))
            full.paste(out, (0, 0))
            full.paste(strip, (0, out.height))
            out = full
        out.save(a.png)


main()
