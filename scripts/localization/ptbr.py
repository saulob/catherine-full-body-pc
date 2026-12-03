"""Headless Brazilian Portuguese (pt-BR) localization tool for Catherine: Full Body PC.

Subcommands:
  inventory  Scan all CPKs and report formats, counts, unique strings, words, textures, and videos.
  extract    Extract original English text with stable IDs and context into UTF-8 JSONL (outside git).
  batches    Generate independent translation batches (in cache/) and update localization/pt-BR/batches.json.
  import     Import translated JSON/JSONL/TSV batches into localization/pt-BR/sheets/*.json.
  validate   Validate catalog completeness, control codes, placeholders, glyphs, IDs, and capacities.
  rebuild    Rebuild localized binary resources from the player's game files and report fallbacks.
  preview    Render headless PNG previews of translated Portuguese strings using Catherine.ttf.
  artwork    Classify the language-specific art resources and list those still needing Portuguese artwork.
"""
from __future__ import annotations

import argparse
import collections
import hashlib
import io
import json
import re
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools" / "prompts"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import cfb_formats as fmt
import cfb_text as ct

LOCALIZED_EX2B = (
    "KF/dbHelpText.ex2b",
    "KF/dbUIActWinTargetName.ex2b",
    "LG/dbLgJukebox.ex2b",
    "MF/dbMfStage.ex2b",
    "MF/dbMfZangeQA.ex2b",
)

PRINTF_RE = re.compile(r"%(?:[0-9]+\$)?[-+0 #']*(?:\*|[0-9]+)?(?:\.(?:\*|[0-9]+))?[hlLzjt]*[diuoxXfFeEgGaAcspn%]")
FORBIDDEN_RE = re.compile(r"\bpuzles?\b|\b[12]J\b|\bJ[12]\b|\b[12]P\b|\bP[12]\b", re.IGNORECASE)
# The longest line any text of the supported game has: the game copies a line into a fixed buffer.
MOST_LINE_UNITS = 204
MOJIBAKE_RE = re.compile(r"(?:\u00C3[\u0080-\u00BF]|\u00C2[\u0080-\u00BF]|\uFFFD)")


@dataclass
class ExtractedItem:
    id: str
    sheet: str
    batch: str
    archive: str
    entry: str
    member: str
    slot: str
    kind: str
    speaker: str
    scene: str
    source: str
    source_sha256: str
    max_bytes: int = 0


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def is_en_or_shared(path: str) -> bool:
    parts = path.replace("\\", "/").split("/")
    for p in parts[:-1]:
        if p in ("F", "G", "I", "S") or p.endswith(("_F", "_G", "_I", "_S")):
            return False
    return not parts[-1].startswith(("F_", "G_", "I_", "S_"))


def has_visible_text(line: str) -> bool:
    """Text a player reads: more than control codes and spaces (the ideographic space included)."""
    return bool(ct.CONTROL_RE.sub("", line).replace("　", " ").strip())


def count_words(text: str) -> int:
    cleaned = ct.CONTROL_RE.sub(" ", text)
    return len(re.findall(r"[A-Za-z0-9'\u00C0-\u024F]+", cleaned))


def parse_ttf_cmap(data: bytes) -> set[int]:
    _sfnt, num_tables = struct.unpack_from(">IH", data, 0)
    cmap_off = None
    for i in range(num_tables):
        tag, _, off, _ = struct.unpack_from(">4sIII", data, 12 + i * 16)
        if tag == b"cmap":
            cmap_off = off
            break
    if cmap_off is None:
        return set()
    _, num_sub = struct.unpack_from(">HH", data, cmap_off)
    cps: set[int] = set()
    for i in range(num_sub):
        plat, enc, sub_off = struct.unpack_from(">HHI", data, cmap_off + 4 + i * 8)
        if not ((plat == 3 and enc in (1, 10)) or plat == 0):
            continue
        pos = cmap_off + sub_off
        fmt_id = struct.unpack_from(">H", data, pos)[0]
        if fmt_id == 4:
            seg_count = struct.unpack_from(">H", data, pos + 6)[0] // 2
            end_codes = struct.unpack_from(f">{seg_count}H", data, pos + 14)
            start_codes = struct.unpack_from(f">{seg_count}H", data, pos + 16 + seg_count * 2)
            id_deltas = struct.unpack_from(f">{seg_count}h", data, pos + 16 + seg_count * 4)
            id_ro_pos = pos + 16 + seg_count * 6
            id_ros = struct.unpack_from(f">{seg_count}H", data, id_ro_pos)
            for s, e, d, ro, idx in zip(start_codes, end_codes, id_deltas, id_ros, range(seg_count)):
                if s == 0xFFFF:
                    continue
                for cp in range(s, e + 1):
                    if ro == 0:
                        gid = (cp + d) & 0xFFFF
                    else:
                        g_off = id_ro_pos + idx * 2 + ro + (cp - s) * 2
                        gid = struct.unpack_from(">H", data, g_off)[0]
                        if gid:
                            gid = (gid + d) & 0xFFFF
                    if gid:
                        cps.add(cp)
        elif fmt_id == 12:
            ngroups = struct.unpack_from(">I", data, pos + 12)[0]
            for g in range(ngroups):
                sc, ec, _ = struct.unpack_from(">III", data, pos + 16 + g * 12)
                for cp in range(sc, ec + 1):
                    cps.add(cp)
    return cps


def classify_batch(archive: str, entry: str, member: str = "") -> tuple[str, str]:
    """Return (sheet_name, batch_id) organized by resource, chapter/scene, and content type."""
    low = entry.lower()
    if entry == "font/genericText.bmd":
        return "system_ui", "01_system_generic_text"
    if entry == "network/NetworkMessage.bin":
        return "system_ui", "02_system_network_messages"
    if entry == "if/ifTime.bmd":
        return "system_ui", "03_system_time_and_quotes"
    if entry == "makaimura/makaimura.bmd":
        return "confessional", "04_confessional_map_bmd"
    if entry == "keyfree/database/database.pac":
        if "Zange" in member:
            return "confessional", "05_confessional_qa_ex2b"
        return "system_ui", "06_keyfree_database_ui"
    if entry == "keyfree/message/skillMemo.pac":
        return "tutorials", "07_puzzle_techniques_memo"
    if entry == "gameSequence/gameSequence.pac":
        return "system_ui", "08_game_sequence"
    if entry == "gameSequence/rapunzel.pac":
        return "rapunzel", "09_rapunzel"
    if low.startswith("cellphone/mail/maildata_rin"):
        return "cellphone", "10_cellphone_mail_rin"
    if low.startswith("cellphone/mail/maildata"):
        return "cellphone", "11_cellphone_mail_classic"
    if entry.startswith("event/"):
        parts = entry.split("/")
        ev_id = parts[1] if len(parts) > 1 else "misc"
        num = int(re.sub(r"[^0-9]", "", ev_id) or "0")
        if num <= 25:
            return "story_events", "12_story_events_days_1_3"
        if num <= 45:
            return "story_events", "13_story_events_days_4_6"
        if num <= 99:
            return "story_events", "14_story_events_days_7_endings"
        if num <= 350:
            return "story_events", "15_story_events_full_body_a"
        return "story_events", "16_story_events_full_body_b"
    if entry.startswith("puzzle/script/"):
        stem = Path(entry).stem.lower()
        if stem.startswith(("p01_", "p02_", "p03_")):
            return "puzzle_scripts", "17_puzzle_stages_1_3"
        if stem.startswith(("p04_", "p05_", "p06_")):
            return "puzzle_scripts", "18_puzzle_stages_4_6"
        if stem.startswith(("p07_", "p08_", "p09_", "p10_")):
            return "puzzle_scripts", "19_puzzle_stages_7_10"
        return "puzzle_scripts", "20_puzzle_babel_colosseum_extra"
    if entry == "kflounge/message/lgmsg.bmd":
        return "stray_sheep", "21_stray_sheep_dialogue"
    if entry == "kfmiddlefloor/message/mfmsg.bmd":
        return "nightmare_landing", "22_nightmare_landing_dialogue"
    if entry.startswith("kfmiddlefloor/script/"):
        return "nightmare_landing", "23_nightmare_landing_scripts"
    return "misc", "24_misc"


def extract_all(game_dir: Path) -> list[ExtractedItem]:
    data_dir = game_dir / "data"
    base = fmt.Cpk(data_dir / "Base.cpk")
    puzzle = fmt.Cpk(data_dir / "Puzzle.cpk")
    keyfree = fmt.Cpk(data_dir / "keyfree.cpk")
    items: list[ExtractedItem] = []

    def add_bmd(archive: str, entry: str, member: str, raw: bytes):
        bmd = ct.parse_bmd(raw)
        sheet, batch = classify_batch(archive, entry, member)
        scene = f"{entry} ({member})" if member else entry
        for si, spk in enumerate(bmd.speakers):
            if not spk.strip():
                continue
            slot = f"speaker:{si}"
            uid = f"{archive}::{entry}::{member}::{slot}" if member else f"{archive}::{entry}::{slot}"
            items.append(ExtractedItem(uid, sheet, batch, archive, entry, member, slot, "speaker", "", scene, spk, sha256_text(spk)))
        for e in bmd.entries:
            spk = bmd.speakers[e.speaker_id] if e.speaker_id < len(bmd.speakers) else ""
            kind = "dialogue" if e.kind == 0 else "selection"
            for pi in range(len(e.pages)):
                for li, line in enumerate(e.page_lines(pi)):
                    if li == 0 and not line.strip() or li > 0 and not has_visible_text(line):
                        continue
                    slot = f"msg:{e.index}:{e.name}:p{pi}" + (f":l{li}" if li else "")
                    uid = f"{archive}::{entry}::{member}::{slot}" if member else f"{archive}::{entry}::{slot}"
                    items.append(ExtractedItem(uid, sheet, batch, archive, entry, member, slot, kind, spk, scene, line, sha256_text(line)))

    # Base.cpk
    for e in sorted(base.entries.values(), key=lambda x: x.path):
        if not is_en_or_shared(e.path) or e.path.startswith("test/"):
            continue
        low = e.path.lower()
        if low.endswith(".bmd"):
            add_bmd("data/Base.cpk", e.path, "", base.read(e.path))
        elif low.endswith(".bf"):
            mb = ct.extract_bf_bmd(base.read(e.path))
            if mb:
                add_bmd("data/Base.cpk", e.path, "", mb)
        elif low.endswith(".pac") and e.path.startswith("gameSequence/"):
            raw = base.read(e.path)
            for mn, payload in ct.pac_read_ordered(raw):
                if mn.lower().endswith(".bf"):
                    mb = ct.extract_bf_bmd(payload)
                    if mb:
                        add_bmd("data/Base.cpk", e.path, mn, mb)
        elif e.path == "network/NetworkMessage.bin":
            sheet, batch = classify_batch("data/Base.cpk", e.path)
            for mid, text in ct.parse_network_bin(base.read(e.path)):
                if not text.strip():
                    continue
                slot = f"net:{mid}"
                uid = f"data/Base.cpk::{e.path}::{slot}"
                items.append(ExtractedItem(uid, sheet, batch, "data/Base.cpk", e.path, "", slot, "system", "", e.path, text, sha256_text(text)))
        elif e.path in ("cellphone/mail/MailData.DAT", "cellphone/mail/MailData_rin.DAT"):
            sheet, batch = classify_batch("data/Base.cpk", e.path)
            slot_caps = {name: cap for name, _, cap in ct.MAIL_FIXED_SLOTS}
            recs = ct.parse_mail_dat(base.read(e.path))
            for ri, fields in enumerate(recs):
                sender = fields.get("sender", "")
                subject = fields.get("subject", "")
                scene = f"{e.path} #{ri:02d} ({sender} - {subject})"
                for fname, text in fields.items():
                    if not text.strip():
                        continue
                    slot = f"mail:{ri}:{fname}"
                    uid = f"data/Base.cpk::{e.path}::{slot}"
                    items.append(
                        ExtractedItem(uid, sheet, batch, "data/Base.cpk", e.path, "", slot, "mail", sender, scene, text, sha256_text(text), max_bytes=slot_caps[fname])
                    )

    # Puzzle.cpk
    for e in sorted(puzzle.entries.values(), key=lambda x: x.path):
        if not is_en_or_shared(e.path):
            continue
        if e.path.lower().endswith(".bf"):
            mb = ct.extract_bf_bmd(puzzle.read(e.path))
            if mb:
                add_bmd("data/Puzzle.cpk", e.path, "", mb)

    # keyfree.cpk
    for e in sorted(keyfree.entries.values(), key=lambda x: x.path):
        if not is_en_or_shared(e.path):
            continue
        low = e.path.lower()
        if low.endswith(".bmd"):
            add_bmd("data/keyfree.cpk", e.path, "", keyfree.read(e.path))
        elif low.endswith(".bf"):
            mb = ct.extract_bf_bmd(keyfree.read(e.path))
            if mb:
                add_bmd("data/keyfree.cpk", e.path, "", mb)
        elif e.path == "keyfree/message/skillMemo.pac":
            for mn, payload in ct.pac_read_ordered(keyfree.read(e.path)):
                if mn.lower().endswith(".bmd"):
                    add_bmd("data/keyfree.cpk", e.path, mn, payload)
        elif e.path == "keyfree/database/database.pac":
            members = dict(ct.pac_read_ordered(keyfree.read(e.path)))
            for mn in LOCALIZED_EX2B:
                if mn not in members:
                    continue
                sheet, batch = classify_batch("data/keyfree.cpk", e.path, mn)
                for si, text in enumerate(ct.parse_ex2b_strings(members[mn])):
                    if not text.strip():
                        continue
                    slot = f"ex2b:{si}"
                    uid = f"data/keyfree.cpk::{e.path}::{mn}::{slot}"
                    items.append(ExtractedItem(uid, sheet, batch, "data/keyfree.cpk", e.path, mn, slot, "database", "", f"{e.path} ({mn})", text, sha256_text(text)))

    return items


def load_catalog(catalog_dir: Path) -> tuple[dict[str, dict], list[str]]:
    """Load localization/pt-BR/sheets/*.json -> ({id: entry}, errors)."""
    sheets_dir = catalog_dir / "sheets"
    entries: dict[str, dict] = {}
    errors: list[str] = []
    if not sheets_dir.exists():
        return entries, errors
    for path in sorted(sheets_dir.glob("*.json")):
        data = json.loads(path.read_text(encoding="utf-8"))
        for row in data.get("entries", []):
            uid = row.get("id", "")
            if not uid:
                errors.append(f"{path.name}: missing id")
                continue
            if uid in entries:
                errors.append(f"{path.name}: duplicate id {uid}")
                continue
            entries[uid] = row
    return entries, errors


def cmd_inventory(args: argparse.Namespace) -> int:
    game_dir = Path(args.game)
    items = extract_all(game_dir)
    by_batch = collections.defaultdict(lambda: {"strings": 0, "unique": set(), "words": 0, "files": set()})
    unique_all: set[str] = set()
    kinds = collections.Counter()
    total_words = 0
    for it in items:
        b = by_batch[it.batch]
        b["strings"] += 1
        b["unique"].add(it.source)
        w = count_words(it.source)
        b["words"] += w
        b["files"].add((it.archive, it.entry, it.member))
        unique_all.add(it.source)
        kinds[it.kind] += 1
        total_words += w

    print("=== CATHERINE: FULL BODY TEXT INVENTORY ===")
    for batch_id in sorted(by_batch):
        b = by_batch[batch_id]
        print(f"  {batch_id:<34} resources={len(b['files']):3d}  strings={b['strings']:5d}  unique={len(b['unique']):5d}  words={b['words']:6d}")
    print(f"\nTOTAL STRINGS: {len(items)}")
    print(f"UNIQUE STRINGS: {len(unique_all)}")
    print(f"TOTAL SOURCE WORDS: {total_words}")
    print(f"BY KIND: {dict(kinds)}")
    return 0


def cmd_extract(args: argparse.Namespace) -> int:
    game_dir = Path(args.game)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    items = extract_all(game_dir)
    out_file = out_dir / "en_source.jsonl"
    with out_file.open("w", encoding="utf-8", newline="\n") as f:
        for it in items:
            f.write(json.dumps(it.__dict__, ensure_ascii=False) + "\n")
    print(f"Extracted {len(items)} strings to {out_file}")
    return 0


def cmd_batches(args: argparse.Namespace) -> int:
    game_dir = Path(args.game)
    out_dir = Path(args.out)
    catalog_dir = Path(args.catalog)
    manifest_path = Path(args.manifest)

    items = extract_all(game_dir)
    catalog, _ = load_catalog(catalog_dir)

    by_batch: dict[str, list[ExtractedItem]] = collections.defaultdict(list)
    for it in items:
        by_batch[it.batch].append(it)

    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_batches = []
    for batch_id in sorted(by_batch):
        group = by_batch[batch_id]
        sheet = group[0].sheet
        words = sum(count_words(x.source) for x in group)
        unique_cnt = len({x.source for x in group})
        resources = sorted({f"{x.archive}:{x.entry}" + (f":{x.member}" if x.member else "") for x in group})
        translated = sum(
            1 for x in group
            if x.id in catalog and catalog[x.id].get("source_sha256") == x.source_sha256 and catalog[x.id].get("pt_br", "").strip()
        )
        manifest_batches.append({
            "batch_id": batch_id,
            "sheet": sheet,
            "resources": len(resources),
            "strings": len(group),
            "unique_strings": unique_cnt,
            "words": words,
            "translated": translated,
            "remaining": len(group) - translated,
        })
        batch_file = out_dir / f"{batch_id}.jsonl"
        with batch_file.open("w", encoding="utf-8", newline="\n") as f:
            for x in group:
                cur = catalog.get(x.id, {})
                pt = cur.get("pt_br", "") if cur.get("source_sha256") == x.source_sha256 else ""
                rec = {
                    "id": x.id,
                    "sheet": x.sheet,
                    "archive": x.archive,
                    "entry": x.entry,
                    "member": x.member,
                    "slot": x.slot,
                    "kind": x.kind,
                    "speaker": x.speaker,
                    "scene": x.scene,
                    "max_bytes": x.max_bytes,
                    "source_sha256": x.source_sha256,
                    "source": x.source,
                    "pt_br": pt,
                }
                f.write(json.dumps(rec, ensure_ascii=False) + "\n")

    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest = {
        "language": "pt-BR",
        "total_batches": len(manifest_batches),
        "total_strings": len(items),
        "total_unique_strings": len({x.source for x in items}),
        "total_words": sum(count_words(x.source) for x in items),
        "total_translated": sum(b["translated"] for b in manifest_batches),
        "batches": manifest_batches,
    }
    manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Wrote {len(manifest_batches)} batches to {out_dir} and manifest to {manifest_path}")
    return 0


def cmd_import(args: argparse.Namespace) -> int:
    sheets_dir = Path(args.catalog) / "sheets"
    sheets_dir.mkdir(parents=True, exist_ok=True)
    by_sheet: dict[str, dict[str, dict]] = collections.defaultdict(dict)
    for existing in sheets_dir.glob("*.json"):
        data = json.loads(existing.read_text(encoding="utf-8"))
        sname = data.get("sheet", existing.stem)
        for row in data.get("entries", []):
            by_sheet[sname][row["id"]] = row

    imported = 0
    for fpath in args.files:
        p = Path(fpath)
        for line in p.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            rec = json.loads(line)
            pt = rec.get("pt_br", "")
            if not pt or not pt.strip():
                continue
            sname = rec["sheet"]
            by_sheet[sname][rec["id"]] = {
                "id": rec["id"],
                "archive": rec["archive"],
                "entry": rec["entry"],
                "member": rec.get("member", ""),
                "slot": rec["slot"],
                "source_sha256": rec["source_sha256"],
                "pt_br": pt,
            }
            imported += 1

    for sname, rows_map in sorted(by_sheet.items()):
        rows = [rows_map[k] for k in sorted(rows_map)]
        out = {"language": "pt-BR", "sheet": sname, "entries": rows}
        (sheets_dir / f"{sname}.json").write_text(json.dumps(out, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Imported {imported} translated entries into {sheets_dir}")
    return 0


def cmd_validate(args: argparse.Namespace) -> int:
    game_dir = Path(args.game)
    catalog_dir = Path(args.catalog)
    items = extract_all(game_dir)
    catalog, errors = load_catalog(catalog_dir)

    base = fmt.Cpk(game_dir / "data" / "Base.cpk")
    font_cps = parse_ttf_cmap(base.read("font/Catherine.ttf"))
    font_cps.update({0x0A, 0x0D, 0x20})

    item_map = {it.id: it for it in items}
    if len(item_map) != len(items):
        errors.append("Duplicate extracted IDs detected")

    translated = 0
    fallbacks = 0
    stale = 0
    for it in items:
        row = catalog.get(it.id)
        if not row or not row.get("pt_br", "").strip():
            fallbacks += 1
            continue
        if row.get("source_sha256") != it.source_sha256:
            stale += 1
            errors.append(f"SHA-256 mismatch (stale source) for {it.id}")
            continue
        pt = row["pt_br"]
        translated += 1
        # Control code parity (BMD/BF)
        if it.slot.startswith("msg:"):
            src_codes = ct.extract_control_codes(it.source)
            dst_codes = ct.extract_control_codes(pt)
            if src_codes != dst_codes:
                errors.append(f"Control code mismatch for {it.id}: expected {src_codes}, got {dst_codes}")
            try:
                ct.encode_bmd_text(pt)
            except ValueError as exc:
                errors.append(f"BMD encoding error for {it.id}: {exc}")
        # Printf placeholder parity
        src_ph = PRINTF_RE.findall(ct.CONTROL_RE.sub("", it.source))
        dst_ph = PRINTF_RE.findall(ct.CONTROL_RE.sub("", pt))
        if src_ph != dst_ph:
            errors.append(f"Placeholder mismatch for {it.id}: expected {src_ph}, got {dst_ph}")
        if FORBIDDEN_RE.search(pt):
            errors.append(f"Form outside the glossary in {it.id}: {pt!r}")
        if it.slot.startswith("msg:") and ct.bmd_units(pt) > MOST_LINE_UNITS:
            errors.append(f"Line of {ct.bmd_units(pt)} units in {it.id}: the game's longest is {MOST_LINE_UNITS}")
        # Mojibake check
        if MOJIBAKE_RE.search(pt):
            errors.append(f"Possible mojibake in {it.id}: {pt!r}")
        # Glyph coverage against Catherine.ttf (skip control codes & Rapunzel)
        if it.sheet != "rapunzel":
            plain = ct.CONTROL_RE.sub("", pt)
            missing_glyphs = sorted({ch for ch in plain if ord(ch) not in font_cps and ch not in it.source})
            if missing_glyphs:
                errors.append(f"Unsupported glyphs in Catherine.ttf for {it.id}: {''.join(missing_glyphs)!r}")
        # MailData capacity overflow check
        if it.max_bytes > 0:
            enc_len = len(pt.encode("utf-16le")) + 2
            if enc_len > it.max_bytes:
                errors.append(f"Capacity overflow for {it.id}: {enc_len}B > {it.max_bytes}B")

    # Check orphan catalog entries
    for uid in catalog:
        if uid not in item_map:
            errors.append(f"Orphan catalog entry (not in game): {uid}")

    print(f"Validated {len(items)} game strings: translated={translated}, fallback_to_en={fallbacks}, stale={stale}, errors={len(errors)}")
    for err in errors[:50]:
        print(f"  ERROR: {err}")
    return 1 if errors else 0


def cmd_rebuild(args: argparse.Namespace) -> int:
    game_dir = Path(args.game)
    catalog_dir = Path(args.catalog)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    items = extract_all(game_dir)
    catalog, errors = load_catalog(catalog_dir)
    if errors:
        for e in errors:
            print(f"ERROR: {e}")
        return 1

    # Group applicable translations by (archive, entry, member)
    applied: dict[tuple[str, str, str], dict[str, str]] = collections.defaultdict(dict)
    total_translated = 0
    total_fallback = 0
    for it in items:
        row = catalog.get(it.id)
        if row and row.get("source_sha256") == it.source_sha256 and row.get("pt_br", "").strip():
            applied[(it.archive, it.entry, it.member)][it.slot] = row["pt_br"]
            total_translated += 1
        else:
            total_fallback += 1

    cpks = {
        "data/Base.cpk": fmt.Cpk(game_dir / "data" / "Base.cpk"),
        "data/Puzzle.cpk": fmt.Cpk(game_dir / "data" / "Puzzle.cpk"),
        "data/keyfree.cpk": fmt.Cpk(game_dir / "data" / "keyfree.cpk"),
    }

    # Group touched entries by (archive, entry)
    touched_entries = sorted({(a, e) for (a, e, _m) in applied})
    rebuilt_files = []

    def apply_bmd_slots(raw: bytes, slots: dict[str, str]) -> bytes:
        bmd = ct.parse_bmd(raw)
        for slot, text in slots.items():
            if slot.startswith("speaker:"):
                si = int(slot.split(":")[1])
                bmd.speakers[si] = text
            elif slot.startswith("msg:"):
                parts = slot.split(":")
                idx = int(parts[1])
                line = int(parts[-1][1:]) if parts[-1].startswith("l") else 0
                pi = int(parts[-2 if line else -1][1:])
                if line == 0:
                    bmd.entries[idx].pages[pi] = text
                else:
                    bmd.entries[idx].extra[pi][line - 1] = text
        return ct.build_bmd(bmd)

    for archive, entry in touched_entries:
        raw = cpks[archive].read(entry)
        low = entry.lower()
        if low.endswith(".bmd"):
            new_raw = apply_bmd_slots(raw, applied[(archive, entry, "")])
        elif low.endswith(".bf"):
            mb = ct.extract_bf_bmd(raw)
            assert mb is not None
            new_raw = ct.replace_bf_bmd(raw, apply_bmd_slots(mb, applied[(archive, entry, "")]))
        elif low.endswith(".pac"):
            members = ct.pac_read_ordered(raw)
            new_members = []
            for mn, payload in members:
                slots = applied.get((archive, entry, mn))
                if not slots:
                    new_members.append((mn, payload))
                    continue
                if mn.lower().endswith(".bmd"):
                    new_members.append((mn, apply_bmd_slots(payload, slots)))
                elif mn.lower().endswith(".bf"):
                    mb = ct.extract_bf_bmd(payload)
                    assert mb is not None
                    new_members.append((mn, ct.replace_bf_bmd(payload, apply_bmd_slots(mb, slots))))
                elif mn.lower().endswith(".ex2b"):
                    strs = ct.parse_ex2b_strings(payload)
                    for slot, text in slots.items():
                        si = int(slot.split(":")[1])
                        strs[si] = text
                    new_members.append((mn, ct.rebuild_ex2b_strings(payload, strs)))
                else:
                    new_members.append((mn, payload))
            new_raw = ct.pac_build(new_members)
        elif entry == "network/NetworkMessage.bin":
            rows = ct.parse_network_bin(raw)
            slots = applied[(archive, entry, "")]
            new_rows = [(mid, slots.get(f"net:{mid}", text)) for mid, text in rows]
            new_raw = ct.build_network_bin(new_rows)
        elif entry in ("cellphone/mail/MailData.DAT", "cellphone/mail/MailData_rin.DAT"):
            slots = applied[(archive, entry, "")]
            repl = {}
            for slot, text in slots.items():
                _, r_s, fname = slot.split(":", 2)
                repl[(int(r_s), fname)] = text
            new_raw = ct.patch_mail_dat(raw, repl)
        else:
            raise ValueError(f"Unsupported rebuild entry: {archive}:{entry}")

        dest = out_dir / archive / entry
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(new_raw)
        rebuilt_files.append({"archive": archive, "entry": entry, "orig_bytes": len(raw), "new_bytes": len(new_raw)})

    report = {
        "rebuilt_resources": len(rebuilt_files),
        "translated_strings": total_translated,
        "fallback_to_en_strings": total_fallback,
        "files": rebuilt_files,
    }
    (out_dir / "rebuild_report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Rebuilt {len(rebuilt_files)} localized resources ({total_translated} translated, {total_fallback} English fallback) into {out_dir}")
    return 0


ARTWORK_EXTENSIONS = (".spd", ".dds", ".gmd", ".apk")
# Resources the port rebuilds in Portuguese at start (launcher/exit_game_art.cpp, launcher/title_screen_art.cpp).
PT_BR_ARTWORK = {
    "data/Model.cpk::field/bg/f091_001.GMD": "piano menu rows (titlemenu.dds)",
    "data/Model.cpk::field/obj/m091_008.GMD": "title screen (pressanybutton.dds)",
    # launcher/artwork_text.cpp, from localization/pt-BR/artwork/*.json (some labels of each).
    "data/Base.cpk::config/config_03.spd": "Config menu title and categories",
    "data/Base.cpk::config/voice_01.spd": "CATHERINE VOZ title",
    "data/Base.cpk::event/event_skiphelp02sp2.spd": "Pausa, PAUSA, Pular Capítulo",
    "data/Base.cpk::ranking/netrecord_01sp2.spd": "Solo, Dupla",
    "data/Base.cpk::vs/matching.spd": "Esperando",
}


def english_counterpart(path: str) -> str | None:
    """The English path of a French/German/Italian/Spanish variant, or None for an English or shared path."""
    parts = path.split("/")
    out, localized = [], False
    for i, part in enumerate(parts):
        last = i == len(parts) - 1
        if not last and part in ("F", "G", "I", "S"):
            localized = True
            continue
        if not last and part.endswith(("_F", "_G", "_I", "_S")):
            out.append(part[:-2]); localized = True
            continue
        if last and part[:2] in ("F_", "G_", "I_", "S_"):
            out.append(part[2:]); localized = True
            continue
        out.append(part)
    return "/".join(out) if localized else None


def cmd_artwork(args: argparse.Namespace) -> int:
    data = Path(args.game) / "data"
    rows = []
    for cpk_name in ("Base.cpk", "Model.cpk", "Puzzle.cpk", "keyfree.cpk"):
        cpk = fmt.Cpk(data / cpk_name)
        by_lower = {p: e.path for p, e in cpk.entries.items()}
        variants: dict[str, list[str]] = collections.defaultdict(list)
        for low, path in by_lower.items():
            if not low.endswith(ARTWORK_EXTENSIONS) or low.startswith("test/"):
                continue
            english = english_counterpart(path)
            if english and english.lower() in by_lower:
                variants[by_lower[english.lower()]].append(path)
        for english, others in sorted(variants.items()):
            spanish = next((o for o in others if english_counterpart(o) and ("S_" in o or "/S/" in o or "_S/" in o)), others[0])
            same = cpk.read(english) == cpk.read(spanish)
            key = f"data/{cpk_name}::{english}"
            status = ("translated" if key in PT_BR_ARTWORK else
                      "language-independent" if same else "requires translation")
            rows.append({"resource": key, "variants": len(others), "status": status,
                         "note": PT_BR_ARTWORK.get(key, "")})
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(rows, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    counts = collections.Counter(r["status"] for r in rows)
    print(f"Localized artwork resources: {len(rows)} ({dict(counts)}); written to {out}")
    for r in rows:
        if r["status"] == "requires translation":
            print(f"  {r['resource']}")
    return 0


def cmd_preview(args: argparse.Namespace) -> int:
    from PIL import Image, ImageDraw, ImageFont

    game_dir = Path(args.game)
    catalog_dir = Path(args.catalog)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    base = fmt.Cpk(game_dir / "data" / "Base.cpk")
    ttf_bytes = base.read("font/Catherine.ttf")
    font_title = ImageFont.truetype(io.BytesIO(ttf_bytes), 34)
    font_body = ImageFont.truetype(io.BytesIO(ttf_bytes), 24)

    catalog, _ = load_catalog(catalog_dir)
    samples = [
        "Português (Brasil) — Teste de acentuação (Catherine.ttf):",
        "á à â ã ä é ê í ó ô õ ú ü ç  |  Á À Â Ã Ä É Ê Í Ó Ô Õ Ú Ü Ç",
        "Pontuação: “Aspas”, ‘simples’, reticências…, travessão — e «guillemets».",
        "",
        "Amostras traduzidas do catálogo:",
    ]
    for uid in sorted(catalog)[:10]:
        plain = ct.CONTROL_RE.sub("", catalog[uid]["pt_br"]).replace("\n", " / ")
        samples.append(f"• {plain[:92]}")

    img = Image.new("RGBA", (1280, 620), (18, 12, 22, 255))
    draw = ImageDraw.Draw(img)
    y = 28
    for i, line in enumerate(samples):
        fnt = font_title if i == 0 else font_body
        color = (242, 198, 218, 255) if i in (0, 4) else (245, 245, 248, 255)
        draw.text((36, y), line, font=fnt, fill=color)
        y += 44 if i == 0 else 36

    out_png = out_dir / "pt_br_font_preview.png"
    img.save(out_png)
    print(f"Wrote headless font preview to {out_png}")
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description="Catherine: Full Body PC pt-BR localization CLI")
    sub = p.add_subparsers(dest="cmd", required=True)

    s_inv = sub.add_parser("inventory")
    s_inv.add_argument("--game", required=True)
    s_inv.set_defaults(func=cmd_inventory)

    s_ext = sub.add_parser("extract")
    s_ext.add_argument("--game", required=True)
    s_ext.add_argument("--out", required=True)
    s_ext.set_defaults(func=cmd_extract)

    s_bat = sub.add_parser("batches")
    s_bat.add_argument("--game", required=True)
    s_bat.add_argument("--out", required=True)
    s_bat.add_argument("--catalog", default=str(REPO_ROOT / "localization" / "pt-BR"))
    s_bat.add_argument("--manifest", default=str(REPO_ROOT / "localization" / "pt-BR" / "batches.json"))
    s_bat.set_defaults(func=cmd_batches)

    s_imp = sub.add_parser("import")
    s_imp.add_argument("files", nargs="+")
    s_imp.add_argument("--catalog", default=str(REPO_ROOT / "localization" / "pt-BR"))
    s_imp.set_defaults(func=cmd_import)

    s_val = sub.add_parser("validate")
    s_val.add_argument("--game", required=True)
    s_val.add_argument("--catalog", default=str(REPO_ROOT / "localization" / "pt-BR"))
    s_val.set_defaults(func=cmd_validate)

    s_reb = sub.add_parser("rebuild")
    s_reb.add_argument("--game", required=True)
    s_reb.add_argument("--catalog", default=str(REPO_ROOT / "localization" / "pt-BR"))
    s_reb.add_argument("--out", required=True)
    s_reb.set_defaults(func=cmd_rebuild)

    s_pre = sub.add_parser("preview")
    s_pre.add_argument("--game", required=True)
    s_pre.add_argument("--catalog", default=str(REPO_ROOT / "localization" / "pt-BR"))
    s_pre.add_argument("--out", required=True)
    s_pre.set_defaults(func=cmd_preview)

    s_art = sub.add_parser("artwork")
    s_art.add_argument("--game", required=True)
    s_art.add_argument("--out", required=True)
    s_art.set_defaults(func=cmd_artwork)

    args = p.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
