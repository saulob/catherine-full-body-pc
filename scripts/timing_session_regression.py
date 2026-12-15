#!/usr/bin/env python3
"""Regression of the approved Autoplay sessions against a compact fixture: no game, no logs needed.

  timing_session_regression.py                      check the fixture (tests/fixtures/timing_sessions.json)
  timing_session_regression.py --logs <folder>      also compare the fixture with the session logs found there
  timing_session_regression.py --build-fixture <logs folder> <fixture>   write a fixture from captures
  timing_session_regression.py --build-interface-fixture <logs folder> <fixture>   the interface fixture of 059-062

Sessions: 067 the corrected 30 FPS reference, 068 the rejected 60 FPS block timing (a negative case), 069 the
approved 60 FPS run, 071 the approved 90 FPS run. 070 is a launcher session without gameplay. A fixture keeps, from the
first pull or push of each episode, the actions, ticks, states, cells and timestamps with the guest pointers replaced
by per-session numbers; no path, name or save data. Exit 0 only when every check passed; a missing log is reported as
SKIP, never as PASS.

Interface sessions (tests/fixtures/interface_sessions.json): 059 at 30 FPS and 060, 061, 062 at 60, 90 and 120 FPS,
before the Autoplay slide and telemetry revision. The fixture keeps each named interface result's status and numbers
and the values the dialog's automatic close field held; nothing else of the log.
"""
import argparse
import json
import math
from pathlib import Path
import re
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import puzzle_capture  # noqa: E402
import timing_baseline_import as tbi  # noqa: E402

FIXTURE = Path(__file__).resolve().parents[1] / 'tests' / 'fixtures' / 'timing_sessions.json'
INTERFACE_FIXTURE = FIXTURE.with_name('interface_sessions.json')
SESSIONS = ('067', '068', '069', '071')
INTERFACE_SESSIONS = ('059', '060', '061', '062')
INPUTS = tuple(f'{device} {kind}' for device in ('Analog stick', 'D-pad', 'Keyboard')
               for kind in ('initial repeat', 'repeat interval'))
NAMED = re.compile(r'^(?P<name>[A-Z][^:|]*?): (?P<status>[A-Z][A-Z0-9 ]*[A-Z0-9])(?: \| (?P<rest>.*))?$')
NAMED_END = re.compile(r'^(Invalidated \(|Baseline |Interface coverage|Overall result|Unrecorded )')
NAMED_NUMBERS = {
    'current_ms': re.compile(r'\| current (-?[\d.]+) ms'),
    'samples': re.compile(r'\| samples (\d+) \(median (-?[\d.]+), min (-?[\d.]+), max (-?[\d.]+)\)'),
    'ticks': re.compile(r'\| ticks (-?[\d.]+)'),
    'hz': re.compile(r'\| ([\d.]+) Hz'),
    'duty': re.compile(r'\| duty ([\d.]+)%'),
    'range': re.compile(r'\| (?:scale|lit|offset|alpha|step|progress|intensity) (-?[\d.]+)(?:\.\.| -> )(-?[\d.]+)'),
}
DIALOG_AUTO = re.compile(r'^Interface telemetry \| Dialog automatic close: .*\| step (-?[\d.]+)\.\.(-?[\d.]+)$')
AUTO_CLOSE_FRAMES = 300
# Checked from the live logs only.
LIVE_ONLY = ('074',)
KEPT_STEPS = 130
REPORT = {
    'repeated': re.compile(r'Repeated FPS: [\d.]+ \((\d+)\)'),
    'stalls': re.compile(r'VBlank stalls: (\d+)'),
    'regressions': re.compile(r'Confirmed regressions: (\d+)'),
    'commits': re.compile(r"destination committed at the player's completion (\d+), before it (\d+) \(premature\), "
                          r'after it (\d+)'),
}


def log_name(number):
    return f'catherine_full_body_{number}.log'


def compact(episodes):
    """The episodes from their first pull or push, pointers numbered in order of appearance."""
    numbers = {0: 0}

    def pointer(value):
        return numbers.setdefault(value, len(numbers))
    kept = []
    for key, steps in episodes:
        start = tbi.trigger(steps)
        if start is None:
            kept.append({'key': list(key), 'steps': []})
            continue
        steps = steps[start:start + KEPT_STEPS]
        first = steps[0]
        rows = []
        for s in steps:
            rows.append([s['frame'] - first['frame'], s['ns'] - first['ns'], s['rendered'] - first['rendered'],
                         s['action'], s['tick'], s['state'], s['state2'], list(s['world']),
                         list(s['grid']) if s['grid'] else None, list(s['target_at']) if s['target_at'] else None,
                         list(s['block_at']) if s['block_at'] else None,
                         [[*where, flags, pointer(p), pointer(q)] for where, (flags, p, q) in sorted(s['cells'].items())],
                         [[name, flags, int(p), int(q)] for name, (flags, p, q) in sorted(s['roles'].items())]])
        kept.append({'key': list(key), 'steps': rows})
    return kept


def expand(rows, rate):
    steps = []
    for frame, ns, rendered, action, tick, state, state2, world, grid, target, block, cells, roles in rows:
        steps.append({'frame': frame, 'ns': ns, 'rendered': rendered, 'action': action, 'tick': tick, 'state': state,
                      'state2': state2, 'world': tuple(world), 'cadence': -(-rate // 30),
                      'grid': tuple(grid) if grid else None, 'target_at': tuple(target) if target else None,
                      'block_at': tuple(block) if block else None,
                      'cells': {tuple(c[:3]): (c[3], c[4], c[5]) for c in cells},
                      'roles': {name: (flags, bool(p), bool(q)) for name, flags, p, q in roles}})
    return steps


def report_facts(log):
    text = log.read_text(encoding='utf-8', errors='replace')
    facts = {}
    for name, pattern in REPORT.items():
        found = pattern.findall(text)
        if found:
            value = found[-1]
            facts[name] = [int(v) for v in value] if isinstance(value, tuple) else int(value)
    return facts


def interface_facts(log):
    """The final report's named interface results (no pointer, path or name is printed there) and the distinct values
    the periodic lines showed for the dialog's automatic close."""
    lines = log.read_text(encoding='utf-8', errors='replace').splitlines()
    starts = [i for i, line in enumerate(lines) if line == 'MENU INPUT VALIDATION']
    entries = {}
    for line in lines[starts[-1] + 1:] if starts else []:
        if NAMED_END.match(line):
            break
        found = NAMED.match(line)
        if not found or line.endswith('VALIDATION'):
            continue
        rest, entry = found['rest'] or '', {'status': found['status']}
        for field, pattern in NAMED_NUMBERS.items():
            numbers = pattern.search('| ' + rest)
            if numbers:
                values = [float(v) for v in numbers.groups()]
                entry[field] = values if len(values) > 1 else values[0]
        if not rest.startswith(('original', 'current')):
            entry['detail'] = rest
        entries[found['name']] = entry
    automatic = sorted({float(v) for line in lines for found in [DIALOG_AUTO.match(line)] if found
                        for v in found.groups()})
    return {'entries': entries, 'dialog_auto_values': automatic}


def build_interface_fixture(logs, target):
    sessions = {}
    for number in INTERFACE_SESSIONS:
        log = logs / log_name(number)
        rate = tbi.capture_of(log)[2]
        sessions[number] = {'rate': rate, **interface_facts(log)}
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps({'format': 1, 'sessions': sessions}, separators=(',', ':'), sort_keys=True) + '\n',
                      encoding='ascii')


def build_fixture(logs, target):
    sessions = {}
    for number in SESSIONS:
        log = logs / log_name(number)
        build, fingerprint, rate, episodes = tbi.capture_of(log)
        sessions[number] = {'rate': rate, 'episodes': compact(episodes), 'report': report_facts(log)}
    sessions['070'] = {'launcher_only': True}
    for number in SESSIONS:
        for episode in sessions[number]['episodes']:
            episode['steps'] = [row for row in episode['steps']]
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps({'format': 1, 'sessions': sessions}, separators=(',', ':')) + '\n', encoding='ascii')


def episodes_of(fixture, number):
    session = fixture['sessions'][number]
    return session['rate'], [(tuple(e['key']), expand(e['steps'], session['rate'])) for e in session['episodes']]


def compare(fixture, reference, session):
    rrate, references = episodes_of(fixture, reference)
    srate, sessions = episodes_of(fixture, session)
    return tbi.compare_episodes(reference, rrate, references, session, srate, sessions, 'CUSA14836-1.00')


class Results:
    def __init__(self):
        self.rows = []

    def add(self, status, name, detail):
        self.rows.append((status, name, detail))
        print(f'{status} {name}: {detail}')

    def matrix(self, rate, status, detail, category='block'):
        print(f'MATRIX {rate} {category} {status} fixture {detail}')

    @property
    def failed(self):
        return any(status == 'FAIL' for status, _, _ in self.rows)


def check(fixture, logs=None):
    results = Results()
    for number in SESSIONS:
        session = fixture['sessions'].get(number)
        ok = bool(session and session['episodes'] and all(e['steps'] for e in session['episodes']))
        results.add('PASS' if ok else 'FAIL', f'fixture {number}', f'{session["rate"] if session else "?"} FPS, '
                    f'{len(session["episodes"]) if session else 0} episodes with steps')
    if results.failed:
        return results

    lines, failures = compare(fixture, '069', '071')
    ok = failures == 0 and 'Result: PASS' in lines[-1] and 'block commit: 4 PASS' in lines[-1]
    results.add('PASS' if ok else 'FAIL', '069 -> 071 (60 to 90 FPS)', lines[-1])
    results.matrix(60, 'PASS' if ok else 'FAIL', '069 approved: block commits equal the player completion')
    results.matrix(90, 'PASS' if ok else 'FAIL', '071 equals the approved 60 FPS actions, ticks, cells and commit timing')

    for number in ('069', '071'):
        lines, failures = compare(fixture, '067', number)
        tail = lines[-1]
        ok = (failures == 2 and 'sequence divergences 2 | elapsed mismatches 0' in tail and
              'player push/pull: 4 PASS' in tail and 'block commit: 1 PASS, 3 UNVERIFIED' in tail and
              'TOO FAST' not in tail and 'TOO SLOW' not in tail and 'INCONSISTENT' not in tail and
              'first divergence at tick 26: action 3 in the reference, 4 in the session' in lines[1] and
              'first divergence at tick 36: tick 0 in the reference, 1 in the session' in lines[3])
        results.add('PASS' if ok else 'FAIL', f'067 -> {number} against the 30 FPS reference',
                    'the two recorded input divergences (episodes 1 and 3), no commit or elapsed regression'
                    if ok else tail)
        results.matrix(30, 'PASS' if ok else 'FAIL', f'067 is the reference of {number}')
    lines, failures = compare(fixture, '067', '068')
    tail = lines[-1]
    rejected = failures > 0 and 'block commit: 1 TOO FAST' in tail and 'player push/pull: 4 PASS' in tail and \
        'block commit: reference 467.10 ms / 14 ticks, session 233.22 ms / 7 ticks: TOO FAST' in lines[1]
    results.add('PASS' if rejected else 'FAIL', '067 -> 068 negative regression',
                'the premature block commit is rejected although the player timing passes' if rejected else tail)

    interface = INTERFACE_FIXTURE
    interface_checks(json.loads(interface.read_text(encoding='ascii')) if interface.is_file() else None, results, logs)
    if logs is None:
        results.add('SKIP', 'live logs', 'no --logs folder given: the fixture was not compared with the captures')
        return results
    for number in SESSIONS:
        log = logs / log_name(number)
        if not log.is_file() or puzzle_capture.load(log) is None:
            results.add('SKIP', f'live log {number}', f'{log.name} or its puzzle capture is not available')
            continue
        _, _, rate, episodes = tbi.capture_of(log)
        same = compact(episodes) == fixture['sessions'][number]['episodes'] and rate == fixture['sessions'][number]['rate']
        facts = report_facts(log)
        same_report = facts == fixture['sessions'][number]['report']
        results.add('PASS' if same and same_report else 'FAIL', f'live log {number}',
                    'captures and report facts equal the fixture' if same and same_report else
                    f'the fixture differs from the log (captures equal: {same}, report equal: {same_report})')
    log = logs / log_name('070')
    if not log.is_file():
        results.add('SKIP', 'live log 070', f'{log.name} is not available')
    else:
        launcher = puzzle_capture.load(log) is None
        results.add('PASS' if launcher else 'FAIL', 'live log 070',
                    'a launcher-only session without a puzzle capture: not a gameplay validation' if launcher else
                    'it has a puzzle capture: classify it')
    unified_checks(logs, results)
    return results


def interface_checks(fixture, results, logs=None):
    """059 to 062 as they were measured: the pulse and blink kept the original's 14 and 20 ticks at every rate; the
    slide in of the 30 FPS session spans one sample of 13 updates and one the game held for two more; above 30 FPS the
    slide arrived where a constant step of 32 units a 30 Hz update spread over the frames arrives (12.5 updates), short
    of the original's 13; the input entries had no sample at all; the automatic close field held the sentinel
    0x55555580, outside its 0 to 300 frames."""
    sessions = fixture.get('sessions', {}) if fixture else {}
    missing = [number for number in INTERFACE_SESSIONS if number not in sessions]
    if missing:
        results.add('FAIL', 'interface fixture', f'sessions {", ".join(missing)} are missing')
        return
    original = 13000.0 / 30.0
    for number in INTERFACE_SESSIONS:
        session = sessions[number]
        rate, entries = session['rate'], session['entries']
        frame = 1000.0 / rate
        pulse, blink = entries.get('Autoplay warning icon pulse', {}), entries.get('Autoplay blink', {})
        kept = (pulse.get('ticks') == 14 and abs(pulse.get('current_ms', 0) - 14000 / 30) < frame and
                abs(pulse.get('hz', 0) - 2.14) < 0.011 and pulse.get('range') == [0.8, 1.0] and
                blink.get('ticks') == 20 and abs(blink.get('current_ms', 0) - 20000 / 30) < frame and
                abs(blink.get('duty', 0) - 50.0) < 2.0 and
                all(e.get('status') == ('BASELINE SAMPLE' if rate == 30 else 'PASS') for e in (pulse, blink)))
        results.add('PASS' if kept else 'FAIL', f'interface {number} pulse and blink',
                    f'{rate} FPS: pulse {pulse.get("current_ms")} ms / 14 ticks, blink {blink.get("current_ms")} ms / '
                    f'20 ticks, duty {blink.get("duty")}%')
        slide = entries.get('Autoplay panel slide in [variant 0x1]', {})
        median, low, high = (slide.get('samples') or [0, 0, 0, 0])[1:]
        if rate == 30:
            explained = abs(low - original) < frame and abs((high - low) - 2 * frame) < 5.0
            detail = (f'{low:.2f} ms is the original\'s 13 updates; {high:.2f} ms holds two more ticks in which the game '
                      f'did not move the panel, so the median {median:.2f} ms is no reference')
        else:
            stepped = math.ceil(12.5 * rate / 30.0) / rate * 1000.0
            explained = abs(median - stepped) < frame and original - median > frame / 2
            detail = (f'{median:.2f} ms is the constant step\'s {stepped:.2f} ms (12.5 updates), short of the '
                      f'original\'s {original:.2f} ms: the cause the slide thunks correct')
        results.add('PASS' if explained else 'FAIL', f'interface {number} Autoplay slide in', detail)
        slide_out = entries.get('Autoplay panel slide out [variant 0x3]', {})
        out_ms = slide_out.get('current_ms', 0)
        out_ok = (abs(out_ms - original) < frame) if rate == 30 else 0 < out_ms < original - 1.0
        results.add('PASS' if out_ok else 'FAIL', f'interface {number} Autoplay slide out',
                    f'{out_ms:.2f} ms, one sample' + ('' if rate == 30 else ', shorter than the original'))
        silent = all(entries.get(name, {}).get('status') == 'UNVERIFIED' for name in INPUTS)
        results.add('PASS' if silent else 'FAIL', f'interface {number} menu input',
                    'no input sample from the earlier telemetry (the revised schema replaces those groups)'
                    if silent else 'an input entry had samples: reclassify the session')
        values = session['dialog_auto_values']
        sentinel = values == [float(0x55555580)] and all(v < 0 or v > AUTO_CLOSE_FRAMES + 1 for v in values)
        results.add('PASS' if sentinel else 'FAIL', f'interface {number} dialog automatic close',
                    'the field held 0x55555580, outside 0 to 301: the revised probe treats it as no dialog that closes '
                    'itself' if sentinel else f'values {values}')
        ok = kept and explained and out_ok and silent and sentinel
        results.matrix(rate, 'PASS' if ok else 'FAIL', f'session {number}: pulse and blink kept, slide cause reproduced',
                       'puzzle')
        results.matrix(rate, 'PASS' if ok else 'FAIL', f'session {number}: missing input samples and the dialog '
                       'sentinel recorded', 'telemetry')
    if logs is None:
        return
    for number in INTERFACE_SESSIONS:
        log = logs / log_name(number)
        if not log.is_file():
            results.add('SKIP', f'live interface log {number}', f'{log.name} is not available')
            continue
        same = {'rate': tbi.capture_of(log)[2], **interface_facts(log)} == sessions[number]
        results.add('PASS' if same else 'FAIL', f'live interface log {number}',
                    'named interface results equal the fixture' if same else 'the fixture differs from the log')


def unified_checks(logs, results):
    """The legacy captures of 067 to 074 written as one session log each (src/puzzle_log.h), in a temporary folder:
    they must read back byte for byte, compare as their legacy files do, and 068 must still be rejected."""
    with tempfile.TemporaryDirectory(prefix='cfb-unified-') as folder:
        folder = Path(folder).resolve()
        converted = {}
        for number in SESSIONS + LIVE_ONLY:
            log = logs / log_name(number)
            legacy = puzzle_capture.load(log) if log.is_file() else None
            if legacy is None or legacy.source != 'legacy' or not legacy.fixture:
                results.add('SKIP', f'unified log {number}', f'{log.name} with its legacy capture files is not available')
                continue
            unified = folder / log.name
            text = puzzle_capture.embed_legacy(log.read_text(encoding='utf-8', errors='surrogateescape'), legacy.text,
                                               legacy.fixture, persisted=max(0, len(re.findall(r'(?m)^EPISODE ', legacy.text)) - 1))
            unified.write_bytes(text.encode('utf-8', 'surrogateescape'))
            read = puzzle_capture.load(unified)
            same = read is not None and read.source == 'final' and read.complete and read.text == legacy.text and \
                read.fixture == legacy.fixture and not read.notes
            same = same and compact(tbi.capture_of(unified)[3]) == compact(tbi.capture_of(log)[3])
            results.add('PASS' if same else 'FAIL', f'unified log {number}',
                        'one log, capture text and fixture identical to the legacy files' if same else
                        f'differs from the legacy capture ({read and read.notes})')
            converted[number] = unified
        if '067' in converted and '068' in converted:
            lines, failures = tbi.compare_sessions(converted['067'], converted['068'])
            rejected = failures > 0 and 'block commit: 1 TOO FAST' in lines[-1] and \
                'block commit: reference 467.10 ms / 14 ticks, session 233.22 ms / 7 ticks: TOO FAST' in lines[1]
            results.add('PASS' if rejected else 'FAIL', 'unified 067 -> 068 negative regression',
                        'the premature block commit is still rejected from unified logs' if rejected else lines[-1])
        if '074' in converted:
            build, _, rate, episodes = tbi.capture_of(converted['074'])
            ok = build == 'CUSA14836-1.00' and rate == 60 and len(episodes) == 4 and all(steps for _, steps in episodes)
            results.add('PASS' if ok else 'FAIL', 'unified log 074', f'{rate} FPS, {len(episodes)} episodes with steps')
    log = logs / log_name('075')
    if log.is_file():
        launcher = puzzle_capture.load(log) is None and 'Launcher: closed' in log.read_text(encoding='utf-8', errors='replace')
        results.add('PASS' if launcher else 'FAIL', 'live log 075',
                    'a launcher-only session (the Bug Report attempt): no capture' if launcher else 'it has a capture')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--logs', type=Path)
    parser.add_argument('--fixture', type=Path, default=FIXTURE)
    parser.add_argument('--build-fixture', nargs=2, metavar=('LOGS', 'FIXTURE'))
    parser.add_argument('--build-interface-fixture', nargs=2, metavar=('LOGS', 'FIXTURE'))
    args = parser.parse_args()
    if args.build_interface_fixture:
        build_interface_fixture(Path(args.build_interface_fixture[0]), Path(args.build_interface_fixture[1]))
        print(f'wrote {args.build_interface_fixture[1]}')
        return 0
    if args.build_fixture:
        build_fixture(Path(args.build_fixture[0]), Path(args.build_fixture[1]))
        print(f'wrote {args.build_fixture[1]}')
        return 0
    if not args.fixture.is_file():
        print(f'FAIL fixture: {args.fixture.name} is missing', file=sys.stderr)
        return 1
    results = check(json.loads(args.fixture.read_text(encoding='ascii')), args.logs)
    skipped = sum(1 for status, _, _ in results.rows if status == 'SKIP')
    print(f'Session regression: {"FAIL" if results.failed else "PASS"} ({len(results.rows)} checks, {skipped} skipped)')
    return 1 if results.failed else 0


if __name__ == '__main__':
    sys.exit(main())
