"""Catherine: Full Body containers, read-only: CRI CPK archives, Atlus PAC and APK packs, ZZZ1 chunks, SPR0 sprite sheets,
DDS textures and the UTF-16 message files. Mirrors launcher/prompt_archive.cpp. Development tool; never run by players."""
from __future__ import annotations

import io
import struct
import zlib
from dataclasses import dataclass
from pathlib import Path

STORAGE_MASK, STORAGE_CONSTANT, STORAGE_PERROW = 0xF0, 0x30, 0x50
TYPE_MASK, TYPE_STRING, TYPE_DATA = 0x0F, 0x0A, 0x0B
TYPE_FMT = {0: '>B', 1: '>b', 2: '>H', 3: '>h', 4: '>I', 5: '>i', 6: '>Q', 7: '>q', 8: '>f'}
TYPE_SIZES = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 8, 7: 8, 8: 4}


def crypt_utf(packet: bytes) -> bytes:
    out = bytearray(len(packet))
    m = 0x5F
    for i, b in enumerate(packet):
        out[i] = b ^ m
        m = (m * 0x15) & 0xFF
    return bytes(out)


class UtfTable:
    def __init__(self, packet: bytes):
        if packet[:4] != b'@UTF':
            packet = crypt_utf(packet)
            if packet[:4] != b'@UTF':
                raise ValueError('not a @UTF table')
        rows_off, strings_off, data_off, _, ncols, row_len, nrows = struct.unpack_from('>IIIIHHI', packet, 8)
        rows_off, strings_off, data_off = rows_off + 8, strings_off + 8, data_off + 8

        def string_at(off):
            end = packet.index(b'\0', strings_off + off)
            return packet[strings_off + off:end].decode('utf-8', 'replace')
        pos, columns = 32, []
        for _ in range(ncols):
            flags = packet[pos]
            name = string_at(struct.unpack_from('>I', packet, pos + 1)[0])
            pos += 5
            const = None
            if flags & STORAGE_MASK == STORAGE_CONSTANT:
                const, pos = self._value(packet, pos, flags & TYPE_MASK, string_at, data_off)
            columns.append((name, flags, const))
        self.rows = []
        for r in range(nrows):
            pos, row = rows_off + r * row_len, {}
            for name, flags, const in columns:
                if flags & STORAGE_MASK == STORAGE_PERROW:
                    row[name], pos = self._value(packet, pos, flags & TYPE_MASK, string_at, data_off)
                else:
                    row[name] = const if const is not None else 0
            self.rows.append(row)

    @staticmethod
    def _value(packet, pos, typ, string_at, data_off):
        if typ == TYPE_STRING:
            return string_at(struct.unpack_from('>I', packet, pos)[0]), pos + 4
        if typ == TYPE_DATA:
            off, size = struct.unpack_from('>II', packet, pos)
            return packet[data_off + off:data_off + off + size], pos + 8
        return struct.unpack_from(TYPE_FMT[typ], packet, pos)[0], pos + TYPE_SIZES[typ]


def _section(f, offset: int, magic: bytes) -> UtfTable:
    f.seek(offset)
    head = f.read(16)
    if head[:4] != magic:
        raise ValueError(f'expected {magic!r} at {offset:#x}')
    return UtfTable(f.read(struct.unpack_from('<Q', head, 8)[0]))


def crilayla_decompress(data: bytes) -> bytes:
    if data[:8] != b'CRILAYLA':
        raise ValueError('not CRILAYLA')
    out_size, header_off = struct.unpack_from('<II', data, 8)
    out = bytearray(out_size + 0x100)
    out[:0x100] = data[0x10 + header_off:0x10 + header_off + 0x100]
    src = data[0x10:0x10 + header_off]
    in_pos, bits_left, bit_buf = len(src) - 1, 0, 0

    def bits(n):
        nonlocal in_pos, bits_left, bit_buf
        value = 0
        while n:
            if bits_left == 0:
                bit_buf, in_pos, bits_left = src[in_pos], in_pos - 1, 8
            take = min(bits_left, n)
            value = (value << take) | ((bit_buf >> (bits_left - take)) & ((1 << take) - 1))
            bits_left -= take
            n -= take
        return value
    out_pos, written, levels = out_size + 0x100 - 1, 0, (2, 3, 5, 8)
    while written < out_size:
        if bits(1):
            offset, length, level = bits(13) + 3, 3, 0
            while True:
                nbits = levels[level] if level < 4 else 8
                more = bits(nbits)
                length += more
                if more != (1 << nbits) - 1:
                    break
                level = min(level + 1, 4)
            for _ in range(length):
                out[out_pos] = out[out_pos + offset]
                out_pos -= 1
            written += length
        else:
            out[out_pos] = bits(8)
            out_pos -= 1
            written += 1
    return bytes(out)


@dataclass
class CpkEntry:
    path: str
    size: int
    extract_size: int
    offset: int


class Cpk:
    def __init__(self, path: Path):
        self.path = Path(path)
        with open(self.path, 'rb') as f:
            header = _section(f, 0, b'CPK ').rows[0]
            toc_offset = header.get('TocOffset') or 0
            content = header.get('ContentOffset') or 0
            toc = _section(f, toc_offset, b'TOC ')
        base = min(toc_offset, 0x800)
        base = min(content, base) if content else base
        self.entries = {}
        for r in toc.rows:
            d, n = r.get('DirName', ''), r.get('FileName', '')
            p = f'{d}/{n}' if d else n
            self.entries[p.lower()] = CpkEntry(p, r['FileSize'], r.get('ExtractSize', r['FileSize']), base + r['FileOffset'])

    def read(self, path: str) -> bytes:
        e = self.entries[path.lower()]
        with open(self.path, 'rb') as f:
            f.seek(e.offset)
            data = f.read(e.size)
        return crilayla_decompress(data) if data[:8] == b'CRILAYLA' else data


def pac_members(d: bytes) -> dict[str, tuple[int, int]]:
    members, pos = {}, 0
    while pos + 256 <= len(d):
        name = d[pos:pos + 252].split(b'\0')[0].decode('latin1')
        if not name:
            break
        size = struct.unpack_from('<I', d, pos + 252)[0]
        members[name] = (pos + 256, size)
        pos = (pos + 256 + size + 63) & ~63
    return members


def apk_members(d: bytes) -> dict[str, tuple[int, int]]:
    _, count, table, _ = struct.unpack_from('<4I', d, 0)
    members = {}
    for i in range(count):
        e = table + i * 0xB0
        name = d[e:e + 0x80].split(b'\0')[0].decode('latin1')
        members[name] = (struct.unpack_from('<I', d, e + 0x98)[0], struct.unpack_from('<I', d, e + 0x80)[0])
    return members


def zzz1_decompress(d: bytes) -> bytes:
    _, _, size, chunks, _ = struct.unpack_from('<5I', d, 4)
    base, out = 0x20 + chunks * 16, bytearray()
    for i in range(chunks):
        stored, off = struct.unpack_from('<II', d, 0x20 + i * 16)
        out += zlib.decompress(d[base + off:base + off + stored])
    if len(out) != size:
        raise ValueError('ZZZ1 size mismatch')
    return bytes(out)


@dataclass
class SpdTexture:
    id: int
    offset: int
    size: int
    width: int
    height: int


@dataclass
class SpdSprite:
    id: int
    texture: int
    rect: tuple[int, int, int, int]
    name: str


def spd_parse(d: bytes) -> tuple[list[SpdTexture], list[SpdSprite]]:
    if d[:4] != b'SPR0':
        raise ValueError('not SPR0')
    tex_count, spr_count = struct.unpack_from('<HH', d, 0x14)
    tex_off, spr_off = struct.unpack_from('<II', d, 0x18)
    textures = []
    for i in range(tex_count):
        tid, _, off, size, w, h = struct.unpack_from('<6I', d, tex_off + i * 0x30)
        textures.append(SpdTexture(tid, off, size, w, h))
    sprites = []
    for i in range(spr_count):
        e = spr_off + i * 0xA0
        sid, tex = struct.unpack_from('<II', d, e)
        rect = struct.unpack_from('<4i', d, e + 0x20)
        name = d[e + 0x70:e + 0xA0].split(b'\0')[0].decode('cp932', 'replace')
        sprites.append(SpdSprite(sid, tex, tuple(rect), name))
    return textures, sprites


def dds_header(d: bytes) -> tuple[int, int, int, bytes]:
    if d[:4] != b'DDS ':
        raise ValueError('not DDS')
    h, w = struct.unpack_from('<II', d, 12)
    return w, h, struct.unpack_from('<I', d, 28)[0], d[84:88]


def dds_image(d: bytes):
    from PIL import Image
    return Image.open(io.BytesIO(d)).convert('RGBA')
