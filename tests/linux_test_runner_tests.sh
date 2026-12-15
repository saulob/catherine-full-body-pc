#!/usr/bin/env bash
# tools/build.sh --test runs every suite once: the high refresh matrix reuses the native tests' output.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/cfb-runner-tests-XXXXXX")
trap '[[ $work == "${TMPDIR:-/tmp}"/cfb-runner-tests-?* && -d $work && ! -L $work ]] && rm -rf -- "$work"' EXIT
source "$repo/tools/_validation.sh"
eval "$(sed -n '/^step() /p;/^suites=(/,/)$/p;/^hr_native=(/,/)$/p;/^hr_telemetry=/p;/^recorded_status() {/,/^}$/p;/^run_native() {/,/^}$/p;/^run_suites() {/,/^}$/p;/^build_targets() {/,/^}$/p;/^build_step() {/,/^}$/p;/^unicorn_python() {/,/^}$/p;/^high_refresh() {/,/^}$/p' "$repo/tools/build.sh")"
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
eboot=$work/missing-eboot.bin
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

status=0
progress=1 run 'validation_start T 2 "$root/logs"; trap validation_abort EXIT
    run_suite cfb-one 30 true; progress_lines; run_suite cfb-two 30 true
    code=0; validation_finish || code=$?; exit $code' || status=$?
check 'a passing run exits 0 and keeps earlier runs' '((status == 0)) && [[ -f $work/tree/logs/run_001/summary.txt ]] && grep -q "VALIDATION PASSED" "$summary"'
check 'a terminal redraws one area with a real percentage' 'grep -q "\[===============---------------\] 50%" "$work/out.txt" && grep -q "100%" "$work/out.txt" && grep -q $'"'"'\033\[6A'"'"' "$work/out.txt"'

status=0
run 'validation_start T 3 "$root/logs"; trap validation_abort EXIT; trap "exit 130" INT TERM
    run_suite cfb-done 30 true
    (sleep 2; kill -TERM $$) &
    run_suite cfb-running 30 bash -c "echo written while running; sleep 20"
    echo not reached' || status=$?
check 'an interrupted run is never a pass' '((status != 0)) && grep -q "VALIDATION INTERRUPTED" "$summary" && grep -q "cfb-running  (INTERRUPTED" "$summary"'
check 'it keeps the log and names what is pending' 'grep -q "written while running" "$work/tree/logs/run_003/suites/cfb-running.log" && grep -q "Pending (never started): 1 of 3" "$summary"'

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

echo "linux test runner: $checks checks, $failures failures"
[[ $failures == 0 ]]
