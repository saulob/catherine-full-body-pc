"""Lists every suite of one or two validation runs: suite_inventory.py [--windows SUMMARY_JSON] [--linux SUMMARY_JSON]
[--output FILE]. The runners use --run FOLDER --platform windows|linux [--duration SECONDS]: it writes
suite_inventory.txt and suite_inventory.json in that run's folder and prints its short summary.

It runs nothing and knows no feature: the suites are the executor's own steps outside its Build stage. It reports
execution only, never a regional verification or a release approval. Exit code 1 when its totals differ from the
executor's summary.txt.
"""
import argparse
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from parity_report import normalized, step_log  # noqa: E402

PLATFORMS = ('windows', 'linux')
# The executor's summary labels, and the state each one is listed with.
TOTALS = (('passed', 'Passed', 'PASS'), ('failed', 'Failed', 'FAIL'), ('crashed', 'Crashed', 'CRASHED'),
          ('timeout', 'Timed out', 'TIMED OUT'), ('blocked', 'Blocked', 'BLOCKED'), ('not run', 'Not run', 'NOT RUN'),
          ('skipped', 'Skipped', 'SKIPPED'), ('interrupted', 'Interrupted', 'INTERRUPTED'))
STATES = dict([(status, state) for status, _, state in TOTALS], **{'timed out': 'TIMED OUT'})
WORST = ('FAIL', 'CRASHED', 'TIMED OUT', 'INTERRUPTED', 'BLOCKED', 'UNKNOWN', 'NOT RUN', 'SKIPPED', 'PASS')
# One script under each runner's own name for it.
SAME_SUITE = {'unicorn_msgdialog': 'unicorn_msg_dialog', 'session_fixture_regression': 'timing_session_regression',
              'timing_baseline_self-test': 'timing_baseline_import', 'session_log_self-test': 'puzzle_capture'}

COUNT = re.compile(r'(\d+) (?:[a-z ]*?)(?:checks|check cases), (\d+) (?:failures|failed)')
CHECKS_SKIPPED = re.compile(r'\((\d+) checks, (\d+) skipped\)')
FAILURES_ONLY = re.compile(r'\bOK \((\d+) failures\)|\bPASS \((\d+) failures\)')
CHECKS_FAILED = re.compile(r'^(\d+) [\w ]*check\(s\) failed')
CASE_LINE = re.compile(r'^scenario \w+:|, \d+ sessions$')
TAP = re.compile(r'^(?:\u2139|#) (tests|fail|skipped) (\d+)$')
UNITTEST = re.compile(r'^Ran (\d+) tests? in ')
UNITTEST_END = re.compile(r'^(?:OK|FAILED) \((.*)\)$')
FAILURE_LINE = re.compile(r'^\s*\|?\s*FAIL(ED)?\b|^MATRIX \d+ \S+ FAIL\b|^not ok\b')


def suite_key(name):
    key = normalized(name)
    return SAME_SUITE.get(key, key)


def read_log(path):
    """What the suite printed about itself: checks, failures, skipped cases (None when it did not say)."""
    totals, cases, tap = [], [], {}
    checks = failures = skipped = None
    skip_lines = failure_lines = 0
    with open(path, encoding='utf-8', errors='replace') as log:
        for line in log:
            line = line.strip()
            failure_lines += bool(FAILURE_LINE.match(line))
            skip_lines += line.startswith('SKIP ')
            count = COUNT.search(line)
            if count:
                (cases if CASE_LINE.search(line) else totals).append((int(count.group(1)), int(count.group(2))))
            elif CHECKS_SKIPPED.search(line):
                checks, skipped = map(int, CHECKS_SKIPPED.search(line).groups())
            elif FAILURES_ONLY.search(line):
                failures = int(next(filter(None, FAILURES_ONLY.search(line).groups())))
            elif CHECKS_FAILED.match(line):
                failures = int(CHECKS_FAILED.match(line).group(1))
            elif TAP.match(line):
                tap[TAP.match(line).group(1)] = int(TAP.match(line).group(2))
            elif UNITTEST.match(line):
                checks = int(UNITTEST.match(line).group(1))
            elif UNITTEST_END.match(line):
                ended = dict(part.split('=') for part in UNITTEST_END.match(line).group(1).split(', ') if '=' in part)
                skipped = int(ended.get('skipped', 0))
                failures = int(ended.get('failures', 0)) + int(ended.get('errors', 0))
    if totals:
        checks, failures = totals[-1]
    elif cases:
        checks, failures = (sum(values) for values in zip(*cases))
    checks, failures = tap.get('tests', checks), tap.get('fail', failures)
    skipped = tap.get('skipped', skipped if skipped is not None else skip_lines or None)
    return checks, failures, skipped, failure_lines


def read_suite(summary, step):
    state = STATES.get(step['status'], 'UNKNOWN')
    checks = failures = skipped = None
    lines = 0
    path = step_log(summary, step.get('log'))
    if path and os.path.isfile(path):
        checks, failures, skipped, lines = read_log(path)
    if state not in ('PASS', 'SKIPPED', 'NOT RUN', 'BLOCKED') and not failures:
        failures = sum(item.get('Count', 1) for item in step.get('failures') or []) or lines or '?'
    return {'name': step['name'], 'state': state, 'checks': checks, 'failures': failures, 'skipped': skipped,
            'seconds': step.get('seconds')}


def executor_totals(summary):
    path = os.path.join(os.path.dirname(os.path.abspath(summary)), 'summary.txt')
    if not os.path.isfile(path):
        return None
    with open(path, encoding='utf-8-sig', errors='replace') as file:
        text = file.read()
    suites = re.search(r'^Test suites: (\d+)$', text, re.M)
    counts = re.search(r'^Passed: .*$', text, re.M)
    if not suites or not counts:
        return None
    found = dict((label, int(value)) for label, value in re.findall(r'([A-Z][a-z ]+): (\d+)', counts.group(0)))
    return int(suites.group(1)), found


def read_run(summary):
    with open(summary, encoding='utf-8-sig') as file:
        run = json.load(file)
    steps = run.get('steps') or []
    suites, build = {}, []
    for step in steps:
        suite = read_suite(summary, step)
        if step.get('stage') == 'Build':
            build.append(suite)
            continue
        key = suite_key(step['name'])
        suites[key if key not in suites else '%s (%s)' % (key, step['name'])] = suite
    states = [suite['state'] for suite in suites.values()]
    counted = {label: states.count(state) for _, label, state in TOTALS}
    executor = executor_totals(summary)
    # The Windows summary has no Interrupted count.
    matches = executor is None or (executor[0] == len(states) and all(
        value == executor[1].get(label, value if label == 'Interrupted' else 0) for label, value in counted.items()))
    return {'suites': suites, 'build': build, 'counted': counted, 'executor': executor, 'matches': matches,
            'pending': max(run.get('total', 0) - len(steps), 0), 'result': run.get('result')}


def pair(runs, key, field, shown):
    values = []
    for platform in PLATFORMS:
        suite = runs.get(platform, {}).get('suites', {}).get(key)
        values.append('-' if suite is None or suite[field] is None else shown(suite[field]))
    return ' / '.join(values)


def render(runs):
    keys = []
    for platform in PLATFORMS:
        keys += [key for key in runs.get(platform, {}).get('suites', {}) if key not in keys]
    rows = [('Suite', 'Windows', 'Linux', 'Checks W/L', 'Failures W/L', 'Seconds W/L', 'Execution status')]
    for key in keys:
        found = [runs[platform]['suites'].get(key) for platform in PLATFORMS if platform in runs]
        found = [suite for suite in found if suite]
        status = min((suite['state'] for suite in found), key=WORST.index)
        if any(suite['skipped'] for suite in found):
            status += ' (cases skipped W/L: %s)' % pair(runs, key, 'skipped', str)
        cells = [runs.get(platform, {}).get('suites', {}).get(key) for platform in PLATFORMS]
        rows.append((key,) + tuple(suite['state'] if suite else '-' for suite in cells) +
                    (pair(runs, key, 'checks', str), pair(runs, key, 'failures', str),
                     pair(runs, key, 'seconds', lambda value: '%g' % value), status))
    widths = [max(len(row[column]) for row in rows) for column in range(len(rows[0]))]
    out = ['SUITE INVENTORY', 'Execution results only: not a regional verification, not a release approval.',
           "'-': the suite is not in that run, or it printed no such number.", '']
    out += [' | '.join(cell.ljust(width) for cell, width in zip(row, widths)).rstrip() for row in rows]
    out += ['', 'Totals']
    for platform in PLATFORMS:
        if platform not in runs:
            continue
        run = runs[platform]
        counted = ', '.join('%s %d' % (label, value) for label, value in run['counted'].items() if value)
        if run['executor'] is None:
            check = 'no summary.txt to compare'
        elif run['matches']:
            check = 'matches the executor summary'
        else:
            check = 'DIFFERS from the executor summary (%d suites: %s)' % run['executor']
        out.append('  %s: %d suites (%s); %s' % (platform, len(run['suites']), counted or 'none', check))
        if run['build']:
            broken = ['%s %s' % (step['name'], step['state']) for step in run['build'] if step['state'] != 'PASS']
            out.append('  %s build steps: %d, %s' % (platform, len(run['build']), ', '.join(broken) or 'all PASS'))
        if run['pending']:
            out.append('  %s pending, never recorded: %d steps' % (platform, run['pending']))
    return '\n'.join(out) + '\n'


def build_state(steps):
    states = {step['state'] for step in steps}
    if states & {'FAIL', 'CRASHED', 'TIMED OUT', 'BLOCKED', 'UNKNOWN'}:
        return 'FAIL'
    if 'INTERRUPTED' in states:
        return 'INTERRUPTED'
    if 'NOT RUN' in states:
        return 'INCOMPLETE'
    return 'PASS' if 'PASS' in states else 'NOT RUN'


def run_data(run, platform, duration):
    states = [suite['state'] for suite in run['suites'].values()]
    totals = {'suites': len(states)}
    for _, label, state in TOTALS:
        words = label.split()
        totals[words[0].lower() + ''.join(word.title() for word in words[1:])] = states.count(state)
    totals['unknown'] = states.count('UNKNOWN')
    checks = [suite['checks'] for suite in run['suites'].values() if suite['checks'] is not None]
    return {'schema': 1, 'platform': platform, 'result': run['result'], 'build': build_state(run['build']),
            'durationSeconds': duration, 'totals': totals,
            'checks': {'total': sum(checks), 'suitesReporting': len(checks)}, 'pendingSteps': run['pending'],
            'matchesExecutor': None if run['executor'] is None else run['matches'],
            'suites': [dict(suite, key=key) for key, suite in run['suites'].items()], 'buildSteps': run['build']}


def clock(seconds):
    hours, rest = divmod(int(seconds), 3600)
    return ('%d:' % hours if hours else '') + '%02d:%02d' % divmod(rest, 60)


def short_summary(data, folder):
    totals = data['totals']
    counts = ['%s: %d' % (label, totals[key]) for key, label in
              (('passed', 'Passed'), ('failed', 'Failed'), ('crashed', 'Crashed'), ('timedOut', 'Timed out'),
               ('blocked', 'Blocked'), ('skipped', 'Skipped'), ('notRun', 'Not run'))]
    counts += ['%s: %d' % (key.title(), totals[key]) for key in ('interrupted', 'unknown') if totals[key]]
    out = ['SUMMARY', 'Build: ' + data['build'], 'Test suites: %d' % totals['suites'], ' | '.join(counts),
           'Checks: %d (reported by %d of %d suites)' % (data['checks']['total'], data['checks']['suitesReporting'],
                                                         totals['suites'])]
    if data['pendingSteps']:
        out.append('Pending (never recorded): %d steps' % data['pendingSteps'])
    if data['matchesExecutor'] is False:
        out.append('WARNING: these counts differ from summary.txt')
    if data['durationSeconds'] is not None:
        out.append('Duration: ' + clock(data['durationSeconds']))
    out += ['Logs: %s' % folder,
            '  %s, %s' % (os.path.join(folder, 'validation.log'), os.path.join(folder, 'summary.txt')),
            '  one per suite in %s' % os.path.join(folder, 'suites'),
            'Inventory: %s (and .json)' % os.path.join(folder, 'suite_inventory.txt')]
    return '\n'.join(out) + '\n'


def write(path, text):
    with open(path, 'w', encoding='utf-8', newline='\n') as file:
        file.write(text)


def write_run(folder, platform, duration):
    run = read_run(os.path.join(folder, 'summary.json'))
    data = run_data(run, platform, duration)
    write(os.path.join(folder, 'suite_inventory.txt'), render({platform: run}))
    write(os.path.join(folder, 'suite_inventory.json'), json.dumps(data, indent=1) + '\n')
    print(short_summary(data, folder), end='')


def main(arguments):
    parser = argparse.ArgumentParser(description=__doc__)
    for platform in PLATFORMS:
        parser.add_argument('--' + platform, metavar='SUMMARY_JSON')
    parser.add_argument('--output')
    parser.add_argument('--run', metavar='FOLDER')
    parser.add_argument('--platform', choices=PLATFORMS)
    parser.add_argument('--duration', type=float)
    options = parser.parse_args(arguments)
    if options.run:
        if not options.platform:
            parser.error('--run needs --platform')
        write_run(options.run, options.platform, options.duration)
        return 0
    runs = {platform: read_run(getattr(options, platform)) for platform in PLATFORMS if getattr(options, platform)}
    if not runs:
        parser.error('give --windows, --linux or both')
    text = render(runs)
    print(text, end='')
    if options.output:
        write(options.output, text)
    return 0 if all(run['matches'] for run in runs.values()) else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
