"""Run the game's Rapunzel font code (USA 1.00) under Unicorn with the production pt-BR change (CFB-UZTGFS).

Rapunzel's panel asks the font for every glyph of a preload text when it opens and releases them when it closes; the
glyph search answers NULL for a code unit its fixed table lacks, and the text builder reads it (+0x9e1ec). The game's
own font setup, text builder, glyph search and release execute here on the original table (pt-BR off), on the table
change alone (the crash), and on the whole production change (cfb-rapunzel-font-tests --export-rapunzel-font), with
the text of the embedded pt-BR sheet and its fallback without accents.
"""

import argparse
import hashlib
import json
from pathlib import Path
import re
from struct import pack, unpack
import subprocess
import sys
import tempfile

try:
    import unicorn  # noqa: F401
except ImportError as error:
    print(f"Unicorn Rapunzel font check NOT EXECUTED ({error})", file=sys.stderr)
    sys.exit(77)

sys.path.insert(0, str(Path(__file__).resolve().parent))
import unicorn_gameplay_probe as probe
from unicorn_msg_dialog import BASE, FINGERPRINT, Guest, HEAP, HEAP_SIZE, REPO, map_eboot, read_module

SHEET = REPO / "localization" / "pt-BR" / "sheets" / "rapunzel.json"
TABLE, PRELOAD, ENTRIES, RECORDS, RECORD_BYTES = 0x597AE0, 0x637960, 94, 0x62, 0x2C
RAPUNZEL_FONT = 4
# The panel's own request: lea rdi, [PRELOAD]; mov esi, 4; call CREATE.
PANEL_REQUEST, PANEL_CODE = 0x2E641A, "488d3d3f153500be04000000e8a55bf9ff"
FONT_SETUP, FONT_VTABLE, CREATE, RELEASE = 0x93ED0, 0x82ECD8, 0x27BFD0, 0x9E8A0
APPLICATION, NULL_READ = 0xB3CD28, 0x9E1EC
MALLOC, CALLOC, FREE = 0x3F13D0, 0x3F1400, 0x3F1410
TEXTURE_CREATE, TEXTURE_LOCK, TEXTURE_UNLOCK, TEXTURE_LOAD, SPRITE_LOAD = 0x3EE590, 0x3EE760, 0x3EE7A0, 0x3EE090, 0xCBCC0
FILL = 0x402830
FONT, SCRATCH, TEXT, HANDLE = 0x26000000000, 0x27000000000, 0x28000000000, 0x28000001000
FONT_BYTES, SCRATCH_BYTES = 0x110000, 0x100000
SETUP_CODE = ((0x93ED0, 0x94440), (0x9DA00, 0x9DAB4), (0x9DAC0, 0x9E5E0))
VISITS = 5


class NullGlyph(Exception):
    """The game read the glyph record of a code unit at NULL."""


class FontGuest(Guest):
    def __init__(self, image, relocs, imported):
        super().__init__(image, relocs, imported, None, None)
        uc, self.live, self.fault = self.uc, {}, None
        uc.mem_map(FONT, FONT_BYTES)
        uc.mem_map(SCRATCH, SCRATCH_BYTES)
        uc.mem_map(TEXT, 0x2000)
        self.shim = probe.VexShim(uc, tuple((BASE + a, BASE + b) for a, b in SETUP_CODE), probe.intel_estimate,
                                  probe.VexShim.SCALAR)
        for rva, handler in ((MALLOC, lambda: self.allocate(self.reg("RDI"))),
                             (CALLOC, lambda: self.allocate(self.reg("RDI") * self.reg("RSI"))),
                             (FREE, self.release_memory), (FILL, self.fill), (TEXTURE_LOCK, self.lock),
                             (TEXTURE_CREATE, lambda: SCRATCH), (TEXTURE_UNLOCK, lambda: 0),
                             (TEXTURE_LOAD, lambda: SCRATCH), (SPRITE_LOAD, lambda: SCRATCH)):
            uc.hook_add(probe.UC_HOOK_CODE, lambda _uc, _at, _size, _data, run=handler: self.answer(run),
                        begin=BASE + rva, end=BASE + rva)
        self.call(FONT_SETUP, FONT, 0)
        uc.mem_write(FONT, pack("<Q", BASE + FONT_VTABLE))
        uc.mem_write(TEXT + 0x1800 + 0x40, pack("<Q", FONT))
        uc.mem_write(BASE + APPLICATION, pack("<Q", TEXT + 0x1800))

    def answer(self, run):
        value = run()
        if value is not None:
            self.ret(value)

    def allocate(self, size):
        at = self.heap
        self.heap += (size + 15) & ~15
        if self.heap > HEAP + HEAP_SIZE:
            return self.fail("guest heap exhausted")
        self.uc.mem_write(at, bytes(size))
        self.live[at] = size
        return at

    def release_memory(self):
        if self.live.pop(self.reg("RDI"), None) is None:
            return self.fail(f"freed {self.reg('RDI'):#x}, which is not allocated")
        return 0

    def fill(self):
        self.uc.mem_write(self.reg("RDI"), bytes(self.reg("RSI")))
        return self.reg("RDI")

    def lock(self):
        self.uc.mem_write(self.reg("RSI"), pack("<I", 0))
        return SCRATCH

    # The base class answers operator new here; the allocator below it is answered instead.
    def on_guest_helper(self, uc, address, size, data):
        pass

    def on_invalid(self, uc, access, address, size, value, data):
        self.fault = (self.reg("RIP") - BASE, address)
        return super().on_invalid(uc, access, address, size, value, data)

    def records(self):
        """[(code unit, users)] of the Rapunzel font."""
        at = self.u64(FONT + 0x30 + 8 * RAPUNZEL_FONT)
        count = self.u32(FONT + 0x18 + 4 * RAPUNZEL_FONT)
        raw = bytes(self.uc.mem_read(at, count * RECORD_BYTES))
        return [unpack("<iH", raw[i:i + 6])[::-1] for i in range(0, len(raw), RECORD_BYTES)]

    def create(self, address):
        self.fault = None
        try:
            handle = self.call(CREATE, address, RAPUNZEL_FONT)
        except RuntimeError as error:
            if self.fault == (NULL_READ, 4):
                raise NullGlyph(self.reg("RSI") & 0xFFFF) from error
            raise
        if not handle:
            raise RuntimeError("the text builder returned nothing")
        return handle

    def release(self, handle):
        self.uc.mem_write(HANDLE, pack("<Q", handle))
        self.call(RELEASE, FONT, HANDLE)
        if self.u64(HANDLE):
            raise RuntimeError("the text was not released")

    def draw(self, text):
        self.uc.mem_write(TEXT, text.encode("utf-16-be") + bytes(2))
        self.release(self.create(TEXT))


def visits(guest):
    """Rapunzel opened and closed VISITS times: problems found in the glyph users and in the game's memory."""
    problems, idle, live = [], guest.records(), dict(guest.live)
    if len(idle) != RECORDS or any(users != 1 for _, users in idle):
        problems.append(f"the font setup made {len(idle)} glyphs, not {RECORDS} with one user")
    for visit in range(1, VISITS + 1):
        handle = guest.create(BASE + PRELOAD)
        used = [users for _, users in guest.records()]
        if used != [2] * ENTRIES + [1] * (RECORDS - ENTRIES):
            problems.append(f"visit {visit}: the preload did not use each of the {ENTRIES} glyphs once: {used}")
        guest.release(handle)
        if guest.records() != idle:
            problems.append(f"visit {visit}: the glyphs did not return to their idle state")
        if guest.live.keys() != live.keys():
            problems.append(f"visit {visit}: {len(guest.live) - len(live)} allocations left behind")
    return problems


def attempt(run):
    """(the code unit the game crashed on or None, what `run` returned)"""
    try:
        return None, run()
    except NullGlyph as fault:
        return fault.args[0], None


def outcome(crash, problems=None):
    return f"crash for U+{crash:04X}" if crash is not None else f"{problems}" if problems else "no problem"


def production_change(exporter, image):
    """([(rva, bytes)], {accented letter: base letter}) of the compiled production code for `image`."""
    with tempfile.TemporaryDirectory(prefix="cfb-rapunzel-") as directory:
        path = Path(directory) / "image.bin"
        path.write_bytes(bytes(image))
        out = subprocess.run([exporter, "--export-rapunzel-font", str(path)], capture_output=True, text=True, timeout=60)
    patches = [(int(at, 16), bytes.fromhex(data)) for at, data in
               re.findall(r"^rapunzel-patch ([0-9a-f]+) ((?:[0-9a-f]{2})+)$", out.stdout, re.M)]
    letters = {chr(int(code, 16)): chr(int(base, 16)) for code, base in
               re.findall(r"^rapunzel-base ([0-9a-f]{4}) ([0-9a-f]{2})$", out.stdout, re.M)}
    if out.returncode or not patches or len(letters) != 14:
        raise SystemExit(f"FAIL: {exporter} exported no Rapunzel font change (exit {out.returncode})\n{out.stdout}{out.stderr}")
    return patches, letters


def sheet_units():
    """Every character of the pt-BR Rapunzel messages. The ASCII space is left out: the game's own mixed-case lines
    ("First Day") have it too, and the font never had it."""
    entries = json.loads(SHEET.read_text(encoding="utf-8"))["entries"]
    return sorted(set("".join(re.sub(r"\{[^}]*\}", "", entry["pt_br"]) for entry in entries)) - {" "})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("eboot", type=Path)
    parser.add_argument("exporter", type=Path)
    args = parser.parse_args()
    if not args.eboot.is_file() or hashlib.sha256(args.eboot.read_bytes()).hexdigest() != FINGERPRINT:
        print("Unicorn Rapunzel font check NOT EXECUTED: the USA 1.00 eboot.bin is unavailable", file=sys.stderr)
        return 77
    image, _, relocs, imported, _, _ = map_eboot(read_module(args.eboot))
    if bytes(image[PANEL_REQUEST:PANEL_REQUEST + 17]).hex() != PANEL_CODE:
        raise SystemExit("FAIL: Rapunzel's panel does not preload the glyphs this check runs")
    patches, letters = production_change(args.exporter, image)
    failures = []

    def patched(changes):
        copy = bytearray(image)
        for at, data in changes:
            copy[at:at + len(data)] = data
        return FontGuest(copy, relocs, imported)

    units = sheet_units()
    accented = [unit for unit in units if unit in letters]
    text = "".join(units)
    base_text = "".join(letters.get(unit, unit) for unit in units)

    crash, problems = attempt(lambda: visits(patched([])))
    print(f"original table (pt-BR off), {VISITS} visits: {outcome(crash, problems)}")
    if crash is not None or problems:
        failures.append(f"original table: {outcome(crash, problems)}")

    table_only = [(at, data) for at, data in patches if TABLE <= at < TABLE + 4 * (ENTRIES + 2)]
    crash, _ = attempt(lambda: visits(patched(table_only)))
    print(f"table changed, preload text not (before the fix): {outcome(crash)} at +{NULL_READ:#x}")
    if crash != ord("#"):
        failures.append("the table change alone did not reproduce the crash of CFB-UZTGFS")

    crash, problems = attempt(lambda: visits(patched(patches)))
    print(f"production change (pt-BR on), {VISITS} visits: {outcome(crash, problems)}")
    if crash is not None or problems:
        failures.append(f"production change: {outcome(crash, problems)}")
    crash, _ = attempt(lambda: patched(patches).draw(text))
    print(f"production change, {len(units)} characters of the pt-BR messages ({len(accented)} accented): {outcome(crash)}")
    if crash is not None or not accented:
        failures.append(f"pt-BR messages: {outcome(crash)}")

    needed = [unit for unit in accented if attempt(lambda: patched([]).draw(unit))[0] == ord(unit)]
    crash, _ = attempt(lambda: patched([]).draw(base_text))
    print(f"original table: {len(needed)} of {len(accented)} accented characters crash; the messages without accents: "
          f"{outcome(crash)}")
    if needed != accented:
        failures.append("the accented messages were expected to need the changed table")
    if crash is not None:
        failures.append(f"messages without accents: {outcome(crash)}")

    for failure in failures:
        print(f"FAIL: {failure}")
    print(f"Unicorn Rapunzel font check: {'FAILED' if failures else 'passed'} (USA 1.00 guest code executed)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
