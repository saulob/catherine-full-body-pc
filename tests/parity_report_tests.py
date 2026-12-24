"""Tests of tools/parity_report.py on synthetic runs, and of tests/parity_features.tsv against the suites that exist."""
import contextlib
import fnmatch
import importlib.util
import io
import json
import os
import re
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPEC = importlib.util.spec_from_file_location('parity_report', os.path.join(ROOT, 'tools', 'parity_report.py'))
report = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(report)
SPEC = importlib.util.spec_from_file_location('suite_inventory', os.path.join(ROOT, 'tools', 'suite_inventory.py'))
inventory = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(inventory)
FEATURES = report.read_features(os.path.join(ROOT, 'tests', 'parity_features.tsv'))
USA, EU, EU101 = (folder for folder, _ in report.BUILDS)


def read(*parts):
    with open(os.path.join(ROOT, *parts), encoding='utf-8') as file:
        return file.read()


def suites(row, optional=True):
    names = [name for column in ('suites', 'usa_suites') for name in row[column].split(',') if name]
    return [name.rstrip('?') for name in names if optional or not name.endswith('?')]


class ParityReport(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(prefix='cfb-parity-')
        self.addCleanup(self.folder.cleanup)

    def run_report(self, changed=None, lines=None, platform='windows', without=()):
        """A run in which everything passed except `changed`, with the image lines given."""
        log = os.path.join(self.folder.name, 'compat.log')
        if lines is None:
            lines = ['PARITY|%s|%s|PASS|real executable' % (row['key'], USA) for row in FEATURES if row['scope'] == 'image']
        with open(log, 'w', encoding='utf-8') as file:
            file.write('\n'.join(['noise | not a line'] + lines) + '\n')
        names = {name for row in FEATURES for name in suites(row)} | {report.IMAGE_SUITE}
        steps = [{'name': name, 'status': (changed or {}).get(name, 'passed'), 'log': log if name == report.IMAGE_SUITE else ''}
                 for name in sorted(names) if name not in without]
        summary = os.path.join(self.folder.name, 'summary.json')
        with open(summary, 'w', encoding='utf-8') as file:
            json.dump({'steps': steps}, file)
        output = os.path.join(self.folder.name, 'parity.txt')
        with contextlib.redirect_stdout(io.StringIO()) as printed:
            code = report.main([summary, platform, output])
        with open(output, encoding='utf-8') as file:
            text = file.read()
        self.assertEqual(printed.getvalue(), text)
        states, image = report.read_run(summary)
        rows = report.matrix(FEATURES, states, image, platform)
        self.rows = {feature['key']: row for feature, row in zip(FEATURES, rows)}
        return code, text, {key: [row['tests']] + row['builds'] for key, row in self.rows.items()}

    def row(self, states, suites='', usa_suites='', scope='host', image=None):
        feature = dict(zip(report.COLUMNS, ['k', 'Row', 'windows,linux', scope, suites, usa_suites, '']))
        return report.matrix([feature], states, image or {}, 'windows')[0]

    def test_missing_executables_are_never_a_pass(self):
        code, text, cells = self.run_report()
        self.assertEqual(code, 0)
        self.assertEqual(cells['cutscene-borders'], ['PASS', 'PASS', 'NOT VERIFIED', 'NOT VERIFIED'])
        self.assertEqual(self.rows['cutscene-borders']['coverage'], 'PARTIAL')
        self.assertIn('Real executables checked: USA 1.00\n', text)
        code, text, cells = self.run_report(lines=[])
        self.assertEqual(cells['skip-intro'], ['PASS'] + ['NOT VERIFIED'] * 3)
        self.assertIn('Real executables checked: none', text)

    def test_a_shared_suite_never_passes_for_a_build(self):
        _, _, cells = self.run_report()
        self.assertEqual(cells['controllers'], ['PASS', '-', '-', '-'])
        self.assertEqual(self.rows['controllers']['coverage'], 'AUTOMATED')
        self.assertEqual(cells['saves'], ['PASS', 'PASS', 'NOT VERIFIED', 'NOT VERIFIED'])

    def test_each_build_answers_for_itself(self):
        lines = ['PARITY|online-play|%s|PASS|real executable' % USA, 'PARITY|online-play|%s|FAIL|online screens' % EU,
                 'PARITY|online-play|%s|PASS|real executable' % EU101]
        code, text, cells = self.run_report(lines=lines)
        self.assertEqual((code, cells['online-play']), (1, ['PASS', 'PASS', 'FAIL', 'PASS']))
        self.assertIn('EU 1.00: online screens', text)

    def test_suite_states(self):
        for status, state, code in (('failed', 'FAIL', 1), ('crashed', 'FAIL', 1), ('timed out', 'FAIL', 1),
                                    ('timeout', 'FAIL', 1), ('blocked', 'BLOCKED', 1), ('not run', 'NOT VERIFIED', 0),
                                    ('skipped', 'SKIPPED', 0), ('something new', 'NOT VERIFIED', 0)):
            result, _, cells = self.run_report({'cfb-pad-tests': status})
            self.assertEqual((result, cells['controllers']), (code, [state, '-', '-', '-']), status)
            self.assertEqual(cells['dlc'][0], 'PASS')

    def test_passed_failed_skipped_and_partial_coverage(self):
        row = self.row({'cfb-a-tests': 'PASS', 'cfb-b-tests': 'PASS'}, 'cfb-a-tests,cfb-b-tests')
        self.assertEqual((row['tests'], row['coverage'], row['evidence']), ('PASS', 'AUTOMATED', 'host 2/2'))
        row = self.row({'cfb-a-tests': 'PASS', 'cfb-b-tests': 'FAIL'}, 'cfb-a-tests,cfb-b-tests')
        self.assertEqual((row['tests'], row['coverage'], row['evidence']), ('FAIL', 'FAILED', 'host 1/2'))
        row = self.row({'cfb-a-tests': 'PASS', 'cfb-x-gpu-tests': 'SKIPPED'}, 'cfb-a-tests,cfb-x-gpu-tests?')
        self.assertEqual((row['tests'], row['coverage']), ('SKIPPED', 'PARTIAL'))
        self.assertEqual((row['evidence'], row['notes']), ('host 1/1; GPU 0/1', 'skipped: cfb-x-gpu-tests'))
        row = self.row({'cfb-x-gpu-tests': 'SKIPPED'}, 'cfb-x-gpu-tests')
        self.assertEqual((row['tests'], row['coverage']), ('SKIPPED', 'NOT VERIFIED'))
        row = self.row({'cfb-a-tests': 'PASS'}, 'cfb-a-tests,cfb-b-tests?')
        self.assertEqual((row['coverage'], row['notes']), ('PARTIAL', 'not in this run: cfb-b-tests'))
        row = self.row({'cfb-game-patch-tests': 'PASS'}, 'cfb-game-patch-tests', scope='image')
        self.assertEqual((row['builds'], row['coverage']), (['NOT VERIFIED'] * 3, 'PARTIAL'))
        self.assertEqual(row['evidence'], 'synthetic image 1/1')

    def test_a_failed_image_suite_leaves_no_pass_without_its_failing_line(self):
        image = {('k', USA): ('PASS', 'real executable')}
        row = self.row({report.IMAGE_SUITE: 'FAIL'}, scope='image', image=image)
        self.assertEqual((row['builds'][0], row['coverage']), ('FAIL', 'FAILED'))

    def test_usa_code_says_nothing_about_other_builds(self):
        code, _, cells = self.run_report({'unicorn_save_progress': 'failed'})
        self.assertEqual((code, cells['saves']), (1, ['PASS', 'FAIL', 'NOT VERIFIED', 'NOT VERIFIED']))

    def test_required_and_optional_suites(self):
        code, text, cells = self.run_report(without=('cfb-online-hle-tests', 'cfb-trophy-tests'))
        self.assertEqual((code, cells['online-play'][:2]), (0, ['PASS', 'PASS']))
        self.assertIn('not in this run: cfb-online-hle-tests', text)
        self.assertEqual(cells['trophies'][0], 'NOT VERIFIED')

    def test_a_blocked_image_suite_blocks(self):
        code, _, cells = self.run_report({report.IMAGE_SUITE: 'blocked'}, lines=[])
        self.assertEqual((code, cells['exit-game']), (1, ['PASS'] + ['BLOCKED'] * 3))

    def test_platform_only_rows(self):
        self.assertEqual(self.run_report()[2]['linux-package'], ['NOT APPLICABLE'] * 4)
        self.assertEqual(self.run_report(platform='linux')[2]['windows-package'], ['NOT APPLICABLE'] * 4)

    def test_a_row_without_suites_is_not_verified(self):
        row = self.row({'cfb-a-tests': 'PASS'})
        self.assertEqual((row['tests'], row['builds']), ('NOT VERIFIED', ['NOT VERIFIED'] * 3))
        self.assertEqual((row['coverage'], row['evidence']), ('NOT VERIFIED', 'no suite linked to this row'))

    def test_logs_of_a_run_recorded_elsewhere(self):
        summary = os.path.join(self.folder.name, 'summary.json')
        os.mkdir(os.path.join(self.folder.name, 'suites'))
        with open(os.path.join(self.folder.name, 'suites', 'compat.log'), 'w', encoding='utf-8') as file:
            file.write('PARITY|skip-intro|%s|PASS|real executable\n' % USA)
        for recorded in ('/mnt/nowhere/suites/compat.log', 'Q:\\nowhere\\suites\\compat.log'):
            with open(summary, 'w', encoding='utf-8') as file:
                json.dump({'steps': [{'name': report.IMAGE_SUITE, 'status': 'passed', 'log': recorded}]}, file)
            self.assertIn(('skip-intro', USA), report.read_run(summary)[1], recorded)

    def test_every_launcher_setting_has_a_row(self):
        names = {}
        for header in ('settings.h', 'online_settings.h'):
            names.update(re.findall(r'^inline constexpr char (k\w+Key)\[\] = "([^"]+)";', read('launcher', header), re.M))
        base = re.search(r'kBaseSettings\[\] = \{(.*?)\n\};', read('launcher', 'settings.cpp'), re.S).group(1)
        keys = {names[name] for name in re.findall(r'\{(k\w+Key),', base)}
        keys |= set(re.findall(r'\{"((?:key|hotkey)_\w+)",', read('src', 'cfb_keys.c')))
        keys |= set(re.findall(r'\{"(pad_\w+)",', read('src', 'cfb_pad_bindings.c')))
        self.assertGreater(len(keys), 60)
        patterns = [pattern for row in FEATURES for pattern in row['options'].split(',') if pattern]
        for key in sorted(keys):
            self.assertTrue(any(fnmatch.fnmatchcase(key, pattern) for pattern in patterns), key)
        for pattern in patterns:
            self.assertTrue(fnmatch.filter(keys, pattern), pattern)

    def test_names_of_both_runners(self):
        for windows, linux in (('unicorn_save_progress', 'Unicorn save progress check'),
                               ('unicorn_rapunzel_font', 'Unicorn Rapunzel font check'),
                               ('unicorn_cutscene_borders', 'Unicorn cutscene borders check'),
                               ('linux_package', 'Linux package check tests')):
            self.assertEqual(report.normalized(windows), report.normalized(linux))
        self.assertEqual(report.normalized('release_check_tests.ps1'), 'release_check_tests.ps1')

    def test_the_table_names_real_suites(self):
        cmake, compat = read('CMakeLists.txt'), read('tests', 'build_compat_tests.cpp')
        self.assertEqual(len({row['key'] for row in FEATURES}), len(FEATURES))
        printed = set(re.findall(r'^        \{"([a-z0-9-]+)", \{', compat, re.M))
        self.assertEqual(printed, {row['key'] for row in FEATURES if row['scope'] == 'image'})
        targets = set(re.findall(r'^\s*add_executable\((cfb-[\w-]+)', cmake + read('launcher', 'CMakeLists.txt'), re.M))
        for names in re.findall(r'^foreach \(suite ([^)]*)\)', cmake, re.M):
            targets |= {'cfb-%s-tests' % name for name in names.split()}
        for name in {name for row in FEATURES for name in suites(row)}:
            if name.startswith('cfb-'):
                self.assertIn(name, targets)

    def test_both_runners_run_what_the_table_requires(self):
        windows = read('tools', '_test_modes.ps1').split('    Parity = @{')[1].split('\n    }')[0]
        linux = re.search(r'^parity_suites=\((.*?)\)', read('tools', 'build.sh'), re.M | re.S).group(1).split()
        listed = re.search(r'Suites = @\((.*?)\)', windows, re.S).group(1)
        self.assertEqual(re.findall(r"'([^']+)'", listed), linux)
        required = {name for row in FEATURES for name in suites(row, optional=False) if name.startswith('cfb-')}
        self.assertEqual(required | {report.IMAGE_SUITE}, set(linux))


class SuiteInventory(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(prefix='cfb-inventory-')
        self.addCleanup(self.folder.cleanup)

    def write(self, platform, suites, totals=None, build=(), total=None):
        """A run of (name, status, log text) steps; `totals` is what its summary.txt counts, the truth by default."""
        folder = os.path.join(self.folder.name, platform)
        os.makedirs(os.path.join(folder, 'suites'))
        steps = []
        for index, (name, status, text) in enumerate(list(build) + list(suites)):
            log = os.path.join(folder, 'suites', '%d.log' % index)
            with open(log, 'w', encoding='utf-8') as file:
                file.write(text)
            steps.append({'name': name, 'stage': 'Build' if index < len(build) else 'Standard tests',
                          'status': status, 'seconds': 2, 'log': log})
        summary = os.path.join(folder, 'summary.json')
        with open(summary, 'w', encoding='utf-8') as file:
            json.dump({'total': total or len(steps), 'steps': steps}, file)
        statuses = [status for _, status, _ in suites]
        counted = dict({label: statuses.count(status) for status, label, _ in inventory.TOTALS}, **(totals or {}))
        with open(os.path.join(folder, 'summary.txt'), 'w', encoding='utf-8') as file:
            file.write('Test suites: %d\n%s\n' % (len(suites), ' | '.join('%s: %d' % item for item in counted.items())))
        return summary

    def inventory(self, **summaries):
        output = os.path.join(self.folder.name, 'suites.txt')
        arguments = [part for platform, path in summaries.items() for part in ('--' + platform, path)]
        with contextlib.redirect_stdout(io.StringIO()) as printed:
            code = inventory.main(arguments + ['--output', output])
        with open(output, encoding='utf-8') as file:
            self.assertEqual(printed.getvalue(), file.read())
        rows = {}
        for line in printed.getvalue().splitlines():
            cells = [cell.strip() for cell in line.split(' | ')]
            if len(cells) == 7:
                rows[cells[0]] = cells[1:]
        return code, printed.getvalue(), rows

    def test_every_suite_is_listed_without_being_known(self):
        names = ['cfb-brand-new-tests', 'a new script.ps1', 'cfb-tests']
        summary = self.write('windows', [(name, 'passed', '12 checks, 0 failures\n') for name in names],
                             build=[('build-tests', 'passed', '')])
        code, text, rows = self.inventory(windows=summary)
        self.assertEqual(code, 0)
        for name in names:
            self.assertEqual(rows[inventory.suite_key(name)], ['PASS', '-', '12 / -', '0 / -', '2 / -', 'PASS'])
        self.assertNotIn('build-tests', rows)
        self.assertIn('windows: 3 suites (Passed 3); matches the executor summary', text)
        self.assertIn('windows build steps: 1, all PASS', text)
        for _, label in report.BUILDS:
            self.assertNotIn(label, text)

    def test_no_failure_is_omitted(self):
        summary = self.write('linux', [('cfb-a-tests', 'failed', 'FAIL line 3: x\n20 checks, 2 failures\n'),
                                       ('cfb-b-tests', 'failed', 'FAIL line 1: y\nFAIL line 2: z\n'),
                                       ('cfb-c-tests', 'crashed', ''), ('cfb-d-tests', 'timed out', ''),
                                       ('cfb-e-tests', 'failed', '1 controller prompt check(s) failed\n'),
                                       ('cfb-f-tests', 'interrupted', ''), ('cfb-g-tests', 'something new', '')],
                             build=[('build-tests', 'failed', '')])
        _, text, rows = self.inventory(linux=summary)
        self.assertEqual([rows['cfb-%s-tests' % name][3] for name in 'abcdefg'],
                         ['- / 2', '- / 2', '- / ?', '- / ?', '- / 1', '- / ?', '- / ?'])
        self.assertEqual([rows['cfb-%s-tests' % name][5] for name in 'abcdefg'],
                         ['FAIL', 'FAIL', 'CRASHED', 'TIMED OUT', 'FAIL', 'INTERRUPTED', 'UNKNOWN'])
        self.assertIn('linux build steps: 1, build-tests FAIL', text)

    def test_nothing_skipped_reads_as_passed(self):
        windows = self.write('windows', [('cfb-x-gpu-tests', 'passed', '91 checks, 0 failures\n'),
                                         ('session', 'passed', 'SKIP one\nRegression: PASS (42 checks, 14 skipped)\n'),
                                         ('node', 'passed', '# tests 9\n# fail 0\n# skipped 2\n'),
                                         ('python', 'passed', 'Ran 5 tests in 0.1s\nOK (skipped=1)\n')])
        linux = self.write('linux', [('cfb-x-gpu-tests', 'skipped', 'SKIPPED (no device)\n'),
                                     ('cfb-y-tests', 'blocked', ''), ('cfb-z-tests', 'not run', '')])
        _, _, rows = self.inventory(windows=windows, linux=linux)
        self.assertEqual(rows['cfb-x-gpu-tests'][:2] + rows['cfb-x-gpu-tests'][5:], ['PASS', 'SKIPPED', 'SKIPPED'])
        self.assertEqual(rows['session'][5], 'PASS (cases skipped W/L: 14 / -)')
        self.assertEqual((rows['node'][2], rows['node'][5]), ('9 / -', 'PASS (cases skipped W/L: 2 / -)'))
        self.assertEqual((rows['python'][2], rows['python'][5]), ('5 / -', 'PASS (cases skipped W/L: 1 / -)'))
        self.assertEqual((rows['cfb-y-tests'][5], rows['cfb-z-tests'][5]), ('BLOCKED', 'NOT RUN'))

    def test_a_total_is_told_from_the_cases_it_sums(self):
        total = 'scenario a: ok (3 checks, 0 failures)\nscenario b: ok (4 checks, 0 failures)\nOK (9 checks, 0 failures)\n'
        cases = 'one: 8 checks, 0 failures, 2 sessions\ntwo: 14 checks, 1 failures, 3 sessions\n'
        summary = self.write('windows', [('total', 'passed', total), ('cases', 'passed', cases),
                                         ('quiet', 'passed', 'tests passed\n'), ('short', 'passed', 'OK (0 failures)\n')])
        rows = self.inventory(windows=summary)[2]
        self.assertEqual([rows[name][2:4] for name in ('total', 'cases', 'quiet', 'short')],
                         [['9 / -', '0 / -'], ['22 / -', '1 / -'], ['- / -', '- / -'], ['- / -', '0 / -']])

    def test_both_runners_names_share_a_row_and_no_row_hides_another(self):
        pairs = (('unicorn_msg_dialog', 'Unicorn MsgDialog check'),
                 ('timing_session_regression', 'session fixture regression'),
                 ('timing_baseline_import', 'timing baseline self-test'), ('puzzle_capture', 'session log self-test'),
                 ('parity_report_tests', 'parity report tests'))
        windows = self.write('windows', [(name, 'passed', '') for name, _ in pairs])
        linux = self.write('linux', [(name, 'passed', '') for _, name in pairs])
        rows = self.inventory(windows=windows, linux=linux)[2]
        self.assertEqual(len(rows) - 1, len(pairs))
        self.assertTrue(all(row[:2] == ['PASS', 'PASS'] for key, row in rows.items() if key != 'Suite'))
        for windows_name, linux_name in pairs:
            self.assertIn("'%s'" % linux_name, read('tools', 'build.sh'))
            self.assertIn("'%s'" % windows_name,
                          read('tools', 'test.ps1') + read('tools', '_high_refresh.ps1'))
        twice = self.write('twice', [('linux package', 'passed', ''), ('linux_package', 'failed', '')])
        code, text, rows = self.inventory(windows=twice)
        self.assertEqual((code, len(rows) - 1), (0, 2))
        self.assertIn('2 suites (Passed 1, Failed 1)', text)

    def test_totals_are_checked_against_the_executor(self):
        summary = self.write('windows', [('a', 'passed', ''), ('b', 'failed', '')], totals={'Passed': 2, 'Failed': 0},
                             total=5)
        code, text, _ = self.inventory(windows=summary)
        self.assertEqual(code, 1)
        self.assertIn('DIFFERS from the executor summary', text)
        self.assertIn('windows pending, never recorded: 3 steps', text)
        for runner in ('_validation.ps1', '_validation.sh'):
            for _, label, _ in inventory.TOTALS[:-1]:
                self.assertIn(label + ': ', read('tools', runner))

    def run_folder(self, folder, platform='windows'):
        with contextlib.redirect_stdout(io.StringIO()) as printed:
            code = inventory.main(['--run', folder, '--platform', platform, '--duration', '3725'])
        with open(os.path.join(folder, 'suite_inventory.json'), encoding='utf-8') as file:
            data = json.load(file)
        return code, printed.getvalue().splitlines(), data

    def test_a_run_folder_gets_its_inventory_and_a_short_summary(self):
        summary = self.write('windows', [('cfb-a-tests', 'passed', '12 checks, 0 failures\n'),
                                         ('cfb-b-tests', 'timeout', ''), ('cfb-c-tests', 'blocked', '')],
                             build=[('build-tests', 'failed', '')], total=6)
        folder = os.path.dirname(summary)
        code, lines, data = self.run_folder(folder)
        self.assertEqual(code, 0)
        self.assertEqual(lines[:5], ['SUMMARY', 'Build: FAIL', 'Test suites: 3',
                                     'Passed: 1 | Failed: 0 | Crashed: 0 | Timed out: 1 | Blocked: 1 | Skipped: 0 | '
                                     'Not run: 0', 'Checks: 12 (reported by 1 of 3 suites)'])
        self.assertEqual(lines[5:7], ['Pending (never recorded): 2 steps', 'Duration: 1:02:05'])
        self.assertIn('Inventory: %s (and .json)' % os.path.join(folder, 'suite_inventory.txt'), lines)
        self.assertEqual((data['platform'], data['build'], data['matchesExecutor']), ('windows', 'FAIL', True))
        self.assertEqual(data['totals']['suites'], len(data['suites']))
        self.assertEqual(sum(data['totals'].values()), 2 * len(data['suites']))
        self.assertEqual([suite['name'] for suite in data['buildSteps']], ['build-tests'])
        with open(os.path.join(folder, 'suite_inventory.txt'), encoding='utf-8') as file:
            self.assertTrue(file.read().startswith('SUITE INVENTORY\n'))

    def test_an_interrupted_or_mismatched_run_still_gets_its_inventory(self):
        summary = self.write('windows', [('a', 'interrupted', '')])
        folder = os.path.dirname(summary)
        with open(os.path.join(folder, 'summary.txt'), 'w', encoding='utf-8') as file:
            file.write('Test suites: 1\nPassed: 0 | Failed: 0\n')
        _, lines, data = self.run_folder(folder)
        self.assertEqual((data['totals']['interrupted'], data['matchesExecutor']), (1, True))
        self.assertIn('Interrupted: 1', lines[3])
        with open(os.path.join(folder, 'summary.txt'), 'w', encoding='utf-8') as file:
            file.write('Test suites: 2\nPassed: 2\n')
        code, lines, data = self.run_folder(folder)
        self.assertEqual((code, data['matchesExecutor']), (0, False))
        self.assertIn('WARNING: these counts differ from summary.txt', lines)


if __name__ == '__main__':
    sys.exit(not unittest.main(exit=False, verbosity=2).result.wasSuccessful())
