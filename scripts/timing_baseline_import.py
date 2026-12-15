"""Adds the authored puzzle phases of a 30 FPS session's puzzle capture to the local timing baseline.

Each sample is measured as the game's probe measures it at every frame rate: from the action step that reports the
state's first tick to the step that leaves the state. A push or pull also gives a block movement sample: from the step
that sees the destination reserved by the block to the step that sees the block committed there. Only the capture's
per-step timestamps are used; the session's report aggregates are never turned into samples. The capture does not
record the alternate gameplay condition, so it is given with --condition.

--compare checks a session's capture at any frame rate (30, 60, 90, 120, 144, 165 or 240 FPS) against a 30 FPS
reference capture of the same Autoplay route, episode by episode
and tick by tick: actions, ticks, states, grid and block cells, cell occupancy, elapsed time, and the player's and
block's push and pull timing.

Usage: python scripts/timing_baseline_import.py <session .log> <user folder> --condition 0|1 [--replace]
       python scripts/timing_baseline_import.py --compare <reference .log> <session .log>
       python scripts/timing_baseline_import.py --self-test
"""
import argparse
import math
import os
from pathlib import Path
import re
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import puzzle_capture  # noqa: E402

FORMAT = 'CFB-TIMING-5'
FORMATS = ('CFB-TIMING-4', FORMAT)
GAMEPLAY = 'ps4-estimates.r1'
SAMPLES, LIMIT, MAX_AGE = 24, 256, 90 * 24 * 3600
BEHAVIORS = 25
PUSH, PULL, HANG, BLOCK, HANG_MOVE, PULL_UP = 3, 4, 5, 9, 23, 24
BLOCK_STEPS = 4 * 30
PLAYER_CLASS = {'CUSA14836-1.00': 0x833490}
HANG_STATE2 = {0x10000000, 0x20000000, 0x40000000, 0x80000000}
STEP = re.compile(r'^  (?:before|after) frame=(\d+) ns=(\d+) rendered=(\d+) action=([0-9a-f]+) tick=(\d+) '
                  r'state=([0-9a-f]+)/([0-9a-f]+) .*? model=\((-?[\d.]+),(-?[\d.]+),(-?[\d.]+)\)')
COORDS = re.compile(r' (grid|target|block)=\((-?\d+),(-?\d+),(-?\d+)\)')
CELL = re.compile(r' (actor|target|block)=([0-9a-f]+)/(?:none|([0-9a-f]+)/([0-9a-f]+)/kind)')
EPISODE = re.compile(r'^EPISODE \d+ \| .* \| stage (\d+) floor (\d+) difficulty (\d+) \|')
PS4_ESTIMATES = ("vector-math sites get the PS4's (Jaguar) results", "give the PS4's (Jaguar) results; nothing to correct")


def phase_behavior(state, state2):
    if state2 == 0:
        return {5: PUSH, 0xb: PULL}.get(state)
    if state == 0xc1 and state2 == 0x40000000:
        return HANG
    if state2 not in HANG_STATE2:
        return None
    return HANG_MOVE if state in (0x4081, 0x8081) else PULL_UP if state == 0x281 else None


def step_cells(line):
    """The player's and block's cells, and (flags, primary, secondary) of the cells the step printed, by coordinates."""
    at = {name: tuple(int(v) for v in rest) for name, *rest in COORDS.findall(line)}
    cells, roles = {}, {}
    for name, flags, primary, secondary in CELL.findall(line):
        where = at.get('grid' if name == 'actor' else name)
        if where is not None:
            cells[where] = (int(flags, 16), int(primary or '0', 16), int(secondary or '0', 16))
            roles[name] = (cells[where][0], bool(cells[where][1]), bool(cells[where][2]))
    return {'grid': at.get('grid'), 'target_at': at.get('target'), 'block_at': at.get('block'), 'cells': cells,
            'roles': roles}


def parse_capture(path):
    """The build, boot image fingerprint, engine rate and episodes of a legacy puzzle capture file (.puzzle.txt)."""
    return parse_capture_text(Path(path).read_text(encoding='utf-8'), Path(path).name)


def capture_of(log):
    """The same for a session log, whichever way it holds its capture (scripts/puzzle_capture.py)."""
    capture = puzzle_capture.load(log)
    if capture is None or capture.source == 'none':
        raise ValueError(f'{Path(log).name}: no puzzle capture (neither embedded nor beside the log)')
    return parse_capture_text(capture.text, Path(log).name)


def parse_capture_text(text, name):
    capture = text.splitlines()
    head = re.match(r'^Boot image SHA-256 ([0-9a-f]{64}) \| engine (\d+) FPS$', capture[0] if capture else '')
    build = re.match(r'^PUZZLE CAPTURE \| build (\S+) \|', capture[1] if len(capture) > 1 else '')
    if not head or not build or build.group(1) not in PLAYER_CLASS:
        raise ValueError(f'{name}: not a puzzle capture of a supported build')
    rate = int(head.group(2))
    if rate != 30 and not 60 <= rate <= 240:
        raise ValueError(f'{name}: engine rate {rate} FPS is not a supported frame rate')
    episodes, steps = [], None
    for line in capture[2:]:
        episode = EPISODE.match(line)
        if episode:
            steps = []
            episodes.append((tuple(int(v) for v in episode.groups()), steps))
        elif steps is not None:
            step = STEP.match(line)
            if step:
                g = step.groups()
                steps.append({'frame': int(g[0]), 'ns': int(g[1]), 'rendered': int(g[2]), 'action': int(g[3], 16),
                              'tick': int(g[4]), 'state': int(g[5], 16), 'state2': int(g[6], 16),
                              'world': tuple(float(v) for v in g[7:10]), 'cadence': -(-rate // 30)})
                steps[-1].update(step_cells(line))
    return build.group(1), head.group(1), rate, episodes


def read_capture(log):
    text = log.read_text(encoding='utf-8', errors='replace')
    if '| Original 30 FPS capture' not in text or not any(line in text for line in PS4_ESTIMATES):
        raise ValueError('not a 30 FPS session with the PS4 RSQRTPS/RCPPS results')
    build, fingerprint, rate, episodes = capture_of(log)
    if rate != 30:
        raise ValueError('not a 30 FPS puzzle capture')
    return build, fingerprint, episodes


def contiguous(previous, now):
    """Consecutive action steps: one engine frame apart at 30 FPS; above it steps run on ticks, up to ceil(rate / 30)
    engine frames apart."""
    return 0 <= now['frame'] - previous['frame'] <= now['cadence'] and 0 <= now['ns'] - previous['ns'] <= 120000000 \
        and now['rendered'] >= previous['rendered']


def phase_samples(steps):
    """The probe's phase rule (gameplay_probe.c phase_step) at 30 FPS, where every action step is a tick."""
    samples, open_ = [], None
    previous = None
    for step in steps:
        if open_:
            first = open_['first']
            same = step['state'] == first['state'] and step['state2'] == first['state2']
            if not contiguous(previous, step) or step['action'] != first['action'] or \
                    (same and step['tick'] not in (open_['ticks'], open_['ticks'] + 1)):
                open_ = None
            elif same:
                open_['ticks'] = step['tick']
                previous = step
                continue
            else:
                world = math.dist(first['world'], step['world'])
                samples.append({'behavior': open_['behavior'], 'action': first['action'],
                                'variant': first['state'] | first['state2'], 'ms': (step['ns'] - first['ns']) / 1e6,
                                'world': world if 0.5 < world <= 300 else 0.0, 'ticks': open_['ticks']})
                open_ = None
        behavior = phase_behavior(step['state'], step['state2'])
        if behavior is not None and step['tick'] == 1:
            open_ = {'behavior': behavior, 'first': step, 'ticks': 1}
        previous = step
    return samples


def block_samples(steps):
    """The probe's block rule (gameplay_probe.c block_step): a pull moves the block at +0x868 into the player's cell,
    a push one cell on; the move counts from the step that sees the reservation to the step that sees the commit."""
    samples, move, previous = [], None, None
    for step in steps:
        if move and not contiguous(previous, step):
            move = None
        if move:
            move['steps'] += 1
            first = move['first']
            move['done'] = move['done'] or step['state'] != first['state'] or step['state2'] != first['state2']
            if 'block' not in move:
                if move['done']:
                    move = None
                elif reservation(move, step):
                    move.update(first=step, steps=0)
            elif (step['cells'].get(move['dest']) or (0, 0, 0))[1] == move['block']:
                samples.append({'behavior': BLOCK, 'action': move['action'], 'variant': move['variant'],
                                'ms': (step['ns'] - move['first']['ns']) / 1e6, 'world': 0.0, 'ticks': move['steps']})
                move = None
            elif move['steps'] > BLOCK_STEPS:
                move = None
        behavior = phase_behavior(step['state'], step['state2'])
        if behavior in (PUSH, PULL) and step['tick'] == 1:
            move = {'first': step, 'steps': 0, 'done': False, 'pull': behavior == PULL, 'action': step['action'],
                    'variant': step['state'] | step['state2']}
            reservation(move, step)
        previous = step
    return samples


def reservation(move, step):
    source, grid = step.get('block_at'), step.get('grid')
    if source is None or grid is None:
        return False
    move['dest'] = grid if move['pull'] else tuple(2 * s - g for s, g in zip(source, grid))
    held, dest = step['cells'].get(source), step['cells'].get(move['dest'])
    if not held or not held[1] or not dest or not dest[0] & 2 or dest[2] != held[1] or dest[1] == held[1]:
        return False
    move['block'] = held[1]
    return True


def median(values):
    values = sorted(values)
    return (values[(len(values) - 1) // 2] + values[len(values) // 2]) * 0.5


def valid(ms, world, ticks):
    return 0 < ms <= 60000 and 0 <= world <= 100000 and 0 <= ticks <= 7200


def read_baseline(path, build, fingerprint):
    """The stored groups when the file is this build's current format, as timing_validation.cpp ReadBaseline accepts
    it; None for another format, build, fingerprint or gameplay identifier."""
    words = path.read_text(encoding='ascii').split()
    if len(words) < 6 or words[0] not in FORMATS:
        return None
    if words[1:4] != [build, fingerprint, GAMEPLAY]:
        return None
    shaped = words[0] == FORMAT
    timestamp, count, at = int(words[4]), int(words[5]), 6
    if timestamp <= 0 or count > LIMIT:
        raise ValueError('corrupt baseline header')
    groups = {}
    for _ in range(count):
        key = tuple(int(v) for v in words[at:at + 8])
        n = int(words[at + 8])
        recorded = [float(v) for v in words[at + 9:at + 12]]
        recorded_ticks = float(words[at + 12])
        at += 13
        if len(key) != 8 or key[0] >= BEHAVIORS or key[3] == 0xffffffff or not 0 < n <= SAMPLES or key in groups:
            raise ValueError('corrupt baseline group')
        values = []
        for _ in range(n):
            ms, world, ticks, collected = float(words[at]), float(words[at + 1]), int(words[at + 2]), int(words[at + 3])
            at += 4
            shape = (0, 0.0, 0.0, 0.0)
            if shaped:
                shape = (int(words[at]),) + tuple(float(v) for v in words[at + 1:at + 4])
                at += 4
            if not valid(ms, world, ticks) or not 0 < collected <= timestamp or shape[0] not in (0, 1):
                raise ValueError('corrupt baseline sample')
            values.append((ms, world, ticks, collected) + shape)
        durations = [v[0] for v in values]
        measured = [median(durations), min(durations), max(durations)]
        if any(abs(a - b) > 1e-6 for a, b in zip(recorded, measured)) or recorded_ticks != median([v[2] for v in values]):
            raise ValueError('corrupt baseline statistics')
        groups[key] = values
    if at != len(words):
        raise ValueError('corrupt baseline tail')
    return groups


def write_baseline(path, build, fingerprint, groups, now):
    lines = [f'{FORMAT} {build} {fingerprint} {GAMEPLAY} {now} {len(groups)}']
    for key, values in groups.items():
        durations = [v[0] for v in values]
        stats = [median(durations), min(durations), max(durations), median([v[2] for v in values])]
        line = ' '.join(str(v) for v in key) + f' {len(values)} ' + ' '.join(repr(float(v)) for v in stats)
        for value in values:
            ms, world, ticks, collected = value[:4]
            has, *shape = value[4:] if len(value) > 4 else (0, 0.0, 0.0, 0.0)
            line += f' {repr(float(ms))} {repr(float(world))} {ticks} {collected} {has}'
            line += ''.join(f' {repr(float(v))}' for v in shape)
        lines.append(line)
    temp = path.with_name(path.name + f'.{os.getpid()}.tmp')
    temp.write_bytes(('\n'.join(lines) + '\n').encode('ascii'))
    os.replace(temp, path)


def import_session(log, user, condition, replace, now):
    build, fingerprint, episodes = read_capture(log)
    collected = int(log.stat().st_mtime)
    if not 0 < collected <= now or now - collected > MAX_AGE:
        raise ValueError('the session is older than the baseline keeps samples')
    target = user / f'timing-baseline-{build}.txt'
    groups = {}
    if target.exists():
        stored = read_baseline(target, build, fingerprint)
        if stored is None and not replace:
            raise ValueError(f'{target.name} holds another format, build or gameplay identifier: pass --replace')
        groups = stored or {}
    seen = {(key[0], v[0], v[2], v[3]) for key, values in groups.items() for v in values}
    added = {}
    frames = set()
    for (stage, floor, difficulty), steps in episodes:
        steps = [s for s in steps if s['frame'] not in frames]
        frames.update(s['frame'] for s in steps)
        for sample in phase_samples(steps) + block_samples(steps):
            value = (round(sample['ms'], 6), sample['world'], sample['ticks'], collected, 0, 0.0, 0.0, 0.0)
            if (sample['behavior'], value[0], value[2], value[3]) in seen or not valid(*value[:3]):
                continue
            key = (sample['behavior'], stage, floor, difficulty, PLAYER_CLASS[build], sample['action'],
                   sample['variant'], condition)
            if key not in groups and len(groups) == LIMIT:
                continue
            groups[key] = (groups.get(key, []) + [value])[-SAMPLES:]
            seen.add((sample['behavior'], value[0], value[2], value[3]))
            added[key] = added.get(key, 0) + 1
    if added:
        write_baseline(target, build, fingerprint, groups, now)
    return target, added, groups


TICK_MS = 1000 / 30
FIELDS = ('action', 'tick', 'state', 'state2', 'grid', 'target_at', 'block_at')


def trigger(steps):
    """The episode's first pull or push tick."""
    return next((i for i, s in enumerate(steps)
                 if s['tick'] == 1 and phase_behavior(s['state'], s['state2']) in (PUSH, PULL)), None)


def verdict(reference, current):
    if reference is None or current is None:
        return 'UNVERIFIED'
    if abs(current['ms'] - reference['ms']) > TICK_MS + 0.5:
        return 'TOO FAST' if current['ms'] < reference['ms'] else 'TOO SLOW'
    return 'PASS' if current['ticks'] == reference['ticks'] else 'INCONSISTENT'


def timing(name, reference, current):
    shown = lambda s: f"{s['ms']:.2f} ms / {s['ticks']} ticks" if s else 'not observed'
    result = verdict(reference, current)
    return f'{name}: reference {shown(reference)}, session {shown(current)}: {result}', result


def compare_episode(reference, session):
    """One line and its findings for an episode pair, from the trigger tick on."""
    a, b = trigger(reference), trigger(session)
    if a is None or b is None:
        return f'no pull or push tick in the {"reference" if a is None else "session"}', {'sequence': 1}
    ref, cur = reference[a:], session[b:]
    compared, worst, cells, divergence = 0, 0.0, 0, None
    for r, c in zip(ref, cur):
        diff = next((f for f in FIELDS if r[f] != c[f]), None)
        shared = sorted(r['roles'].keys() & c['roles'].keys())
        if diff is None:
            diff = next((f'{n} cell' for n in shared if r['roles'][n] != c['roles'][n]), None)
        if diff:
            name = diff.split()[0] if diff.endswith(' cell') else None
            divergence = (compared + 1, diff, r['roles'][name] if name else r[diff], c['roles'][name] if name else c[diff])
            break
        compared += 1
        cells += len(shared)
        worst = max(worst, abs((c['ns'] - cur[0]['ns']) - (r['ns'] - ref[0]['ns'])) / 1e6)
    findings = {'sequence': int(divergence is not None), 'elapsed': int(worst > TICK_MS)}
    if divergence:
        tick, field, was, now = divergence
        state = f'first divergence at tick {tick}: {field} {was} in the reference, {now} in the session'
    else:
        state = f'identical actions, ticks, states, grid, target and block cells and {cells} cell occupancies'
    parts = [f'{compared} ticks compared, {state}', f'elapsed max difference {worst:.2f} ms']
    for name, samples in (('player push/pull', phase_samples), ('block commit', block_samples)):
        pick = lambda steps: next((s for s in samples(steps) if s['behavior'] in (PUSH, PULL, BLOCK)), None)
        line, findings[name] = timing(name, pick(ref), pick(cur))
        parts.append(line)
    return ' | '.join(parts), findings


def compare_sessions(reference_log, session_log):
    rbuild, rimage, rrate, references = capture_of(reference_log)
    sbuild, simage, srate, sessions = capture_of(session_log)
    if (rbuild, rimage) != (sbuild, simage):
        raise ValueError('the captures are of different builds or boot images')
    return compare_episodes(Path(reference_log).name, rrate, references, Path(session_log).name, srate, sessions, sbuild)


def compare_episodes(reference_name, rrate, references, session_name, srate, sessions, build):
    lines = [f'CAPTURE COMPARISON | reference {reference_name} ({rrate} FPS) | session {session_name} '
             f'({srate} FPS) | build {build}']
    counts = {'sequence': int(len(references) != len(sessions)), 'elapsed': 0, 'player push/pull': {},
              'block commit': {}}
    for n, ((rkey, rsteps), (skey, ssteps)) in enumerate(zip(references, sessions), 1):
        if rkey != skey:
            lines.append(f'Episode {n}: stage, floor or difficulty differ ({rkey} and {skey})')
            counts['sequence'] += 1
            continue
        line, findings = compare_episode(rsteps, ssteps)
        lines.append(f'Episode {n}: {line}')
        for name, value in findings.items():
            if isinstance(value, str):
                counts[name][value] = counts[name].get(value, 0) + 1
            else:
                counts[name] += value
    if len(references) != len(sessions):
        lines.append(f'Episodes: {len(references)} in the reference, {len(sessions)} in the session')
    verdicts = lambda name: ', '.join(f'{v} {k}' for k, v in sorted(counts[name].items())) or 'none'
    failures = counts['sequence'] + counts['elapsed'] + sum(
        v for name in ('player push/pull', 'block commit') for k, v in counts[name].items() if k not in ('PASS', 'UNVERIFIED'))
    lines.append(f'Result: {"PASS" if not failures else "FAIL"} | block commit: {verdicts("block commit")} | '
                 f'player push/pull: {verdicts("player push/pull")} | sequence divergences {counts["sequence"]} | '
                 f'elapsed mismatches {counts["elapsed"]}')
    return lines, failures


def compare_self_test(root):
    def write(name, rate, commit):
        log = root / name
        log.write_text('session\n', encoding='utf-8')
        lines = ['Boot image SHA-256 ' + 'cd' * 32 + f' | engine {rate} FPS', 'PUZZLE CAPTURE | build CUSA14836-1.00 | x',
                 'EPISODE 1 | pull (action 3) | actor 1 | stage 1 floor 1 difficulty 2 | steps 1 before, 15 after']
        for i in range(16):
            action, tick, state = (1, 0, '2/0') if i == 0 else (3, 0, 'c1/40000000') if i == 15 else (3, i, 'b/0')
            grid, block = ('0,2,3', '1,2,3') if i == 15 else ('1,2,3', '2,2,3')
            cells = (' actor=0/none block=1/b10c/0/kind1' if i == 15 else
                     ' actor=1/b10c/0/kind1 block=0/none' if i >= commit else
                     ' actor=2/0/b10c/kind1 block=1/b10c/0/kind1')
            lines.append(f'  after frame={100 + i * rate // 30} ns={10 ** 12 + i * 33333333} rendered={i} '
                         f'action={action} tick={tick} state={state} grid=({grid}) previous=(1,2,3) target=(1,2,3) '
                         f'origin=(0,0,0) model=(600.000,3675.000,2250.000) block=({block})/1 animation=none '
                         f'grid@1{cells}')
        Path(str(log) + '.puzzle.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
        return log
    reference, early = write('ref.log', 30, 15), write('early.log', 60, 8)
    for rate in (60, 90, 120, 144, 165, 240):
        lines, failures = compare_sessions(reference, write(f'good{rate}.log', rate, 15))
        assert failures == 0 and 'Result: PASS' in lines[-1] and f'({rate} FPS)' in lines[0], lines
        assert 'block commit: reference 466.67 ms / 14 ticks, session 466.67 ms / 14 ticks: PASS' in lines[1], lines
    # The same sessions with the capture embedded in the log (one session log, no side files) compare the same.
    for name in ('good60.log', 'early.log'):
        legacy = root / name
        unified = root / ('unified-' + name)
        text = Path(str(legacy) + '.puzzle.txt').read_text(encoding='utf-8')
        unified.write_text('session\n' + puzzle_capture.section_text('final', 0, text, text, b''), encoding='utf-8')
        assert not Path(str(unified) + '.puzzle.txt').exists()
        assert compare_sessions(reference, unified)[1] == compare_sessions(reference, legacy)[1], name
    try:
        compare_sessions(reference, write('fast.log', 300, 15))
        raise AssertionError('an unsupported engine rate was compared')
    except ValueError:
        pass
    lines, failures = compare_sessions(reference, early)
    assert failures == 2 and 'first divergence at tick 8: actor cell' in lines[1], lines
    assert 'block commit: 1 TOO FAST | player push/pull: 1 PASS | sequence divergences 1' in lines[-1], lines
    assert 'block commit: reference 466.67 ms / 14 ticks, session 233.33 ms / 7 ticks: TOO FAST' in lines[1], lines
    assert 'player push/pull: reference 466.67 ms / 14 ticks, session 466.67 ms / 14 ticks: PASS' in lines[1], lines


def self_test():
    names = {PUSH: 'push', PULL: 'pull', HANG: 'hang'}
    with tempfile.TemporaryDirectory(prefix='cfb-baseline-import-') as root:
        root = Path(root)
        log = root / 'catherine_full_body_001.log'
        log.write_text("CPU estimates: Intel RSQRTPS/RCPPS results; the game's 49 vector-math sites get the PS4's "
                       "(Jaguar) results\nBuild: CUSA14836-1.00 | Gameplay: x | Baseline compatibility: missing | "
                       "Original 30 FPS capture\n", encoding='utf-8')
        lines = ['Boot image SHA-256 ' + 'ab' * 32 + ' | engine 30 FPS', 'PUZZLE CAPTURE | build CUSA14836-1.00 | x',
                 'EPISODE 1 | pull (action 3) | actor 1 | stage 1 floor 1 difficulty 2 | steps 2 before, 30 after']
        ns = 10 ** 12

        def step(frame, action, tick, state, state2, x=600.0, grid='1,2,3', block='0,0,0', cells=''):
            lines.append(f'  after frame={frame} ns={ns + frame * 33333333} rendered={frame} action={action:x} '
                         f'tick={tick} state={state:x}/{state2:x} grid=({grid}) previous=(1,2,3) target=(1,2,3) '
                         f'origin=(0,0,0) model=({x:.3f},3675.000,2250.000) block=({block})/1 animation=none{cells}')
        # The pulled block b10c reserves the player's cell (1,2,3) from (2,2,3) and is committed there at completion.
        reserved = ' grid@1 actor=2/0/b10c/kind1 target=2/0/b10c/kind1 block=1/b10c/0/kind1'
        frame = 100
        step(frame, 1, 0, 2, 0)
        for tick in range(1, 15):
            step(frame + tick, 3, tick, 0xb, 0, block='2,2,3', cells=reserved)
        frame += 15
        step(frame, 3, 0, 0xc1, 0x40000000, grid='0,2,3', block='1,2,3', cells=' grid@1 actor=0/none block=1/b10c/0/kind1')
        for tick in range(1, 10):
            step(frame + tick, 3, tick, 0xc1, 0x40000000)
        frame += 10
        step(frame, 3, 0, 0x80, 0x40000000)
        for tick in range(1, 9):
            step(frame + tick, 3, tick, 0x4081, 0x40000000, 750.0 if tick == 8 else 600.0)
        step(frame + 9, 3, 0, 0x80, 0x40000000, 750.0)
        step(frame + 10, 2, 1, 5, 0)
        step(frame + 11, 2, 3, 5, 0)  # a skipped tick: never a shorter push
        step(frame + 12, 2, 0, 0, 0)
        Path(str(log) + '.puzzle.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
        user = root / 'user'
        user.mkdir()
        now = int(log.stat().st_mtime) + 10
        target, added, groups = import_session(log, user, 0, False, now)
        expected = {(PULL, 0xb): (14, 0.0), (HANG, 0x400000c1): (9, 0.0), (HANG_MOVE, 0x40004081): (8, 150.0),
                    (BLOCK, 0xb): (14, 0.0)}
        assert len(added) == 4 and len(groups) == 4, added
        for key, values in groups.items():
            ticks, world = expected[(key[0], key[6])]
            assert key[1:6] == (1, 1, 2, 0x833490, 3) and key[7] == 0 and len(values) == 1
            assert values[0][2] == ticks and values[0][1] == world
            assert abs(values[0][0] - ticks * 33.333333) < 1e-3, (names.get(key[0]), values)
        assert read_baseline(target, 'CUSA14836-1.00', 'ab' * 32) == groups
        assert import_session(log, user, 0, False, now)[1] == {}  # the same session is never added twice
        legacy = target.read_text(encoding='ascii').split('\n')
        legacy[0] = legacy[0].replace(FORMAT, 'CFB-TIMING-4', 1)
        legacy[1:] = [' '.join(w for i, w in enumerate(line.split()) if i < 13 or (i - 13) % 8 < 4) for line in legacy[1:]]
        target.write_text('\n'.join(legacy), encoding='ascii')
        assert read_baseline(target, 'CUSA14836-1.00', 'ab' * 32) == groups
        write_baseline(target, 'CUSA14836-1.00', 'ab' * 32, groups, now)
        target.write_text('CFB-TIMING-2 CUSA14836-1.00 x 1 0\n', encoding='ascii')
        try:
            import_session(log, user, 0, False, now)
            raise AssertionError('an older baseline was replaced without --replace')
        except ValueError:
            pass
        assert len(import_session(log, user, 0, True, now)[1]) == 4
        log.write_text('Build: CUSA14836-1.00 | Original 30 FPS capture\n', encoding='utf-8')
        try:
            import_session(log, user, 0, True, now)
            raise AssertionError('a session without the PS4 estimates was imported')
        except ValueError:
            pass
        compare_self_test(root)
    print('timing baseline import self-test: passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('log', type=Path, nargs='?')
    parser.add_argument('user', type=Path, nargs='?')
    parser.add_argument('--condition', type=int, choices=(0, 1))
    parser.add_argument('--replace', action='store_true', help='replace a baseline of another format or identifier')
    parser.add_argument('--compare', action='store_true', help='compare <reference .log> <session .log> captures')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    if args.compare:
        if not args.log or not args.user:
            parser.error('--compare needs the 30 FPS reference log and the session log')
        try:
            lines, failures = compare_sessions(args.log, args.user)
        except (OSError, ValueError) as error:
            print(f'Not compared: {error}', file=sys.stderr)
            return 2
        for line in lines:
            print(line)
        return 1 if failures else 0
    if not args.log or not args.user or args.condition is None:
        parser.error('a session log, the user folder and --condition are required')
    try:
        target, added, groups = import_session(args.log, args.user, args.condition, args.replace, int(time.time()))
    except (OSError, ValueError) as error:
        print(f'Not imported: {error}', file=sys.stderr)
        return 1
    labels = {PUSH: 'Pushing', PULL: 'Pulling', HANG: 'Hanging', BLOCK: 'Block movement (reservation to commit)',
              HANG_MOVE: 'Hanging movement', PULL_UP: 'Climbing up from a ledge'}
    for key, values in groups.items():
        if key in added:
            durations = [v[0] for v in values]
            print(f'{labels.get(key[0], key[0])}: action 0x{key[5]:x} variant 0x{key[6]:x} | +{added[key]}, '
                  f'n={len(values)}, median {median(durations):.2f} ms, ticks {median([v[2] for v in values]):g}')
    print(f'{target.name}: {"saved" if added else "unchanged (no new samples)"}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
