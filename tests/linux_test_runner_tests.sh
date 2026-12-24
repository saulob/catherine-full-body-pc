#!/usr/bin/env bash
# tools/build.sh --test runs every suite once: the high refresh matrix reuses the native tests' output.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/cfb-runner-tests-XXXXXX")
trap '[[ $work == "${TMPDIR:-/tmp}"/cfb-runner-tests-?* && -d $work && ! -L $work ]] && rm -rf -- "$work"' EXIT
source "$repo/tools/_validation.sh"
eval "$(sed -n '/^step() /p;/^suites=(/,/)$/p;/^hr_native=(/,/)$/p;/^hr_telemetry=/p;/^recorded_status() {/,/^}$/p;/^run_native() {/,/^}$/p;/^run_suites() {/,/^}$/p;/^build_targets() {/,/^}$/p;/^build_step() {/,/^}$/p;/^unicorn_python() {/,/^}$/p;/^unicorn_missing() {/,/^}$/p;/^high_refresh() {/,/^}$/p' "$repo/tools/build.sh")"
root=$repo

mkdir "$work/bin"
for suite in "${suites[@]}"; do
    printf '#!/bin/sh\necho "%s" >>"%s/calls"\necho "MATRIX 30 patches PASS %s"\n[ "%s" != cfb-present-tests ]\n' \
        "$suite" "$work" "$suite" "$suite" >"$work/bin/$suite"
    chmod +x "$work/bin/$suite"
done
bin() { echo "$work/bin/$1"; }
mkdir "$work/matrix"
root=$work validation_start 'Runner tests' "${#suites[@]}" "$work/logs" >/dev/null
run_suites "$work/matrix" >/dev/null
eboot=$work/missing-eboot.bin unicorn_version=2.1.4 unicorn_dir=$work/no-unicorn
high_refresh "$work/matrix" >"$work/matrix.txt"

checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$2"; then failures=$((failures + 1)); echo "FAIL: $1"; fi
}
check 'every suite runs exactly once' '[[ $(sort "$work/calls" | uniq -d) == "" && $(wc -l <"$work/calls") -eq ${#suites[@]} ]]'
for test in "${hr_native[@]}"; do
    check "$test is recorded once" '[[ $(printf "%s\n" "${results[@]}" | grep -c "^$test|") -eq 1 ]]'
done
check 'the matrix reads the reused output' 'grep -qE "^30 +\| PASS " "$work/matrix.txt"'
for test in "${hr_native[@]}"; do
    check "$test keeps its MATRIX output" 'grep -qx "MATRIX 30 patches PASS $test" "$work/matrix/$test.log"'
done
check 'a failing native test still fails the run' '((failed == 1)) && printf "%s\n" "${results[@]}" | grep -q "^cfb-present-tests|failed|"'
check 'a Unicorn run without its inputs names each and leaves the run incomplete' '((incomplete == 1)) && printf "%s\n" "${results[@]}" | grep -q "^Unicorn differential run|not run|.*Unicorn 2.1.4 is unavailable.*USA 1.00 eboot.bin is not in game/prepared"'
check 'other suites keep no matrix log' '[[ ! -e $work/matrix/cfb-tests.log ]]'
check 'a failed suite without its own rows is shared by every rate' 'grep -q "^FAIL\* shared by every FPS, not specific to one: cfb-present-tests failed" "$work/matrix.txt" && grep -qE "^240 .*\| FAIL\* +$" "$work/matrix.txt"'
check 'a suite outside the telemetry leaves its column alone' '! grep -qE "^[0-9]+ .*\| FAIL\* +\|" "$work/matrix.txt"'

# A failed telemetry suite never leaves a rate shown as passing.
mkdir "$work/shared"
for fps in 30 60 90 120 144 165 240; do
    for category in patches cadence block script input menu dialog puzzle telemetry pacing; do
        echo "MATRIX $fps $category PASS native x"
    done
done >"$work/shared/cfb-game-timing-tests.log"
echo 'FAIL line 1987: probe' >"$work/shared/cfb-gameplay-probe-tests.log"
results=() failed=0 incomplete=0 matrix_rates=()
record cfb-gameplay-probe-tests failed 1 'exit code 1'
high_refresh "$work/shared" >"$work/shared.txt"
check 'the telemetry column and every result are marked' '[[ $(grep -cE "^[0-9]+ +(\| PASS +){8}\| FAIL\* +\| PASS +\| FAIL\* +$" "$work/shared.txt") -eq 7 ]]'
check 'the telemetry suite and its cause are named' 'grep -q "not specific to one: cfb-gameplay-probe-tests failed; first failure: FAIL line 1987" "$work/shared.txt"'


# The run itself, with simulated steps: logs, report, blocked and interrupted steps, exit codes.
run() {
    CFB_PROGRESS=${progress:-0} timeout 60 bash -c 'set -euo pipefail; root=$1; source "$2/tools/_validation.sh"; eval "$3"' _ \
        "$work/tree" "$repo" "$1" >"$work/out.txt" 2>&1
}
mkdir -p "$work/tree"
# The run's inventory counts what its summary.json recorded, and the terminal shows only the short block.
listed() {
    local folder
    folder=$(printf '%s\n' "$1"/run_* | tail -n 1)
    [[ -s $folder/suite_inventory.txt ]] && grep -qx SUMMARY "$work/out.txt" && ! grep -q '^SUITE INVENTORY' "$work/out.txt" &&
        ! grep -q '^Full log: ' "$work/out.txt" && grep -q '^Full log: ' "$folder/summary.txt" &&
        grep -q "^Inventory: .*${folder##*/}/suite_inventory.txt" "$work/out.txt" && python3 -I -c '
import json, sys
run, inventory = (json.load(open(sys.argv[1] + name, encoding="utf-8")) for name in ("/summary.json", "/suite_inventory.json"))
suites = [step for step in run["steps"] if step["stage"] != "Build"]
assert inventory["matchesExecutor"] and inventory["result"] == run["result"] and inventory["platform"] == "linux"
assert inventory["totals"]["suites"] == len(suites) == sum(v for k, v in inventory["totals"].items() if k != "suites")
assert [suite["name"] for suite in inventory["suites"]] == [step["name"] for step in suites]
' "$folder"
}
status=0
run 'validation_start T 6 "$root/logs"; trap validation_abort EXIT
    set_stage "Standard tests"
    run_suite cfb-good 30 bash -c "for i in {1..3000}; do echo MATRIX PASS \$i; done"
    run_suite cfb-bad 30 bash -c "echo FAIL line 7: x; echo FAIL line 7: x; echo área de trabalho ção; echo from stderr >&2; exit 1"
    run_suite cfb-crash 30 bash -c "kill -SEGV \$\$"
    run_suite cfb-hang 2 bash -c "echo started; sleep 30"
    stale=(cfb-stale); run_suite cfb-stale 30 true
    run_suite cfb-after 30 true
    code=0; validation_finish || code=$?; exit $code' || status=$?
summary=$work/tree/logs/latest/summary.txt
check 'a failing run exits 1' '((status == 1))'
check 'every outcome is counted and later suites run' 'grep -q "Passed: 2 | Failed: 1 | Crashed: 1 | Timed out: 1 | Blocked: 1" "$summary"'
check 'repeated assertions are grouped with their log' 'grep -q "FAIL line 7: x  (x2)" "$summary" && grep -q "Log: .*suites/cfb-bad.log" "$summary"'
check 'stdout, stderr and UTF-8 are kept' 'grep -q "área de trabalho ção" "$work/tree/logs/latest/validation.log" && grep -q "^\[cfb-bad\] from stderr" "$work/tree/logs/latest/validation.log"'
check 'a timeout keeps the output before it' 'grep -qx started "$work/tree/logs/run_001/suites/cfb-hang.log"'
check 'the default output is short and has no suite output' '! grep -q "MATRIX PASS" "$work/out.txt" && (($(wc -l <"$work/out.txt") < 60))'
check 'the large output is complete in the logs' 'grep -qx "\[cfb-good\] MATRIX PASS 3000" "$work/tree/logs/run_001/tests.log"'
check 'a failing run lists every outcome and keeps its diagnostics' 'listed "$work/tree/logs" && grep -qx "Test suites: 6" "$work/out.txt" && grep -qx "Passed: 2 | Failed: 1 | Crashed: 1 | Timed out: 1 | Blocked: 1 | Skipped: 0 | Not run: 0" "$work/out.txt" && grep -q "FAIL line 7: x  (x2)" "$work/out.txt"'

status=0
run 'validation_start T 2 "$root/logs"; trap validation_abort EXIT
    set_stage "Standard tests"
    run_suite cfb-one 30 true; run_suite cfb-no-device 30 bash -c "exit 78"
    code=0; validation_finish || code=$?; exit $code' || status=$?
check 'a suite without its device is skipped, never passed' '((status == 0)) && grep -q "Passed: 1 | .*Skipped: 1" "$summary" && grep -q "\[skipped\] cfb-no-device" "$summary"'
check 'a skipped suite is listed apart' 'listed "$work/tree/logs" && grep -q "^Passed: 1 | .*Skipped: 1 | Not run: 0" "$work/out.txt"'

status=0
progress=1 run 'validation_start T 2 "$root/logs"; trap validation_abort EXIT
    set_stage "Standard tests"
    run_suite cfb-one 30 true; progress_lines; run_suite cfb-two 30 true
    code=0; validation_finish || code=$?; exit $code' || status=$?
check 'a passing run exits 0 and keeps earlier runs' '((status == 0)) && [[ -f $work/tree/logs/run_001/summary.txt ]] && grep -q "VALIDATION PASSED" "$summary"'
check 'a passing run lists its suites' 'listed "$work/tree/logs" && grep -qx "Test suites: 2" "$work/out.txt" && grep -q "^Passed: 2 | Failed: 0 " "$work/out.txt"'
check 'a terminal redraws one area with a real percentage' 'grep -q "\[===============---------------\] 50%" "$work/out.txt" && grep -q "100%" "$work/out.txt" && grep -q $'"'"'\033\[6A'"'"' "$work/out.txt"'

status=0
run 'validation_start T 3 "$root/logs"; trap validation_abort EXIT; trap "exit 130" INT TERM
    set_stage "Standard tests"
    run_suite cfb-done 30 true
    (sleep 2; kill -TERM $$) &
    run_suite cfb-running 30 bash -c "echo written while running; sleep 20"
    echo not reached' || status=$?
check 'an interrupted run is never a pass' '((status != 0)) && grep -q "VALIDATION INTERRUPTED" "$summary" && grep -q "cfb-running  (INTERRUPTED" "$summary"'
check 'it keeps the log and names what is pending' 'grep -q "written while running" "$work/tree/logs/run_004/suites/cfb-running.log" && grep -q "Pending (never started): 1 of 3" "$summary"'
check 'an interrupted run lists what was recorded and what never was' 'listed "$work/tree/logs" && grep -q "Interrupted: 1" "$work/out.txt" && grep -qx "Pending (never recorded): 1 steps" "$work/out.txt"'

# A failed build: a dry run lists only the globbed directory check and the CMake re-run, so only a real run of each
# target confirms it. The old program of the failed target is never started; the independent suite runs.
mkdir -p "$work/fakebin" "$work/tree/bd" "$work/tree/bin"
cat >"$work/fakebin/ninja" <<'FAKE'
#!/bin/sh
case " $* " in *" -n "*) echo "[0/2] Re-checking globbed directories..."; echo "[1/2] Re-running CMake..."; exit 0 ;; esac
echo "$*" >>"$FAKE_NINJA_LOG"
case " $* " in *" cfb-bad-tests"*) echo "tests/bad.c:3:1: error: simulated compile failure" >&2; exit 1 ;; esac
exit 0
FAKE
chmod +x "$work/fakebin/ninja"
for suite in cfb-good-tests cfb-bad-tests; do
    printf '#!/bin/sh\necho started >>"%s/started-%s"\n' "$work" "$suite" >"$work/tree/bin/$suite"
    chmod +x "$work/tree/bin/$suite"
done
export buildfns=$(sed -n '/^build_targets() {/,/^}$/p;/^build_step() {/,/^}$/p' "$repo/tools/build.sh")
status=0
PATH="$work/fakebin:$PATH" FAKE_NINJA_LOG=$work/ninja.log progress=0 run 'step() { :; }; eval "$buildfns"
    build_dir=$root/bd jobs=2 blocked_reason="" stale=()
    bin() { echo "$root/bin/$1"; }
    validation_start T 4 "$root/logs"; trap validation_abort EXIT
    build_step build-tests cfb-good-tests cfb-bad-tests
    set_stage "Standard tests"
    run_suite cfb-good-tests 30 "$(bin cfb-good-tests)"
    run_suite cfb-bad-tests 30 "$(bin cfb-bad-tests)"
    code=0; validation_finish || code=$?; exit $code' || status=$?
summary=$work/tree/logs/latest/summary.txt
check 'a failed target build ends FAILED with a nonzero exit code' '((status == 1)) && grep -q "VALIDATION FAILED" "$summary" && grep -q "Build: FAIL" "$summary"'
check 'the old program of the failed target is blocked and never started' 'grep -q "\[blocked\] cfb-bad-tests" "$summary" && [[ ! -e $work/started-cfb-bad-tests ]]'
check 'the independent suite runs and passes' 'grep -q "Passed: 1 |" "$summary" && grep -qx started "$work/started-cfb-good-tests"'
check 'the compile error, its file and line, and the log paths are kept' 'grep -q "tests/bad.c:3:1: error: simulated compile failure" "$summary" && grep -q "Log: .*suites/build-tests.log" "$summary" && grep -q "Log: .*suites/cfb-bad-tests.log" "$summary"'
check 'each target is confirmed by a real run' 'grep -q -- "-j 2 cfb-good-tests$" "$work/ninja.log" && grep -q -- "-j 2 cfb-bad-tests$" "$work/ninja.log"'
check 'a failed build is listed with its blocked suite' 'listed "$work/tree/logs" && grep -qx "Build: FAIL" "$work/out.txt" && grep -q "Blocked: 1 " "$work/out.txt" && grep -q "simulated compile failure" "$work/out.txt"'

# An inventory that cannot be generated never changes the result or hides the report.
mkdir -p "$work/nopython"
printf '#!/bin/sh\necho "boom" >&2\nexit 1\n' >"$work/nopython/python3"
chmod +x "$work/nopython/python3"
for case in '0 true' '1 false'; do
    status=0
    PATH="$work/nopython:$PATH" run "validation_start T 1 \"\$root/broken\"; trap validation_abort EXIT
        set_stage \"Standard tests\"
        run_suite cfb-one 30 ${case#* }
        code=0; validation_finish || code=\$?; exit \$code" || status=$?
    check "a failed inventory keeps exit code ${case% *} and the full report" '((status == ${case% *})) && grep -qx "WARNING: the suite inventory was not generated: boom" "$work/out.txt" && grep -q "^Test suites: 1" "$work/out.txt" && grep -q "^Full log: " "$work/out.txt" && ! grep -qx SUMMARY "$work/out.txt"'
done

eval "inventory_modes() { local mode=\$1 deps_only=\$2 with_inventory=1; $(grep -m 1 'with_inventory=0$' "$repo/tools/build.sh")
    echo \$with_inventory; }"
check 'only a run with suites has an inventory' '[[ $(inventory_modes build 0)$(inventory_modes test 1)$(inventory_modes test 0)$(inventory_modes validate-all 0)$(inventory_modes high-refresh 0) == 00111 ]]'
status=0
run 'validation_start T 1 "$root/buildonly"; trap validation_abort EXIT; with_inventory=0
    run_step configure 30 true
    code=0; validation_finish || code=$?; exit $code' || status=$?
check 'a run that only builds has no inventory' '((status == 0)) && ! grep -qx SUMMARY "$work/out.txt" && grep -q "^Full log: " "$work/out.txt" && [[ ! -e $work/tree/buildonly/run_001/suite_inventory.txt ]]'

# A log that cannot be read while its step writes it (WSL drives) never ends the run or loses the output.
mkdir -p "$work/nowc" "$work/nocp"
printf '#!/bin/sh\necho "wc: standard input: No data available" >&2\nexit 1\n' >"$work/nowc/wc"
printf '#!/bin/sh\nexit 1\n' >"$work/nocp/cp"
chmod +x "$work/nowc/wc" "$work/nocp/cp"
status=0
PATH="$work/nowc:$PATH" run 'validation_start T 2 "$root/unreadable"; trap validation_abort EXIT
    run_suite cfb-slow 30 bash -c "echo first; sleep 1; printf \"last without newline\""
    run_suite cfb-next 30 true
    code=0; validation_finish || code=$?; exit $code' || status=$?
full=$work/tree/unreadable/latest/validation.log
check 'a failed log read is retried and the run passes' '((status == 0)) && grep -q "VALIDATION PASSED" "$work/tree/unreadable/latest/summary.txt"'
check 'its output is still complete' 'grep -qx "\[cfb-slow\] first" "$full" && grep -qx "\[cfb-slow\] last without newline" "$full"'

status=0
PATH="$work/nocp:$PATH" run 'validation_start T 2 "$root/nocopy"; trap validation_abort EXIT
    set_stage "Standard tests"
    run_suite cfb-one 30 true; run_suite cfb-two 30 true
    code=0; validation_finish || code=$?; exit $code' || status=$?
check 'an unwritable summary is reported, never a pass' '((status == 1)) && grep -q "ERROR: the summary could not be written" "$work/out.txt"'
check 'the steps still run' 'grep -q "Passed: 2 |" "$work/tree/nocopy/run_001/summary.txt"'

# Interrupting a step also ends what ignores SIGTERM, as SDL programs do.
status=0
run 'validation_start T 1 "$root/stubborn"; trap validation_abort EXIT; trap "exit 130" INT TERM
    set_stage "Standard tests"
    (sleep 2; kill -TERM $$) &
    run_suite cfb-stubborn 30 bash -c "trap \"\" TERM; sleep 20 & echo \$\$ \$! >\"$root/stubborn.pids\"; wait"
    echo not reached' || status=$?
check 'the stopped step leaves no process behind' 'read -r first second <"$work/tree/stubborn.pids" && ! kill -0 "$first" 2>/dev/null && ! kill -0 "$second" 2>/dev/null'
check 'the interrupted step is counted' 'grep -q "Interrupted: 1" "$work/tree/stubborn/latest/summary.txt"'

# Node.js: a new enough one on PATH is used; otherwise the pinned copy is prepared and verified, without the network.
eval "$(sed -n '/^step() /p;/^fetch_pinned() {/,/^}$/p;/^node_ok() {/,/^}$/p;/^node_tool() {/,/^}$/p;/^sync_node() {/,/^}$/p' "$repo/tools/build.sh")"
die() { echo "ERROR: $*" >&2; exit 1; }
node_version=22.23.5 node_dir=$work/node
archive=node-v$node_version-linux-x64
mkdir -p "$work/release/$archive/bin" "$work/oldnode" "$work/newnode" "$work/fetch"
printf '#!/bin/sh\necho v22.23.5\n' >"$work/release/$archive/bin/node"
printf '#!/bin/sh\necho v18.19.0\n' >"$work/oldnode/node"
printf '#!/bin/sh\necho v26.1.0\n' >"$work/newnode/node"
printf '#!/bin/sh\nwhile [ $# -gt 1 ]; do [ "$1" = -o ] && { cp "%s" "$2"; exit 0; }; shift; done\nexit 1\n' "$work/release.tar.xz" >"$work/fetch/curl"
chmod +x "$work/release/$archive/bin/node" "$work/oldnode/node" "$work/newnode/node" "$work/fetch/curl"
tar -cJf "$work/release.tar.xz" -C "$work/release" "$archive"
check 'a new enough Node.js on PATH is used' '[[ $(PATH="$work/newnode:$PATH" node_tool) == "$work/newnode/node" ]]'
check 'an old one is not' '! PATH="$work/oldnode:$PATH" node_tool >/dev/null'
node_sha256=$(printf 'other' | sha256sum | cut -d' ' -f1)
check 'an archive that does not match its pin is refused' '! (UB_DL_CACHE= PATH="$work/fetch:$work/oldnode:$PATH" sync_node) >/dev/null 2>&1 && [[ ! -e $node_dir/bin/node ]]'
node_sha256=$(sha256sum "$work/release.tar.xz" | cut -d' ' -f1)
check 'the pinned Node.js is prepared' '(UB_DL_CACHE= PATH="$work/fetch:$work/oldnode:$PATH" sync_node) >/dev/null 2>&1 && [[ $(PATH="$work/oldnode:$PATH" node_tool) == "$node_dir/bin/node" ]]'

# Unicorn: the pinned wheel alone in an environment of its own, reused without the network.
eval "$(sed -n '/^unicorn_python() {/,/^}$/p;/^venv_python() {/,/^}$/p;/^sync_unicorn() {/,/^}$/p' "$repo/tools/build.sh")"
unicorn_dir=$work/unicorn/$unicorn_version unicorn_url=https://example.invalid/unicorn.whl
mkdir -p "$work/wheel/unicorn"
echo "__version__ = '$unicorn_version'" >"$work/wheel/unicorn/__init__.py"
(cd "$work/wheel" && python3 -I -m zipfile -c "$work/release.tar.xz" unicorn/)
unicorn_sha256=$(printf 'other' | sha256sum | cut -d' ' -f1)
check 'a wheel that does not match its pin is refused' '! (UB_DL_CACHE= PATH="$work/fetch:$PATH" sync_unicorn) >/dev/null 2>&1 && [[ -z $(unicorn_python) && ! -e $unicorn_dir ]]'
rm -f -- "$unicorn_dir.whl"
unicorn_sha256=$(sha256sum "$work/release.tar.xz" | cut -d' ' -f1)
check 'the pinned Unicorn is prepared in its own environment' '(UB_DL_CACHE= PATH="$work/fetch:$PATH" sync_unicorn) >"$work/unicorn.txt" 2>&1 && [[ $(unicorn_python) == "$unicorn_dir/bin/python" ]]'
printf '#!/bin/sh\nexit 1\n' >"$work/fetch/curl"
check 'it is reused without the network' '(UB_DL_CACHE= PATH="$work/fetch:$PATH" sync_unicorn) >/dev/null 2>&1'
check 'another version is not accepted' '[[ -z $(unicorn_version=2.1.3; unicorn_python) ]]'
check 'every mode with a Unicorn check prepares it' '[[ $(sed -n "/^        \(high-refresh\|rapunzel\|cutscenes\|save-data\|parity\|unicorn\|test|validate-all\))$/,/^            ;;/p" "$repo/tools/build.sh" | grep -c "run_step Unicorn 900 sync_unicorn") -eq 7 ]]'
check 'every mode that promises the Rapunzel font check runs it' '[[ $(grep -c "^ *unicorn_rapunzel_font \"" "$repo/tools/build.sh") -eq 4 && -f $repo/tests/unicorn_rapunzel_font.py ]]'
check 'every mode that promises the cutscene borders check runs it' '[[ $(grep -c "^ *unicorn_cutscene_borders \"" "$repo/tools/build.sh") -eq 4 && -f $repo/tests/unicorn_cutscene_borders.py ]]'
check 'every mode that promises the save progress check runs it' '[[ $(grep -c "^ *unicorn_save_progress \"" "$repo/tools/build.sh") -eq 4 && -f $repo/tests/unicorn_save_progress.py ]]'
check 'the parity and full modes end with the parity matrix' '[[ $(grep -c "^ *parity_steps$" "$repo/tools/build.sh") -eq 2 && -f $repo/tools/parity_report.py && -f $repo/tests/parity_features.tsv ]]'

echo "linux test runner: $checks checks, $failures failures"
[[ $failures == 0 ]]
