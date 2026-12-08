#!/usr/bin/env bash
# tools/build.sh --test runs every suite once: the high refresh matrix reuses the native tests' output.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/cfb-runner-tests-XXXXXX")
trap '[[ $work == "${TMPDIR:-/tmp}"/cfb-runner-tests-?* && -d $work && ! -L $work ]] && rm -rf -- "$work"' EXIT
eval "$(sed -n '/^step() /p;/^results=/p;/^failed=0/p;/^record() /p;/^now_ms() /p;/^run_suite() {/,/^}$/p;/^suites=(/,/)$/p;/^hr_native=(/,/)$/p;/^run_native() {/,/^}$/p;/^run_suites() {/,/^}$/p;/^unicorn_python() {/,/^}$/p;/^high_refresh() {/,/^}$/p' "$repo/tools/build.sh")"
root=$repo

mkdir "$work/bin"
for suite in "${suites[@]}"; do
    printf '#!/bin/sh\necho "%s" >>"%s/calls"\necho "MATRIX 30 patches PASS %s"\n[ "%s" != cfb-present-tests ]\n' \
        "$suite" "$work" "$suite" "$suite" >"$work/bin/$suite"
    chmod +x "$work/bin/$suite"
done
bin() { echo "$work/bin/$1"; }
mkdir "$work/matrix"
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

echo "linux test runner: $checks checks, $failures failures"
[[ $failures == 0 ]]
