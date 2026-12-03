"""Lossless readers and rebuilders for Catherine: Full Body binary text containers.

Formats handled:
- BMD (0x12345678): Atlus UTF-16LE message archive with 0xD8xx-0xDBxx control codes and Atlus relocation table.
- BF  (FLW0): Atlus FlowScript with an embedded BMD in section 3.
- PAC: 252-byte name + u32 size + 64-byte aligned member pack.
- EX2B (S2B\\0): Keyfree database table with UTF-16LE string pool.
- MailData.DAT / MailData_rin.DAT: Fixed-width 0x65D0-byte records with 0xFEFE-padded UTF-16LE fields.
- NetworkMessage.bin: Versioned ID-offset table with null-terminated UTF-8 strings.
"""
from __future__ import annotations

import re
import struct
from dataclasses import dataclass
from typing import Iterable

BMD_MAGIC = 0x12345678
BMD_BASE = 0x18
CONTROL_RE = re.compile(r"\{([0-9A-F]{4})(?::([0-9A-F]{4}(?:,[0-9A-F]{4})*))?\}")


# --- Control-code-aware UTF-16LE text codec ---

def decode_bmd_text(raw: bytes) -> str:
    out: list[str] = []
    i = 0
    n = len(raw)
    while i + 1 < n:
        u = struct.unpack_from("<H", raw, i)[0]
        i += 2
        if u == 0:
            break
        if 0xD800 <= u <= 0xDBFF:
            argc = (u >> 8) - 0xD8
            args = []
            for _ in range(argc):
                if i + 1 < n:
                    args.append(struct.unpack_from("<H", raw, i)[0])
                    i += 2
            if args:
                out.append(f"{{{u:04X}:" + ",".join(f"{a:04X}" for a in args) + "}")
            else:
                out.append(f"{{{u:04X}}}")
        elif u == 0x000A:
            out.append("\n")
        elif u == 0x007B:  # literal '{'
            out.append("{{")
        elif u == 0x007D:  # literal '}'
            out.append("}}")
        else:
            out.append(chr(u))
    return "".join(out)


def bmd_units(text: str) -> int:
    """UTF-16 units of the text, without its terminator; counts every character, even one that cannot be written."""
    units = 0
    i = 0
    while i < len(text):
        if text.startswith("{{", i) or text.startswith("}}", i):
            i += 2
        elif text[i] == "{" and (m := CONTROL_RE.match(text, i)):
            units += (int(m.group(1), 16) >> 8) - 0xD8
            i = m.end()
        else:
            i += 1
        units += 1
    return units


def encode_bmd_text(text: str) -> bytes:
    units: list[int] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "{":
            if i + 1 < n and text[i + 1] == "{":
                units.append(0x007B)
                i += 2
                continue
            m = CONTROL_RE.match(text, i)
            if not m:
                raise ValueError(f"Malformed control code at offset {i}: {text[i:i+20]!r}")
            code = int(m.group(1), 16)
            if not (0xD800 <= code <= 0xDBFF):
                raise ValueError(f"Control code {code:#06x} outside 0xD800-0xDBFF")
            expected_args = (code >> 8) - 0xD8
            args = [int(x, 16) for x in m.group(2).split(",")] if m.group(2) else []
            if len(args) != expected_args:
                raise ValueError(f"Control code {code:04X} expects {expected_args} args, got {len(args)}")
            units.append(code)
            units.extend(args)
            i = m.end()
            continue
        if ch == "}":
            if i + 1 < n and text[i + 1] == "}":
                units.append(0x007D)
                i += 2
                continue
            raise ValueError(f"Unescaped '}}' at offset {i}")
        if ch == "\n":
            units.append(0x000A)
        else:
            cp = ord(ch)
            if cp > 0xFFFF or (0xD800 <= cp <= 0xDFFF):
                raise ValueError(f"Unsupported BMP codepoint U+{cp:04X} in BMD text")
            units.append(cp)
        i += 1
    units.append(0)
    return struct.pack(f"<{len(units)}H", *units)


def extract_control_codes(text: str) -> list[str]:
    return [m.group(0) for m in CONTROL_RE.finditer(text)]


# --- Atlus BMD relocation table ---

def encode_bmd_relocs(addrs: list[int]) -> bytes:
    """Encode sorted pointer addresses (relative to BMD_BASE = 0x18) into Atlus compressed reloc bytes."""
    if not addrs:
        return b""
    out = bytearray()
    prev = 0
    i = 0
    n = len(addrs)
    while i < n:
        delta = addrs[i] - prev
        if delta < 0 or (delta & 1) != 0:
            raise ValueError(f"Invalid reloc delta {delta} at index {i}")
        # Check for consecutive +4 pointer runs when not the first entry.
        if i > 0 and delta == 4:
            run = 1
            while i + run < n and addrs[i + run] - addrs[i + run - 1] == 4:
                run += 1
            if run >= 2:
                while run >= 2:
                    chunk = min(run, 33)  # (0xFF >> 3) + 2 = 33
                    out.append(((chunk - 2) << 3) | 7)
                    prev += chunk * 4
                    i += chunk
                    run -= chunk
                continue
        if delta <= 0x1FC:
            out.append(delta >> 1)
        else:
            # 2-byte extended delta: bit 0 set, (b & 7) != 7; value = ((b & 0xFE) + (b2 << 8))
            # Atlus stores delta >> 1 shifted left by 1 with bit 0 = 1? Wait: let's encode standard Atlus 2-byte:
            val = delta
            lo = (val & 0xFE) | 1
            hi = (val >> 8) & 0xFF
            if (lo & 7) == 7:
                # Split into a small step + remainder so (lo & 7) != 7.
                step = 0x1FC
                out.append(step >> 1)
                prev += step
                continue
            out.append(lo)
            out.append(hi)
        prev = addrs[i]
        i += 1
    return bytes(out)


@dataclass
class BmdEntry:
    index: int
    kind: int  # 0 = dialogue, 1 = selection
    name: str
    speaker_id: int  # the u16 after the page count (a selection's is 0)
    unk0: int
    unk1: int  # selection: the text size word after the pointer table
    pages: list[str]  # the first line of each page
    raw_tail_pad: int = 0
    # The lines after the first of each page, up to and including the {D821} that ends it.
    extra: list[list[str]] | None = None
    # The text as read, to keep a selection's size word in step with the translation.
    original_units: int | None = None
    # An entry whose pages all lie in its own block is copied as it was while its text is unchanged.
    block: bytes | None = None
    block_pos: int = 0
    block_slots: tuple[int, ...] = ()
    original_lines: list[list[str]] | None = None

    def page_lines(self, k: int) -> list[str]:
        return [self.pages[k]] + (self.extra[k] if self.extra else [])

    def text_units(self) -> int:
        return sum(bmd_units(line) + 1 for k in range(len(self.pages)) for line in self.page_lines(k))


@dataclass
class BmdFile:
    version: int
    speakers: list[str]
    entries: list[BmdEntry]
    speaker_table_after_entries: bool = True


def _scan_utf16_z(data: bytes, start: int, limit: int) -> bytes:
    cur = start
    while cur + 1 < limit:
        u = struct.unpack_from("<H", data, cur)[0]
        cur += 2
        if u == 0:
            break
        if 0xD800 <= u <= 0xDBFF:
            cur += ((u >> 8) - 0xD8) * 2
    return data[start:cur]


PAGE_END = 0xD821


def scan_page(data: bytes, start: int, limit: int) -> list[str]:
    """The lines of one page: NUL-separated, ending with the {D821} the game's reader stops at (or at `limit`)."""
    lines: list[str] = []
    start += start % 2  # a selection's later options point one byte into the NUL before them; the game reads the text
    seg = cur = start
    ended = False
    while cur + 1 < limit:
        u = struct.unpack_from("<H", data, cur)[0]
        cur += 2
        if u == 0:
            lines.append(decode_bmd_text(data[seg:cur]))
            seg = cur
        elif 0xD800 <= u <= 0xDBFF:
            cur += ((u >> 8) - 0xD8) * 2
            if u == PAGE_END:
                lines.append(decode_bmd_text(data[seg:cur]))
                ended = True
                break
    if not ended:
        if seg + 1 < cur:
            lines.append(decode_bmd_text(data[seg:cur]))
        while len(lines) > 1 and lines[-1] == "":
            lines.pop()
    return lines or [""]


def parse_bmd(data: bytes) -> BmdFile:
    if len(data) < 0x28:
        raise ValueError("BMD too short")
    magic, version, _pad, fsize, rel_off, rel_sz, _hdr_sz, count = struct.unpack_from("<8I", data, 0)
    if magic != BMD_MAGIC:
        raise ValueError(f"Bad BMD magic {magic:#010x}")
    if fsize > len(data) or rel_off + rel_sz > len(data):
        raise ValueError("BMD header out of range")
    spk_off, spk_cnt = struct.unpack_from("<II", data, 0x20)
    speakers: list[str] = []
    if spk_cnt > 0:
        spk_ptrs = struct.unpack_from(f"<{spk_cnt}I", data, BMD_BASE + spk_off)
        for sp in spk_ptrs:
            p = BMD_BASE + sp
            end = p
            while end + 1 < rel_off and struct.unpack_from("<H", data, end)[0] != 0:
                end += 2
            speakers.append(data[p:end].decode("utf-16le", "replace"))
    entry_offs = struct.unpack_from(f"<{count}I", data, 0x28)
    # Every offset something points at: a page runs to the next one, so lines after the first stay with it.
    starts = {rel_off, BMD_BASE + spk_off}
    if spk_cnt > 0:
        starts.update(BMD_BASE + s for s in struct.unpack_from(f"<{spk_cnt}I", data, BMD_BASE + spk_off))
    layouts = []
    for idx, eo in enumerate(entry_offs):
        p = BMD_BASE + eo
        kind = struct.unpack_from("<I", data, p)[0]
        if kind == 0:
            page_cnt, spk_id = struct.unpack_from("<HH", data, p + 36)
            offs = struct.unpack_from(f"<{page_cnt}I", data, p + 40)
            layouts.append((idx, 0, p, spk_id, 0, 0, offs))
        elif kind == 1:
            opt_cnt, spk_id = struct.unpack_from("<HH", data, p + 36)
            offs = struct.unpack_from(f"<{opt_cnt}I", data, p + 40)
            unk1 = struct.unpack_from("<I", data, p + 40 + 4 * opt_cnt)[0]
            layouts.append((idx, 1, p, spk_id, 0, unk1, offs))
        else:
            raise ValueError(f"Unknown BMD entry kind {kind} at index {idx}")
        starts.add(p)
        starts.update(BMD_BASE + o for o in offs)
    ordered = sorted(starts)
    # Where an entry's block ends: the next entry, or the speaker table and strings, or the relocation table.
    bounds = {BMD_BASE + eo for eo in entry_offs} | {rel_off, BMD_BASE + spk_off}
    if spk_cnt > 0:
        bounds |= {BMD_BASE + s for s in struct.unpack_from(f"<{spk_cnt}I", data, BMD_BASE + spk_off)}
    bounds = sorted(bounds)

    def lines_at(offset: int) -> list[str]:
        start = BMD_BASE + offset
        return scan_page(data, start, min(next((s for s in ordered if s > start), rel_off), rel_off))

    entries: list[BmdEntry] = []
    for idx, kind, p, spk_id, unk0, unk1, offs in layouts:
        name = data[p + 4:p + 36].split(b"\0", 1)[0].decode("ascii", "replace")
        lines = [lines_at(o) for o in offs]
        entry = BmdEntry(idx, kind, name, spk_id, unk0, unk1, [ln[0] for ln in lines], extra=[ln[1:] for ln in lines])
        entry.original_units = entry.text_units()
        entry.original_lines = [entry.page_lines(k) for k in range(len(offs))]
        end = next((b for b in bounds if b > p), rel_off)
        header_end = p + 40 + 4 * len(offs) + (4 if kind == 1 else 0)
        if all(header_end <= BMD_BASE + o < end for o in offs):
            entry.block, entry.block_pos = data[p:end], p
            entry.block_slots = tuple(40 + 4 * k for k in range(len(offs)))
        entries.append(entry)
    return BmdFile(version=version, speakers=speakers, entries=entries)


def build_bmd(bmd: BmdFile) -> bytes:
    """Rebuild a valid Catherine BMD with recomputed offsets and Atlus relocation table."""
    count = len(bmd.entries)
    relocs: list[int] = [0x00, 0x08]  # 0x18 (entry table ptr) and 0x20 (speaker table ptr)
    for i in range(count):
        relocs.append(0x10 + i * 4)  # 0x28 + i*4

    # Reserve header (0x28) + entry offset table (count * 4), aligned to 4.
    body_start = 0x28 + count * 4
    buf = bytearray(body_start)
    entry_offs: list[int] = []

    for e in bmd.entries:
        while len(buf) & 3:
            buf.append(0)
        entry_pos = len(buf)
        entry_offs.append(entry_pos - BMD_BASE)
        if e.block is not None and e.original_lines == [e.page_lines(k) for k in range(len(e.pages))]:
            block = bytearray(e.block)
            for slot in e.block_slots:
                struct.pack_into("<I", block, slot, struct.unpack_from("<I", block, slot)[0] + entry_pos - e.block_pos)
                relocs.append(entry_pos + slot - BMD_BASE)
            buf += block
            continue
        name_bytes = e.name.encode("ascii")[:32].ljust(32, b"\x00")
        page_blobs = [b"".join(encode_bmd_text(line) for line in e.page_lines(k)) for k in range(len(e.pages))]
        if e.kind == 0:
            buf += struct.pack("<I", 0)
            buf += name_bytes
            buf += struct.pack("<HH", len(page_blobs), e.speaker_id)
            ptr_table_pos = len(buf)
            buf += b"\x00" * (4 * len(page_blobs))
            for pi, blob in enumerate(page_blobs):
                relocs.append((ptr_table_pos + pi * 4) - BMD_BASE)
                struct.pack_into("<I", buf, ptr_table_pos + pi * 4, len(buf) - BMD_BASE)
                buf += blob
        elif e.kind == 1:
            buf += struct.pack("<I", 1)
            buf += name_bytes
            buf += struct.pack("<HH", len(page_blobs), e.speaker_id)
            ptr_table_pos = len(buf)
            buf += b"\x00" * (4 * len(page_blobs))
            units_now = e.text_units()
            buf += struct.pack("<I", e.unk1 + 2 * (units_now - (e.original_units if e.original_units is not None else units_now)))
            for pi, blob in enumerate(page_blobs):
                relocs.append((ptr_table_pos + pi * 4) - BMD_BASE)
                struct.pack_into("<I", buf, ptr_table_pos + pi * 4, len(buf) - BMD_BASE)
                buf += blob
        else:
            raise ValueError(f"Unsupported BMD entry kind {e.kind}")
        while len(buf) & 3:
            buf.append(0)

    while len(buf) & 3:
        buf.append(0)
    spk_table_pos = len(buf)
    if bmd.speakers:
        ptr_pos = len(buf)
        buf += b"\x00" * (4 * len(bmd.speakers))
        for si, spk in enumerate(bmd.speakers):
            relocs.append((ptr_pos + si * 4) - BMD_BASE)
            struct.pack_into("<I", buf, ptr_pos + si * 4, len(buf) - BMD_BASE)
            buf += spk.encode("utf-16le") + b"\x00\x00"
        while len(buf) & 3:
            buf.append(0)

    rel_off = len(buf)
    relocs.sort()
    rel_bytes = encode_bmd_relocs(relocs)
    buf += rel_bytes
    fsize = len(buf)

    struct.pack_into(
        "<8III",
        buf,
        0,
        BMD_MAGIC,
        bmd.version,
        0,
        fsize,
        rel_off,
        len(rel_bytes),
        0x10,
        count,
        spk_table_pos - BMD_BASE,
        len(bmd.speakers),
    )
    for i, eo in enumerate(entry_offs):
        struct.pack_into("<I", buf, 0x28 + i * 4, eo)
    return bytes(buf)


# --- BF (FLW0) ---

def extract_bf_bmd(data: bytes) -> bytes | None:
    if len(data) < 0x20 or data[8:12] != b"FLW0":
        return None
    sec_cnt = struct.unpack_from("<I", data, 0x10)[0]
    for i in range(sec_cnt):
        stype, elem_sz, count, off = struct.unpack_from("<4I", data, 0x20 + i * 16)
        if stype == 3 and count > 0:
            return data[off:off + count * elem_sz]
    return None


def replace_bf_bmd(data: bytes, new_bmd: bytes) -> bytes:
    if len(data) < 0x20 or data[8:12] != b"FLW0":
        raise ValueError("Not a FLW0 script")
    sec_cnt = struct.unpack_from("<I", data, 0x10)[0]
    sections = [list(struct.unpack_from("<4I", data, 0x20 + i * 16)) for i in range(sec_cnt)]
    idx3 = next((i for i, s in enumerate(sections) if s[0] == 3), None)
    if idx3 is None:
        raise ValueError("FLW0 has no section 3 (MSG)")
    old_off = sections[idx3][3]
    old_sz = sections[idx3][1] * sections[idx3][2]
    delta = len(new_bmd) - old_sz
    out = bytearray(data[:old_off]) + bytearray(new_bmd) + bytearray(data[old_off + old_sz:])
    sections[idx3][1] = 1
    sections[idx3][2] = len(new_bmd)
    for i, s in enumerate(sections):
        if i != idx3 and s[3] > old_off:
            s[3] += delta
        struct.pack_into("<4I", out, 0x20 + i * 16, *s)
    # Word 4 of every BF is the offset of its last section (the file size less that section), not the file size.
    struct.pack_into("<I", out, 4, struct.unpack_from("<I", data, 4)[0] + delta)
    return bytes(out)


# --- PAC (Atlus 64-byte aligned pack) ---

def pac_read_ordered(data: bytes) -> list[tuple[str, bytes]]:
    items: list[tuple[str, bytes]] = []
    pos = 0
    while pos + 256 <= len(data):
        name = data[pos:pos + 252].split(b"\0", 1)[0].decode("latin1")
        if not name:
            break
        size = struct.unpack_from("<I", data, pos + 252)[0]
        items.append((name, data[pos + 256:pos + 256 + size]))
        pos = (pos + 256 + size + 63) & ~63
    return items


def pac_build(items: Iterable[tuple[str, bytes]], terminator: bool = True) -> bytes:
    out = bytearray()
    for name, payload in items:
        nb = name.encode("latin1")
        if len(nb) >= 252:
            raise ValueError(f"PAC member name too long: {name}")
        out += nb.ljust(252, b"\x00")
        out += struct.pack("<I", len(payload))
        out += payload
        rem = len(out) & 63
        if rem:
            out += b"\x00" * (64 - rem)
    if terminator:
        out += b"\x00" * 256
    return bytes(out)


# --- EX2B (S2B\0 self-relative UTF-16LE string pool) ---

def parse_ex2b_strings(data: bytes) -> list[str]:
    if data[:4] != b"EX2B":
        raise ValueError("Not an EX2B file")
    s_off = struct.unpack_from("<I", data, 0x40)[0]
    base = 0x40 + s_off
    if data[base:base + 4] != b"S2B\x00":
        raise ValueError("EX2B missing S2B section")
    _ver, _sz, cnt = struct.unpack_from("<III", data, base + 4)
    offs = struct.unpack_from(f"<{cnt}I", data, base + 20)
    out: list[str] = []
    for i, o in enumerate(offs):
        p = base + 20 + i * 4 + o
        end = p
        while end + 1 < len(data) and struct.unpack_from("<H", data, end)[0] != 0:
            end += 2
        out.append(data[p:end].decode("utf-16le", "replace"))
    return out


def rebuild_ex2b_strings(data: bytes, strings: list[str]) -> bytes:
    if data[:4] != b"EX2B":
        raise ValueError("Not an EX2B file")
    s_off = struct.unpack_from("<I", data, 0x40)[0]
    base = 0x40 + s_off
    if data[base:base + 4] != b"S2B\x00":
        raise ValueError("EX2B missing S2B section")
    ver, _old_sz, cnt = struct.unpack_from("<III", data, base + 4)
    if len(strings) != cnt:
        raise ValueError(f"EX2B string count mismatch: expected {cnt}, got {len(strings)}")
    table_len = cnt * 4
    pool = bytearray()
    offs: list[int] = []
    for i, s in enumerate(strings):
        str_pos = table_len + len(pool)
        offs.append(str_pos - i * 4)
        pool += s.encode("utf-16le") + b"\x00\x00"
    s2b_body = struct.pack(f"<{cnt}I", *offs) + bytes(pool)
    s2b_size = 20 + len(s2b_body)
    s2b = b"S2B\x00" + struct.pack("<IIII", ver, s2b_size, cnt, 0) + s2b_body
    pad_len = (-s2b_size) & 3
    out = bytearray(data[:base]) + bytearray(s2b) + b"\x00" * pad_len
    struct.pack_into("<I", out, 4, len(out))
    struct.pack_into("<I", out, 0x44, len(s2b) + pad_len)
    return bytes(out)


# --- MailData.DAT / MailData_rin.DAT ---

MAIL_HEADER_SIZE = 0x84
MAIL_RECORD_STRIDE = 0x65D0
MAIL_FIXED_SLOTS: list[tuple[str, int, int]] = [
    ("sender", 0x0028, 40),
    ("subject", 0x0050, 96),
    ("body", 0x00B0, 800),
] + [
    (f"reply_{g}_{s}", 0x03D0 + g * 0x620 + s * 0xC4 + 4, 192)
    for g in range(16)
    for s in range(8)
]


def parse_mail_dat(data: bytes) -> list[dict[str, str]]:
    if len(data) < MAIL_HEADER_SIZE:
        raise ValueError("MailData.DAT too short")
    cnt = struct.unpack_from(">I", data, 0)[0]
    expected = MAIL_HEADER_SIZE + cnt * MAIL_RECORD_STRIDE
    if len(data) != expected:
        raise ValueError(f"MailData.DAT size {len(data)} != expected {expected}")
    records: list[dict[str, str]] = []
    for r in range(cnt):
        rec = data[MAIL_HEADER_SIZE + r * MAIL_RECORD_STRIDE:MAIL_HEADER_SIZE + (r + 1) * MAIL_RECORD_STRIDE]
        fields: dict[str, str] = {}
        for fname, off, cap in MAIL_FIXED_SLOTS:
            chunk = rec[off:off + cap]
            first_u = struct.unpack_from("<H", chunk, 0)[0]
            if first_u in (0x0000, 0xFEFE):
                continue
            end = 0
            while end + 2 <= cap:
                u = struct.unpack_from("<H", chunk, end)[0]
                if u == 0x0000 or u == 0xFEFE:
                    break
                end += 2
            if end > 0:
                fields[fname] = chunk[:end].decode("utf-16le", "replace")
        records.append(fields)
    return records


def patch_mail_dat(data: bytes, replacements: dict[tuple[int, str], str]) -> bytes:
    """Patch specific (record_index, field_name) slots in MailData.DAT with strict capacity checks."""
    slot_map = {name: (off, cap) for name, off, cap in MAIL_FIXED_SLOTS}
    cnt = struct.unpack_from(">I", data, 0)[0]
    out = bytearray(data)
    for (rec_idx, fname), text in replacements.items():
        if not (0 <= rec_idx < cnt):
            raise ValueError(f"MailData record index {rec_idx} out of range 0..{cnt - 1}")
        if fname not in slot_map:
            raise ValueError(f"Unknown MailData field {fname!r}")
        off, cap = slot_map[fname]
        encoded = text.encode("utf-16le") + b"\x00\x00"
        if len(encoded) > cap:
            raise ValueError(
                f"MailData overflow at record {rec_idx} {fname}: {len(encoded)} bytes > capacity {cap} bytes"
            )
        base = MAIL_HEADER_SIZE + rec_idx * MAIL_RECORD_STRIDE + off
        pad_units = (cap - len(encoded)) // 2
        out[base:base + cap] = encoded + (b"\xfe\xfe" * pad_units)
    return bytes(out)


# --- NetworkMessage.bin ---

def parse_network_bin(data: bytes) -> list[tuple[int, str]]:
    ver, cnt = struct.unpack_from("<II", data, 0)
    if ver != 1:
        raise ValueError(f"Unsupported NetworkMessage.bin version {ver}")
    out: list[tuple[int, str]] = []
    for i in range(cnt):
        mid, off = struct.unpack_from("<II", data, 16 + i * 8)
        end = data.index(b"\0", off)
        out.append((mid, data[off:end].decode("utf-8", "replace")))
    return out


def build_network_bin(entries: list[tuple[int, str]]) -> bytes:
    cnt = len(entries)
    header_len = 16 + cnt * 8
    header = bytearray(header_len)
    struct.pack_into("<IIII", header, 0, 1, cnt, 0, 0)
    pool = bytearray()
    for i, (mid, text) in enumerate(entries):
        struct.pack_into("<II", header, 16 + i * 8, mid, header_len + len(pool))
        pool += text.encode("utf-8") + b"\x00"
    return bytes(header) + bytes(pool)
