# The validation run of tools/build.sh, sourced by it: the Linux counterpart of tools\_validation.ps1. One numbered folder
# under build/logs/validation, each step writing its log as it runs, one progress area, and summary.txt and summary.json
# (copied to latest/).

# Results: name|status|seconds|detail|stage|log
results=()
failed=0 incomplete=0
validation_dir='' validation_latest='' stage='Build' planned=0 drawn=0 closed=0 verbose=0 began=0 sent=0
current='' current_pid='' current_log='' blocked_reason=''
stale=() matrix_rates=()
# 0 for a run that only builds: it has no suites to list.
with_inventory=1

now_ms() { local now=${EPOCHREALTIME/[.,]/}; echo $((now / 1000)); }

# validation_start <title> <steps> [log root]. Progress goes to descriptor 3, so a step's output can be redirected.
validation_start() {
    local logs=${3:-$root/build/logs/validation} last=0 entry number
    mkdir -p "$logs/latest"
    for entry in "$logs"/run_*; do
        number=${entry##*/run_}
        [[ $number =~ ^[0-9]+$ ]] && ((10#$number > last)) && last=$((10#$number))
    done
    validation_dir=$(printf '%s/run_%03d' "$logs" $((last + 1)))
    mkdir "$validation_dir" "$validation_dir/suites"
    validation_latest=$logs/latest
    planned=$2 began=$SECONDS drawn=0 closed=0
    results=() failed=0 incomplete=0 stale=() matrix_rates=() blocked_reason=''
    exec 3>&1
    printf '%s, started %s\n' "$1" "$(date '+%F %T %z')" >"$validation_dir/validation.log"
    printf '%s - logs: %s\n' "$1" "$validation_dir" >&3
    write_summary RUNNING || true
}

is_terminal() {
    case ${CFB_PROGRESS:-} in 1) return 0 ;; 0) return 1 ;; esac
    [[ -t 3 ]]
}

stage_log() {
    case $1 in Build) echo "$validation_dir/build.log" ;; HighRefresh) echo "$validation_dir/high-refresh.log" ;;
        *) echo "$validation_dir/tests.log" ;; esac
}

set_stage() {
    [[ $stage == "$1" ]] && return 0
    stage=$1
    is_terminal || ((verbose)) || printf '== %s\n' "$stage" >&3
}

count_status() {
    local entry name status rest total=0 wanted=" $1 "
    for entry in "${results[@]}"; do
        IFS='|' read -r name status rest <<<"$entry"
        [[ $wanted != *" ${status// /_} "* ]] || total=$((total + 1))
    done
    echo "$total"
}

progress_lines() {
    local done_count=${#results[@]} percent fill bar='' rest='' seconds=$((SECONDS - began)) counts blocked
    percent=$((planned > 0 ? 100 * (done_count < planned ? done_count : planned) / planned : 0))
    ((closed || percent < 100)) || percent=99
    fill=$((percent * 30 / 100))
    printf -v bar '%*s' "$fill" ''
    printf -v rest '%*s' $((30 - fill)) ''
    counts="Passed: $(count_status passed) | Failed: $(count_status 'failed crashed timed_out')"
    blocked=$(count_status blocked)
    ((!blocked)) || counts+=" | Blocked: $blocked"
    printf '[%s%s] %d%%\n' "${bar// /=}" "${rest// /-}" "$percent"
    printf 'Stage: %s\nRunning: %s\nCompleted: %d/%d\n%s\nElapsed: %02d:%02d\n' "$stage" "$current" "$done_count" "$planned" \
        "$counts" $((seconds / 60)) $((seconds % 60))
}

draw_progress() {
    ((!verbose)) && is_terminal || return 0
    local line width=${COLUMNS:-120}
    ((!drawn)) || printf '\033[%dA\r' "$drawn" >&3
    drawn=0
    while IFS= read -r line; do
        printf '\033[2K%s\n' "${line:0:width-1}" >&3
        drawn=$((drawn + 1))
    done < <(progress_lines)
}

# Copies the step's new output to the stage and full logs, naming its origin. With "all", an unfinished last line too.
# A log on a Windows drive can fail to read while the step writes it (WSL: "No data available"): the caller retries.
drain_log() {
    local total entry
    [[ -f $current_log ]] || return 0
    if [[ ${1:-} == all ]]; then total=$(awk 'END { print NR }' "$current_log" 2>/dev/null) || return 1
    else total=$(wc -l 2>/dev/null <"$current_log") || return 1; fi
    ((total > sent)) || return 0
    entry=$(set -o pipefail; sed -n "$((sent + 1)),${total}p" "$current_log" 2>/dev/null |
        awk -v p="[$current] " '{ print p $0 }') || return 1
    printf '%s\n' "$entry" >>"$validation_dir/validation.log" || return 1
    printf '%s\n' "$entry" >>"$(stage_log "$stage")" || return 1
    ((!verbose)) || printf '%s\n' "$entry" >&3
    sent=$total
}

drain_rest() {
    local attempt
    for attempt in 1 2 3 4 5; do
        drain_log all && return 0
        sleep 0.2
    done
    printf '[%s] its output could not be copied here; see %s\n' "$current" "$current_log" >>"$validation_dir/validation.log" || true
}

# record <name> <status> <seconds> <detail> [log]
record() {
    local log=${5:-}
    if [[ -n $validation_dir && -z $log ]]; then
        log=$validation_dir/suites/${1//[^A-Za-z0-9._-]/_}.log
        printf '%s: %s\n' "${2^^}" "$4" >>"$log" || true
    fi
    results+=("$1|$2|$3|$4|$stage|$log")
    case $2 in failed|crashed|"timed out"|blocked|interrupted) failed=1 ;; "not run") incomplete=1 ;; esac
    [[ -n $validation_dir ]] || return 0
    printf '[%s] %s after %ss %s\n' "$1" "${2^^}" "$3" "$4" >>"$validation_dir/validation.log" || true
    if ! is_terminal && ((!verbose)); then
        printf '[%d/%d] %-9s %s (%ss)%s\n' "${#results[@]}" "$planned" "${2^^}" "$1" "$3" "${4:+ - $4}" >&3
    fi
    write_summary RUNNING || true
    draw_progress
}

process_tree() {
    local child
    echo "$1"
    for child in $(ps -o pid= --ppid "$1" 2>/dev/null); do process_tree "$child"; done
}

# Stops a step and everything it started. SDL programs take SIGTERM as a quit request, so what stays is killed.
kill_tree() {
    local pids waited
    pids=$(process_tree "$1")
    kill -TERM $pids 2>/dev/null || true
    for waited in {1..20}; do
        kill -0 $pids 2>/dev/null || return 0
        sleep 0.1
    done
    kill -KILL $pids 2>/dev/null || true
}

# Waits for the started step, moving its output to the logs and redrawing; sets step_code.
watch_step() {
    local seconds=$1 start=$SECONDS
    step_code=0
    sent=0
    while kill -0 "$current_pid" 2>/dev/null; do
        drain_log || true
        draw_progress
        if ((SECONDS - start > seconds + 15)); then
            kill_tree "$current_pid"
            step_code=124
            break
        fi
        sleep 0.2
    done
    local code=0
    wait "$current_pid" 2>/dev/null || code=$?
    ((step_code == 124)) || step_code=$code
    drain_rest
    current='' current_pid='' current_log=''
}

finish_step() {
    local name=$1 seconds=$2 begin=$3 log=$4 elapsed
    elapsed=$((($(now_ms) - begin) / 1000))
    if ((step_code == 0)); then record "$name" passed "$elapsed" '' "$log"
    elif ((step_code == 124 || step_code == 137)); then record "$name" 'timed out' "$elapsed" "no result within $seconds s; stopped" "$log"
    elif ((step_code == 77)); then record "$name" 'not run' "$elapsed" 'its inputs are unavailable' "$log"
    elif ((step_code == 78)); then record "$name" skipped "$elapsed" 'this machine has no device for it' "$log"
    elif ((step_code > 128)); then record "$name" crashed "$elapsed" "signal $((step_code - 128))" "$log"
    else record "$name" failed "$elapsed" "exit code $step_code" "$log"
    fi
}

# run_step <name> <seconds> <function or command...>: the preparation and build steps, in a subshell of this script.
run_step() {
    local name=$1 seconds=$2 begin log
    shift 2
    log=$validation_dir/suites/${name//[^A-Za-z0-9._-]/_}.log
    : >"$log"
    current=$name current_log=$log
    begin=$(now_ms)
    ("$@") </dev/null >"$log" 2>&1 &
    current_pid=$!
    watch_step "$seconds"
    finish_step "$name" "$seconds" "$begin" "$log"
}

# run_suite <name> <seconds> <command...>: bounded in time, with a temporary folder of its own. A test of built programs
# is blocked when the preparation or its build failed: an old program is never run.
run_suite() {
    local name=$1 seconds=$2 begin temporary base=${TMPDIR:-/tmp} log
    shift 2
    case $name in
        cfb-*|Unicorn*|'updater test target settings')
            if [[ -n $blocked_reason ]]; then record "$name" blocked 0 "$blocked_reason"; return 0; fi ;;
    esac
    if [[ " ${stale[*]} " == *" $name "* ]]; then record "$name" blocked 0 'its build failed (see build.log)'; return 0; fi
    temporary=$(mktemp -d "$base/cfb-run-XXXXXX") || { record "$name" failed 0 'no temporary folder'; return 0; }
    log=$validation_dir/suites/${name//[^A-Za-z0-9._-]/_}.log
    : >"$log"
    current=$name current_log=$log
    begin=$(now_ms)
    TMPDIR=$temporary TMP=$temporary TEMP=$temporary CFB_TEST_UNBUFFERED=1 timeout --kill-after=10 "$seconds" "$@" \
        </dev/null >"$log" 2>&1 &
    current_pid=$!
    watch_step "$seconds"
    case $temporary in "$base"/cfb-run-??????) [[ -L $temporary ]] || rm -rf -- "$temporary" || true ;; esac
    finish_step "$name" "$seconds" "$begin" "$log"
}

stage_state() {
    local entry name status seconds detail entry_stage log state='NOT RUN'
    for entry in "${results[@]}"; do
        IFS='|' read -r name status seconds detail entry_stage log <<<"$entry"
        [[ $entry_stage == "$1" ]] || continue
        case $status in
            failed|crashed|"timed out"|blocked) echo FAIL; return ;;
            interrupted) echo INTERRUPTED; return ;;
            "not run") state=INCOMPLETE ;;
            passed) [[ $state != 'NOT RUN' ]] || state=PASS ;;
        esac
    done
    if [[ $1 == HighRefresh && " ${matrix_rates[*]} " == *FAIL* ]]; then state=FAIL
    elif [[ $1 == HighRefresh && " ${matrix_rates[*]} " == *INCOMPLETE* && $state == PASS ]]; then state=INCOMPLETE
    fi
    echo "$state"
}

failure_lines() {
    [[ -f $1 ]] || return 0
    grep -aE '^[[:space:]]*FAIL(ED)?([^A-Za-z]|$)|^MATRIX [0-9]+ \S+ FAIL|^not ok|^[[:space:]]*[A-Za-z.]*(Error|Exception):|error:|^ERROR:' "$1" |
        awk '!($0 in count) { order[++n] = $0 } { count[$0]++ }
             END { for (i = 1; i <= n && i <= 100; i++) print "    " order[i] (count[order[i]] > 1 ? "  (x" count[order[i]] ")" : "") }' || true
}

suite_source() {
    local base=${1#cfb-} candidate
    base=${base//-/_}
    for candidate in "tests/$1" "tests/$base.cpp" "tests/$base.c" "tests/$base.py"; do
        if [[ -f $root/$candidate ]]; then echo "$candidate"; return; fi
    done
}

report() {
    local entry name status seconds detail entry_stage log suites=0 bad=() skipped=() elapsed=$((SECONDS - began)) lines source
    printf 'VALIDATION %s\n\n' "$1"
    for name in Build 'Standard tests' HighRefresh; do
        [[ $(stage_state "$name") == 'NOT RUN' ]] || printf '%s: %s\n' "$name" "$(stage_state "$name")"
    done
    local passed=0 failures=0 crashed=0 timeouts=0 blocked=0 not_run=0 interrupted=0 optional=0
    for entry in "${results[@]}"; do
        IFS='|' read -r name status seconds detail entry_stage log <<<"$entry"
        case $status in failed|crashed|"timed out"|interrupted) bad+=("$entry") ;; blocked|"not run"|skipped) skipped+=("$entry") ;; esac
        [[ $entry_stage != Build ]] || continue
        suites=$((suites + 1))
        case $status in
            passed) passed=$((passed + 1)) ;; failed) failures=$((failures + 1)) ;; crashed) crashed=$((crashed + 1)) ;;
            "timed out") timeouts=$((timeouts + 1)) ;; blocked) blocked=$((blocked + 1)) ;; "not run") not_run=$((not_run + 1)) ;;
            interrupted) interrupted=$((interrupted + 1)) ;; skipped) optional=$((optional + 1)) ;;
        esac
    done
    printf '\nTest suites: %d\nPassed: %d | Failed: %d | Crashed: %d | Timed out: %d | Blocked: %d | Not run: %d' \
        "$suites" "$passed" "$failures" "$crashed" "$timeouts" "$blocked" "$not_run"
    ((!optional)) || printf ' | Skipped: %d' "$optional"
    ((!interrupted)) || printf ' | Interrupted: %d' "$interrupted"
    printf '\n'
    ((planned <= ${#results[@]})) || printf 'Pending (never started): %d of %d steps\n' $((planned - ${#results[@]})) "$planned"
    printf 'Duration: %02d:%02d\n' $((elapsed / 60)) $((elapsed % 60))
    if ((${#matrix_rates[@]})); then
        lines=$(printf '%s | ' "${matrix_rates[@]}")
        printf 'HighRefresh matrix: %s\n' "${lines% | }"
    fi
    if [[ -f $validation_dir/parity.txt ]]; then
        printf '\n'
        cat "$validation_dir/parity.txt"
    fi
    if ((${#bad[@]})); then
        printf '\nFAILED TESTS\n'
        for entry in "${bad[@]}"; do
            IFS='|' read -r name status seconds detail entry_stage log <<<"$entry"
            printf '\n%s  (%s, %s)\n' "$name" "${status^^}" "$entry_stage"
            source=$(suite_source "$name")
            [[ -z $source ]] || printf '  Source: %s\n' "$source"
            printf '  Result: %s\n  Duration: %ss\n' "$detail" "$seconds"
            lines=$(failure_lines "$log")
            if [[ -n $lines ]]; then printf '  Failure lines:\n%s\n' "$lines"
            elif [[ -s $log ]]; then printf '  Last output:\n'; tail -n 8 "$log" | awk '{ print "    " $0 }'
            fi
            printf '  Log: %s\n' "$log"
        done
    fi
    if ((${#skipped[@]})); then
        printf '\nNOT EXECUTED\n'
        for entry in "${skipped[@]}"; do
            IFS='|' read -r name status seconds detail entry_stage log <<<"$entry"
            printf '  [%s] %s: %s\n' "$status" "$name" "$detail"
            [[ -z $log ]] || printf '      Log: %s\n' "$log"
        done
    fi
    printf '\nSummary: %s\nFull log: %s\n' "$validation_dir/summary.txt" "$validation_dir/validation.log"
}

json_text() {
    local text=${1//\\/\\\\}
    text=${text//\"/\\\"}
    text=${text//$'\t'/\\t}
    printf '"%s"' "$text"
}

write_summary() {
    local entry name status seconds detail entry_stage log separator=''
    report "$1" >"$validation_dir/summary.txt" || return 1
    {
        printf '{"result":%s,"total":%d,"completed":%d,"steps":[' "$(json_text "$1")" "$planned" "${#results[@]}"
        for entry in "${results[@]}"; do
            IFS='|' read -r name status seconds detail entry_stage log <<<"$entry"
            printf '%s{"name":%s,"stage":%s,"status":%s,"seconds":%d,"detail":%s,"log":%s}' "$separator" "$(json_text "$name")" \
                "$(json_text "$entry_stage")" "$(json_text "$status")" "$seconds" "$(json_text "$detail")" "$(json_text "$log")"
            separator=,
        done
        printf ']}\n'
    } >"$validation_dir/summary.json" || return 1
    cp -f -- "$validation_dir/summary.txt" "$validation_dir/validation.log" "$validation_latest/" || return 1
}

# The short summary of suite_inventory.py, which also writes the run's inventory files; fails when it could not.
validation_inventory() {
    local output
    if ! command -v python3 >/dev/null; then
        printf 'WARNING: the suite inventory was not generated: python3 was not found\n' >&3
        return 1
    fi
    if ! output=$(timeout --kill-after=5 60 python3 -I -B "${BASH_SOURCE[0]%/*}/suite_inventory.py" --run "$validation_dir" \
        --platform linux --duration $((SECONDS - began)) 2>&1); then
        printf 'WARNING: the suite inventory was not generated: %s\n' "$(tail -n 1 <<<"$output")" >&3
        return 1
    fi
    printf '%s\n' "$output"
}

# Writes the final report and returns 0 passed, 1 failed or interrupted, 2 incomplete.
validation_finish() {
    local state code
    closed=1
    if [[ ${1:-} == interrupted ]]; then state=INTERRUPTED code=1
    elif ((failed)) || [[ $(stage_state HighRefresh) == FAIL ]]; then state=FAILED code=1
    elif ((incomplete)) || ((planned > ${#results[@]})) || [[ $(stage_state HighRefresh) == INCOMPLETE ]]; then state=INCOMPLETE code=2
    else state=PASSED code=0
    fi
    draw_progress
    local attempt written=0
    for attempt in 1 2 3 4 5; do
        write_summary "$state" && { written=1; break; }
        sleep 0.2
    done
    printf '\n' >&3
    local inventory=''
    ((!written || !with_inventory)) || inventory=$(validation_inventory) || inventory=''
    if [[ -n $inventory ]]; then
        # The inventory summary below repeats the counts, duration and paths of these lines.
        grep -avE '^(Test suites: |Passed: |Pending \(never|Duration: |Summary: |Full log: )' "$validation_dir/summary.txt" >&3 || true
        printf '\n%s\n' "$inventory" >&3
    else
        cat "$validation_dir/summary.txt" >&3 || true
    fi
    if ((!written)); then
        printf 'ERROR: the summary could not be written; check %s\n' "$validation_dir" >&3
        ((code != 0)) || code=1
    fi
    return "$code"
}

# The EXIT trap: a run that did not finish (Ctrl+C, a failed helper) stops its own step and keeps a partial report.
validation_abort() {
    [[ -n $validation_dir ]] && ((!closed)) || return 0
    if [[ -n $current_pid ]]; then
        local name=$current log=$current_log
        kill_tree "$current_pid"
        wait "$current_pid" 2>/dev/null || true
        drain_rest
        current='' current_pid=''
        record "$name" interrupted 0 'the run was stopped before it ended' "$log"
    fi
    validation_finish interrupted || true
}
