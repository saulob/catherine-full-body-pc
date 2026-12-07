"""The puzzle capture of a session log, in either format.

Legacy sessions (067 to 074) wrote it beside the log: <log>.puzzle.txt (readable) and <log>.puzzle.bin (CFBPZL1 replay
fixture). Newer sessions embed it in the log itself (src/puzzle_log.h): one section per episode as it completes, then
a final section at the end of the session, or a hang section at a hang report, whose payload holds exactly what the two
legacy files held. After a crash only the episode sections exist; the capture is then rebuilt from them and the
"PUZZLE CAPTURE START" record, and marked incomplete.

Usage: python scripts/puzzle_capture.py --verify <log>
       python scripts/puzzle_capture.py --extract <log> <folder>     writes <log name>.puzzle.txt and .puzzle.bin there
       python scripts/puzzle_capture.py --embed-legacy <log> <new log>  a unified copy of a legacy log (tests)
       python scripts/puzzle_capture.py --self-test
Never writes beside an existing file and never changes a log.
"""
import argparse
import base64
from pathlib import Path
import re
import struct
import sys
import tempfile
import zlib

FORMAT = 1
BEGIN = re.compile(r'^=== CFB PUZZLE CAPTURE BEGIN \| (\w+) (\d+) \| format (\d+) ===$')
END = re.compile(r'^=== CFB PUZZLE CAPTURE END \| (\w+) (\d+) \| text crc32 ([0-9a-f]{8}) ===$')
PAYLOAD = re.compile(r'^PUZZLE PAYLOAD \| format (\d+) \| zlib\+base64 \| text (\d+) \| fixture (\d+) \| crc32 ([0-9a-f]{8}) '
                     r'\| encoded (\d+) in (\d+) lines$')
NO_PAYLOAD = re.compile(r'^PUZZLE PAYLOAD \| format (\d+) \| none \((.*)\)$')
START = re.compile(r'^PUZZLE CAPTURE START \| format (\d+) \| boot image SHA-256 (\S+) \| engine (\d+) FPS \| build (\S+) \| '
                   r'image base 0x([0-9a-f]+) \| board owner RVA 0x([0-9a-f]+) \+0x([0-9a-f]+) \| cell lookup RVA 0x([0-9a-f]+) '
                   r'\| support check RVA 0x([0-9a-f]+) \| cell (\d+) bytes \| actor (\d+) bytes \| snapshot (\d+) cells')
DATA = 'PUZZLE DATA '
MAGIC = b'CFBPZL1\0'
LINE_CHARS = 96


class Section:
    def __init__(self, kind, index):
        self.kind, self.index = kind, index
        self.visible = []
        self.text = self.fixture = None
        self.problems = []
        self.why_none = None


class Capture:
    def __init__(self, text, fixture, source, complete, notes=(), sections=()):
        self.text, self.fixture, self.source, self.complete = text, fixture, source, complete
        self.notes, self.sections = list(notes), list(sections)


def _sections(lines):
    sections, current, payload, data = [], None, None, []
    for line in lines:
        if current is None:
            begin = BEGIN.match(line)
            if begin:
                current, payload, data = Section(begin.group(1), int(begin.group(2))), None, []
                if int(begin.group(3)) != FORMAT:
                    current.problems.append(f'format {begin.group(3)} is not {FORMAT}')
            continue
        end = END.match(line)
        if end:
            visible = ''.join(text + '\n' for text in current.visible).encode('utf-8', 'surrogateescape')
            if (end.group(1), int(end.group(2))) != (current.kind, current.index):
                current.problems.append('END does not match BEGIN')
            if zlib.crc32(visible) != int(end.group(3), 16):
                current.problems.append('readable text CRC-32 mismatch')
            if payload:
                _decode(current, payload, data)
            elif current.why_none is None:
                current.problems.append('no PUZZLE PAYLOAD line')
            sections.append(current)
            current = None
        elif BEGIN.match(line):
            current.problems.append('cut short: a new section began before its END')
            sections.append(current)
            current, payload, data = Section(*BEGIN.match(line).group(1, 2)), None, []
            current.index = int(current.index)
        elif payload is None and current.why_none is None and line.startswith('PUZZLE PAYLOAD | '):
            match, none = PAYLOAD.match(line), NO_PAYLOAD.match(line)
            if match:
                payload = match
            elif none:
                current.why_none = none.group(2)
            else:
                current.problems.append('unreadable PUZZLE PAYLOAD line')
                current.why_none = 'unreadable'
        elif payload is not None:
            if line.startswith(DATA):
                data.append(line[len(DATA):])
            else:
                current.problems.append('a line that is not PUZZLE DATA inside the payload')
        else:
            current.visible.append(line)
    if current is not None:
        current.problems.append('cut short: no END line')
        sections.append(current)
    return sections


def _decode(section, payload, data):
    text_bytes, fixture_bytes, crc, encoded, count = (int(payload.group(2)), int(payload.group(3)),
                                                     int(payload.group(4), 16), int(payload.group(5)), int(payload.group(6)))
    joined = ''.join(data)
    if len(data) != count or len(joined) != encoded:
        section.problems.append(f'payload has {len(data)} lines and {len(joined)} characters, expected {count} and {encoded}')
        return
    try:
        raw = zlib.decompress(base64.b64decode(joined, validate=True))
    except (ValueError, zlib.error) as error:
        section.problems.append(f'payload does not decode: {error}')
        return
    if len(raw) != text_bytes + fixture_bytes or zlib.crc32(raw) != crc:
        section.problems.append('payload size or CRC-32 mismatch')
        return
    section.text = raw[:text_bytes].decode('utf-8', 'surrogateescape')
    section.fixture = raw[text_bytes:]


def _start(lines):
    for line in lines:
        match = START.match(line)
        if match:
            return match
    return None


def _rebuild(start, episodes):
    """The legacy text and fixture from the start record and complete episode sections."""
    fingerprint, rate, build = start.group(2), int(start.group(3)), start.group(4)
    base, owner, grid, lookup, support = (int(start.group(i), 16) for i in range(5, 10))
    cell, actor, cells = (int(start.group(i)) for i in range(10, 13))
    pulls = sum(1 for e in episodes if e.text.startswith('EPISODE') and '| pull (' in e.text.split('\n', 1)[0])
    text = (f'Boot image SHA-256 {fingerprint} | engine {rate} FPS\n'
            f'PUZZLE CAPTURE | build {build} | grid: board owner RVA 0x{owner:x} +0x{grid:x}, cell lookup RVA 0x{lookup:x}, '
            f'support check RVA 0x{support:x} verified | episodes {len(episodes)} (pull {pulls}, push {len(episodes) - pulls})'
            f' | pulls not stored unknown\n'
            f'Capture usable: unknown (rebuilt from {len(episodes)} episode sections; the session did not end normally)\n'
            + ''.join(e.text for e in episodes))
    fixture = MAGIC + struct.pack('<Q7I', base, 1, len(episodes), owner, grid, cell, actor, cells) + \
        b''.join(e.fixture for e in episodes)
    return text, fixture


def read_embedded(text, name='log'):
    """The capture embedded in a log's text, or None when it holds none."""
    lines = text.split('\n')
    lines = [line[:-1] if line.endswith('\r') else line for line in lines]
    sections = _sections(lines)
    start = _start(lines)
    if not sections and not start:
        return None
    notes = [f'{s.kind} {s.index}: {problem}' for s in sections for problem in s.problems]
    usable = [s for s in sections if not s.problems]
    for kind, complete in (('final', True), ('hang', False)):
        whole = [s for s in usable if s.kind == kind and s.text is not None]
        if whole:
            chosen = whole[-1]
            if kind == 'hang':
                notes.append(f'from hang section {chosen.index}: the session did not reach its final section')
            return Capture(chosen.text, chosen.fixture, kind, complete, notes, sections)
    episodes = sorted((s for s in usable if s.kind == 'episode' and s.text is not None), key=lambda s: s.index)
    if any(e.index != i + 1 for i, e in enumerate(episodes)):
        notes.append('episode sections are not numbered 1, 2, 3...: only the leading run is used')
        episodes = [e for i, e in enumerate(episodes) if all(x.index == j + 1 for j, x in enumerate(episodes[:i + 1]))]
    if not start or not episodes:
        notes.append('no final, hang or complete episode section: nothing to rebuild')
        return Capture('', b'', 'none', False, notes, sections)
    text, fixture = _rebuild(start, episodes)
    crash = [s for s in sections if s.kind == 'crash']
    notes.append(f'rebuilt from {len(episodes)} episode sections' + (' and a crash note' if crash else ''))
    return Capture(text, fixture, 'rebuilt', False, notes, sections)


def load(log):
    """The capture of a session log: embedded sections first, else the legacy files beside it; None without one."""
    log = Path(log)
    embedded = read_embedded(log.read_text(encoding='utf-8', errors='surrogateescape'), log.name) if log.is_file() else None
    if embedded is not None and embedded.source != 'none':
        return embedded
    legacy_text, legacy_bin = Path(str(log) + '.puzzle.txt'), Path(str(log) + '.puzzle.bin')
    if legacy_text.is_file():
        fixture = legacy_bin.read_bytes() if legacy_bin.is_file() else b''
        notes = [] if fixture else ['the legacy .puzzle.bin is missing']
        return Capture(legacy_text.read_text(encoding='utf-8'), fixture, 'legacy', True, notes)
    return embedded


def b64_lines(raw):
    encoded = base64.b64encode(zlib.compress(raw, 9)).decode('ascii')
    return encoded, [DATA + encoded[i:i + LINE_CHARS] for i in range(0, len(encoded), LINE_CHARS)]


def section_text(kind, index, visible, payload_text, fixture):
    """A section exactly as src/puzzle_log.c writes it."""
    if visible and not visible.endswith('\n'):
        visible += '\n'
    out = f'=== CFB PUZZLE CAPTURE BEGIN | {kind} {index} | format {FORMAT} ===\n' + visible
    raw = payload_text.encode('utf-8', 'surrogateescape') + fixture
    if raw:
        encoded, data = b64_lines(raw)
        out += (f'PUZZLE PAYLOAD | format {FORMAT} | zlib+base64 | text {len(raw) - len(fixture)} | fixture {len(fixture)} '
                f'| crc32 {zlib.crc32(raw):08x} | encoded {len(encoded)} in {len(data)} lines\n') + '\n'.join(data) + '\n'
    else:
        out += f'PUZZLE PAYLOAD | format {FORMAT} | none (no capture)\n'
    crc = zlib.crc32(visible.encode('utf-8', 'surrogateescape'))
    return out + f'=== CFB PUZZLE CAPTURE END | {kind} {index} | text crc32 {crc:08x} ===\n'


def split_episodes(text):
    """(header lines, [episode text]) of a legacy capture text without its 'Boot image' line."""
    parts = re.split(r'(?m)^(?=EPISODE \d+ \|)', text)
    return parts[0], parts[1:]


def episode_fixtures(fixture):
    if not fixture.startswith(MAGIC) or len(fixture) < 44:
        return None
    _, version, count, _, _, cell, actor, cells = struct.unpack_from('<Q7I', fixture, 8)
    size = 8 + 2 * (32 + 12 + 4 + actor + cells * cell)
    body = fixture[44:]
    if version != 1 or len(body) != count * size:
        return None
    return [body[i * size:(i + 1) * size] for i in range(count)]


def embed_legacy(log_text, capture_text, fixture, persisted=None):
    """A unified log of a legacy session: the log, a start record, its episodes as sections, then the final section."""
    head, rest = capture_text.split('\n', 1)
    boot = re.match(r'^Boot image SHA-256 (\S+) \| engine (\d+) FPS$', head)
    header, episodes = split_episodes(rest)
    slices = episode_fixtures(fixture)
    grid = re.search(r'build (\S+) \| grid: board owner RVA 0x([0-9a-f]+) \+0x([0-9a-f]+), cell lookup RVA 0x([0-9a-f]+), '
                     r'support check RVA 0x([0-9a-f]+)', header)
    if not boot or not grid or slices is None or len(slices) != len(episodes):
        raise ValueError('not a legacy capture with matching text and fixture')
    base, _, _, _, _, cell, actor, cells = struct.unpack_from('<Q7I', fixture, 8)
    start = (f'PUZZLE CAPTURE START | format {FORMAT} | boot image SHA-256 {boot.group(1)} | engine {boot.group(2)} FPS | '
             f'build {grid.group(1)} | image base 0x{base:x} | board owner RVA 0x{grid.group(2)} +0x{grid.group(3)} | '
             f'cell lookup RVA 0x{grid.group(4)} | support check RVA 0x{grid.group(5)} | cell {cell} bytes | actor {actor} '
             f'bytes | snapshot {cells} cells | window 12 before, 90 after | newest episodes kept 6\n')
    persisted = len(episodes) if persisted is None else persisted
    out = log_text if log_text.endswith('\n') or not log_text else log_text + '\n'
    out += start
    for i in range(persisted):
        out += section_text('episode', i + 1, episodes[i], episodes[i], slices[i])
    visible = header + (f'Episodes 1 to {persisted}: in the episode sections above\n' if persisted else '') + \
        ''.join(episodes[persisted:])
    return out + section_text('final', persisted, visible, capture_text, fixture)


def _exclusive_write(path, data):
    with open(path, 'xb') as out:
        out.write(data)


def extract(log, folder):
    capture = load(log)
    if capture is None or capture.source == 'none':
        raise SystemExit(f'{Path(log).name}: no puzzle capture')
    folder = Path(folder).resolve(strict=True)
    if not folder.is_dir():
        raise SystemExit(f'{folder} is not a folder')
    name = Path(log).name
    _exclusive_write(folder / f'{name}.puzzle.txt', capture.text.encode('utf-8', 'surrogateescape'))
    if capture.fixture:
        _exclusive_write(folder / f'{name}.puzzle.bin', capture.fixture)
    return capture


def describe(capture):
    if capture is None:
        return 'no puzzle capture'
    state = 'complete' if capture.complete else 'INCOMPLETE'
    episodes = len(re.findall(r'(?m)^EPISODE \d+ \|', capture.text))
    return (f'puzzle capture: {capture.source}, {state}, {episodes} episodes, text {len(capture.text.encode())} bytes, '
            f'fixture {len(capture.fixture)} bytes, sections {len(capture.sections)}'
            + ''.join(f'\n  note: {note}' for note in capture.notes))


def self_test():
    failures = []

    def check(condition, what):
        print(('PASS ' if condition else 'FAIL ') + what)
        if not condition:
            failures.append(what)

    actor, cells = 0x900, 45 * 0x28
    slice_bytes = 8 + 2 * (48 + actor + cells)
    episodes = []
    for e in range(3):
        steps = ''.join(f'  after frame={100 + e * 10 + i} ns={i * 33333333} rendered={i} action=3 tick={i} state=b/0 grid=(1,2,3)'
                        f' previous=(1,2,3) target=(1,2,4) origin=(1,2,3) model=(0.000,0.000,0.000) block=(1,2,4)/1'
                        f' animation=0:0.00000 grid@1000 actor=1/none\n' for i in range(5))
        episodes.append(f'EPISODE {e + 1} | pull (action 3) | actor 10 | stage 1 floor 1 difficulty 2 | steps 0 before, 5 after'
                        f' | events 0 (dropped 0)\n  start snapshot: frame 1 actor read, grid@1000, cells 45/45 around (1,2,3)'
                        f' | next action snapshot: none (no action start within the window)\n' + steps)
    header = ('PUZZLE CAPTURE | build CUSA14836-1.00 | grid: board owner RVA 0xb5ca48 +0x78260, cell lookup RVA 0x228310, '
              'support check RVA 0x1a023c verified | episodes 3 (pull 3, push 0) | pulls not stored 2\nCapture usable: yes\n')
    text = 'Boot image SHA-256 ' + 'ab' * 32 + ' | engine 60 FPS\n' + header + ''.join(episodes)
    slices = [bytes([e + 1]) * slice_bytes for e in range(3)]
    fixture = MAGIC + struct.pack('<Q7I', 0x1000000000, 1, 3, 0xb5ca48, 0x78260, 0x28, actor, 45) + b''.join(slices)
    log = 'Session: started\nPuzzle line\n'
    unified = embed_legacy(log, text, fixture, persisted=2)
    whole = read_embedded(unified)
    check(whole and whole.source == 'final' and whole.complete and whole.text == text and whole.fixture == fixture,
          'final section: text and fixture round-trip byte for byte')
    check(not whole.notes, 'final section: every integrity check passes')

    crashed = unified[:unified.index('=== CFB PUZZLE CAPTURE BEGIN | final')] + \
        section_text('crash', 1, 'Crash during capture | episodes stored 3, persisted above 2\n', '', b'')
    rebuilt = read_embedded(crashed)
    _, rebuilt_episodes = split_episodes(rebuilt.text.split('\n', 1)[1])
    check(rebuilt.source == 'rebuilt' and not rebuilt.complete and rebuilt_episodes == episodes[:2],
          'crash: the two persisted episodes are rebuilt, marked incomplete')
    check(episode_fixtures(rebuilt.fixture) == slices[:2], 'crash: the rebuilt fixture holds the persisted episodes')

    cut = unified[:unified.index('PUZZLE DATA', unified.index('BEGIN | final')) + 40]
    interrupted = read_embedded(cut)
    check(interrupted.source == 'rebuilt' and any('cut short' in n for n in interrupted.notes),
          'interrupted final section: detected, the complete episodes still load')

    damaged = unified.replace('PUZZLE DATA ', 'PUZZLE DATA A', 1)
    check(any('decode' in n or 'mismatch' in n or 'characters' in n for n in read_embedded(damaged).notes),
          'a damaged payload is refused, never decoded silently')
    edited = unified.replace('Capture usable: yes', 'Capture usable: no ', 1)
    check(any('readable text CRC-32' in n for n in read_embedded(edited).notes), 'an edited readable record is detected')

    hang = unified[:unified.index('=== CFB PUZZLE CAPTURE BEGIN | final')] + section_text('hang', 1, header, text, fixture)
    at_hang = read_embedded(hang)
    check(at_hang.source == 'hang' and at_hang.text == text and not at_hang.complete, 'hang section: whole capture, marked')

    check(read_embedded('Session: started\nno capture\n') is None, 'a log without capture reads as none')

    with tempfile.TemporaryDirectory(prefix='cfb-puzzle-') as directory:
        root = Path(directory).resolve()
        legacy = root / 'catherine_full_body_900.log'
        legacy.write_text(log, encoding='utf-8')
        Path(str(legacy) + '.puzzle.txt').write_text(text, encoding='utf-8')
        Path(str(legacy) + '.puzzle.bin').write_bytes(fixture)
        old = load(legacy)
        check(old.source == 'legacy' and old.text == text and old.fixture == fixture, 'legacy log: its side files load')
        new = root / 'catherine_full_body_901.log'
        new.write_text(unified, encoding='utf-8', newline='\n')
        out = root / 'out'
        out.mkdir()
        extract(new, out)
        check((out / f'{new.name}.puzzle.txt').read_text(encoding='utf-8') == text and
              (out / f'{new.name}.puzzle.bin').read_bytes() == fixture, 'extraction writes the legacy files exactly')
        try:
            extract(new, out)
            check(False, 'extraction never overwrites')
        except FileExistsError:
            check(True, 'extraction never overwrites')
        check(sorted(p.name for p in root.iterdir()) == sorted([legacy.name, legacy.name + '.puzzle.txt',
              legacy.name + '.puzzle.bin', new.name, 'out']), 'nothing else was written')
    print(f'puzzle capture self-test: {"FAIL" if failures else "PASS"} ({len(failures)} failures)')
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--verify', type=Path)
    parser.add_argument('--extract', nargs=2, type=Path, metavar=('LOG', 'FOLDER'))
    parser.add_argument('--embed-legacy', nargs=2, type=Path, metavar=('LOG', 'NEW_LOG'))
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if args.verify:
        capture = load(args.verify)
        print(describe(capture))
        return 0 if capture is not None and capture.source != 'none' and not any(
            s.problems for s in capture.sections) else 1
    if args.extract:
        print(describe(extract(*args.extract)))
        return 0
    if args.embed_legacy:
        log, target = args.embed_legacy
        capture = load(log)
        if capture is None or capture.source != 'legacy':
            raise SystemExit(f'{log.name}: not a legacy log with a puzzle capture')
        text = embed_legacy(log.read_text(encoding='utf-8', errors='surrogateescape'), capture.text, capture.fixture)
        _exclusive_write(target, text.encode('utf-8', 'surrogateescape'))
        return 0
    parser.print_help()
    return 2


if __name__ == '__main__':
    sys.exit(main())
