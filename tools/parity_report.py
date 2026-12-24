"""Prints the feature x build matrix of one validation run: parity_report.py SUMMARY_JSON windows|linux [OUTPUT].

It runs nothing: the states come from the run's summary.json and from the PARITY lines cfb-build-compat-tests printed.
Tests holds the suites that need no executable; a build column only what ran against that build's own executable.
Exit code 1 when a feature is FAIL or BLOCKED.
"""
import json
import os
import re
import sys

BUILDS = (('CUSA14836-1.00', 'USA 1.00'), ('CUSA15036-1.00', 'EU 1.00'), ('CUSA15036-1.01', 'EU 1.01'))
STATES = {'passed': 'PASS', 'failed': 'FAIL', 'crashed': 'FAIL', 'timeout': 'FAIL', 'timed out': 'FAIL',
          'interrupted': 'FAIL', 'blocked': 'BLOCKED', 'not run': 'NOT VERIFIED', 'skipped': 'SKIPPED'}
WORST = ('FAIL', 'BLOCKED', 'NOT VERIFIED', 'SKIPPED', 'PASS')
IMAGE_SUITE = 'cfb-build-compat-tests'
SYNTHETIC_IMAGE_SUITES = {'cfb-game-patch-tests', 'cfb-exit-game-tests', 'cfb-game-timing-tests',
                          'cfb-engine-probe-tests', 'cfb-rapunzel-font-tests'}
COLUMNS = ['key', 'name', 'platforms', 'scope', 'suites', 'usa_suites', 'options']


def normalized(name):
    """One name for a suite both runners label their own way."""
    name = re.sub(r'_(check|check_tests)$', '', name.lower().replace(' ', '_'))
    return 'unicorn_gameplay_probe' if name == 'unicorn_differential_run' else name


def worst(states):
    return min(states, key=WORST.index) if states else 'NOT VERIFIED'


def read_features(path):
    with open(path, encoding='utf-8') as file:
        lines = [line.rstrip('\r\n') for line in file if line.strip() and not line.startswith('#')]
    if lines[0].split('\t') != COLUMNS:
        raise ValueError(path + ': unexpected columns')
    rows = [dict(zip(COLUMNS, line.split('\t') + [''] * len(COLUMNS))) for line in lines[1:]]
    for row in rows:
        if row['scope'] not in ('image', 'host') or not set(row['platforms'].split(',')) <= {'windows', 'linux'}:
            raise ValueError('%s: bad row %s' % (path, row['key']))
    return rows


def step_log(summary, recorded):
    """The step's log, also when the run's folder is read from the other system or from a copy."""
    if not recorded or os.path.isfile(recorded):
        return recorded
    return os.path.join(os.path.dirname(os.path.abspath(summary)), 'suites', re.split(r'[\\/]', recorded)[-1])


def read_run(path):
    with open(path, encoding='utf-8') as file:
        steps = json.load(file)['steps']
    states, image = {}, {}
    for step in steps:
        states[normalized(step['name'])] = STATES.get(step['status'], 'NOT VERIFIED')
        log_path = step_log(path, step.get('log')) if step['name'] == IMAGE_SUITE else None
        if log_path and os.path.isfile(log_path):
            with open(log_path, encoding='utf-8', errors='replace') as log:
                for line in log:
                    parts = line.rstrip('\r\n').split('|', 4)
                    if parts[0] == 'PARITY' and len(parts) == 5 and parts[3] in WORST:
                        image[(parts[1], parts[2])] = (parts[3], parts[4])
    return states, image


def suite_states(names, states):
    """The states of the suites that count in this run, by name, and the names of those that did not run."""
    found, missing = {}, []
    for name in filter(None, names.split(',')):
        optional = name.endswith('?')
        name = normalized(name.rstrip('?'))
        if name in states:
            found[name] = states[name]
        else:
            missing.append(name)
            if not optional:
                found[name] = 'NOT VERIFIED'
    return found, missing


def kind(name):
    if name.endswith('-gpu-tests'):
        return 'GPU'
    return 'synthetic image' if name in SYNTHETIC_IMAGE_SUITES else 'host'


def evidence(host, usa, builds):
    parts = []
    for label in ('host', 'synthetic image', 'GPU'):
        of_kind = [state for name, state in host.items() if kind(name) == label]
        if of_kind:
            parts.append('%s %d/%d' % (label, of_kind.count('PASS'), len(of_kind)))
    if usa:
        parts.append('USA code %d/%d' % (list(usa.values()).count('PASS'), len(usa)))
    if builds:
        parts.append('real executable: ' + ', '.join(builds))
    return '; '.join(parts) or 'no suite linked to this row'


def coverage(states, missing):
    for state, label in (('FAIL', 'FAILED'), ('BLOCKED', 'BLOCKED')):
        if state in states:
            return label
    if 'PASS' not in states:
        return 'NOT VERIFIED'
    return 'PARTIAL' if missing or set(states) != {'PASS'} else 'AUTOMATED'


def build_cell(feature, folder, usa, states, image):
    """What ran against this build's own executable; '-' when no check of the row reads it."""
    found = list(usa.values()) if folder == BUILDS[0][0] else []
    if feature['scope'] == 'image':
        compat = states.get(IMAGE_SUITE, 'NOT VERIFIED')
        state, detail = image.get((feature['key'], folder), ('BLOCKED' if compat == 'BLOCKED' else 'NOT VERIFIED', ''))
        if compat == 'FAIL' and state == 'PASS' and not any(line[0] == 'FAIL' for line in image.values()):
            state = 'FAIL'
        found.append(state)
        return worst(found), state, detail
    if found:
        return worst(found), None, ''
    return ('NOT VERIFIED' if feature['usa_suites'] or not feature['suites'] else '-'), None, ''


def matrix(features, states, image, platform):
    rows = []
    for feature in features:
        if platform not in feature['platforms'].split(','):
            rows.append({'name': feature['name'], 'tests': 'NOT APPLICABLE', 'builds': ['NOT APPLICABLE'] * len(BUILDS),
                         'coverage': 'NOT APPLICABLE', 'evidence': '', 'notes': ''})
            continue
        host, missing = suite_states(feature['suites'], states)
        usa, absent = suite_states(feature['usa_suites'], states)
        missing += absent
        tests = worst(list(host.values()))
        cells, proven, notes = [], [], []
        for folder, label in BUILDS:
            cell, line, detail = build_cell(feature, folder, usa, states, image)
            cells.append(cell)
            if line == 'PASS':
                proven.append(label)
            if line == 'FAIL':
                notes.append('%s: %s' % (label, detail))
        for state, verb in (('SKIPPED', 'skipped'), ('NOT VERIFIED', 'did not run')):
            names = [name for name, value in host.items() if value == state and name not in missing]
            if names:
                notes.append('%s: %s' % (verb, ', '.join(names)))
        if missing:
            notes.append('not in this run: ' + ', '.join(missing))
        rows.append({'name': feature['name'], 'tests': tests, 'builds': cells,
                     'coverage': coverage(list(host.values()) + [cell for cell in cells if cell != '-'], missing),
                     'evidence': evidence(host, usa, proven), 'notes': '; '.join(notes)})
    return rows


def render(rows, image, platform):
    width = max(len(row['name']) for row in rows)
    line = '%%-%ds | %%-14s | %%-14s | %%-14s | %%-14s | %%-14s | %%s' % width
    proven = [label for folder, label in BUILDS if any(key[1] == folder and value[0] != 'NOT VERIFIED'
                                                       for key, value in image.items())]
    heading = ('Feature', 'Tests') + tuple(label for _, label in BUILDS) + ('Coverage', 'Evidence (passed/total)')
    out = ['PARITY MATRIX (%s)' % platform, line % heading]
    for row in rows:
        cells = (row['name'], row['tests']) + tuple(row['builds']) + (row['coverage'], row['evidence'])
        out.append((line % cells).rstrip())
    counted = [row['coverage'] for row in rows if row['coverage'] != 'NOT APPLICABLE']
    out += ['', 'Coverage: ' + ', '.join('%s %d' % (label, counted.count(label)) for label in
                                         ('AUTOMATED', 'PARTIAL', 'NOT VERIFIED', 'FAILED', 'BLOCKED')),
            'Real executables checked: ' + (', '.join(proven) if proven else 'none'),
            'Tests: suites that need no game executable. A build column: only what ran against its own executable;',
            "'-' when no check of the row reads it. PARTIAL: something passed and something stays unconfirmed.",
            'Automated checks only: no game was started, and NOT VERIFIED is not a pass.']
    notes = ['  %s: %s' % (row['name'], row['notes']) for row in rows if row['notes']]
    if notes:
        out += ['Notes'] + notes
    return '\n'.join(out) + '\n'


def main(arguments):
    if len(arguments) not in (2, 3) or arguments[1] not in ('windows', 'linux'):
        print(__doc__, file=sys.stderr)
        return 2
    table = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tests', 'parity_features.tsv')
    features = read_features(table)
    states, image = read_run(arguments[0])
    rows = matrix(features, states, image, arguments[1])
    text = render(rows, image, arguments[1])
    print(text, end='')
    if len(arguments) == 3:
        with open(arguments[2], 'w', encoding='utf-8', newline='\n') as file:
            file.write(text)
    return 1 if any(row['coverage'] in ('FAILED', 'BLOCKED') for row in rows) else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
