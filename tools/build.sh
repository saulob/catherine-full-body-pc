#!/usr/bin/env bash
# Builds catherine_full_body on Linux x86_64 incrementally (Clang, CMake + Ninja, the LGPL FFmpeg of gpu/ffmpeg.txt) and
# runs its headless tests: the Linux counterpart of tools\build.ps1 and tools\test.ps1. Starts no game and opens no window.
#
#   tools/build.sh                    build build/cmake/linux/bin/catherine_full_body (RelWithDebInfo)
#   tools/build.sh --release          build build/cmake/linux-release (Release, the AppImage's configuration)
#   tools/build.sh --clean            delete the build folder of the chosen configuration first
#   tools/build.sh --deps             only prepare the pinned sources and the LGPL FFmpeg
#   tools/build.sh --test             build the test targets and run the headless suites (tools\test.ps1's Linux list)
#   tools/build.sh --gameplay-probe   build and run the gameplay probe tests only
#   tools/build.sh --updater          build and run the self-update tests (the AppImage swap included)
#   tools/build.sh --updater-ui       manual: the self-update of a copy of the dist/ AppImage; opens the launcher
#   tools/build.sh --bug-report       build and run the Bug Report tests against the report Worker on loopback (Node.js)
#   tools/build.sh --localization     build and run the localization tests only
#   tools/build.sh --gpu              the driver call probe, pipeline cache and other headless graphics tests
#   tools/build.sh --packaging        the packaging safety and test isolation checks
#   tools/build.sh --controllers      the controller tests: Nintendo Controls, Keyboard Player, Controller Assignment
#   tools/build.sh --no-clothes       the No Clothes tests with the settings, keys and localization suites
#   tools/build.sh --timing-validation build and run the timing, gameplay probe, frame pacing and presentation tests
#   tools/build.sh --high-refresh     the 30-240 FPS matrix: native timing tests, Unicorn differential run, fixtures
#   tools/build.sh --unicorn          the Unicorn gameplay probe and MsgDialog checks (Python with the unicorn module)
#   tools/build.sh --validate-all     build the program, then every suite and the matrix, with one log and report
#   tools/build.sh --jobs N           at most N build jobs (1-4, default 4)
#   tools/build.sh --verbose          also print every log line; by default only the progress area and the report
#
# Every run writes build/logs/validation/run_NNN (validation.log, summary.txt, summary.json and one log per step in
# suites/); latest/ holds the newest. A failed step never stops the independent ones.
# Exit codes: 0 everything ran and passed, 1 a failure or interruption, 2 a prerequisite was missing (NOT a pass).
# Missing tools or libraries are listed; packaging/linux/ci-deps.sh prepares the Ubuntu 20.04 release environment.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
source "$root/tools/_validation.sh"
config=RelWithDebInfo clean=0 deps_only=0 jobs=4 mode=build
while (($#)); do
    case $1 in
        --release) config=Release ;;
        --clean) clean=1 ;;
        --deps) deps_only=1 ;;
        --test) mode=test ;;
        --gameplay-probe) mode=gameplay-probe ;;
        --updater) mode=updater ;;
        --updater-ui) mode=updater-ui ;;
        --bug-report) mode=bug-report ;;
        --localization) mode=localization ;;
        --gpu) mode=gpu ;;
        --packaging) mode=packaging ;;
        --controllers) mode=controllers ;;
        --no-clothes) mode=no-clothes ;;
        --timing-validation) mode=timing-validation ;;
        --high-refresh) mode=high-refresh ;;
        --unicorn) mode=unicorn ;;
        --validate-all) mode=validate-all ;;
        --verbose) verbose=1 ;;
        --jobs) shift; jobs=${1:-} ;;
        -h|--help) sed -n '2,30p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
[[ $jobs =~ ^[1-4]$ ]] || { echo "--jobs takes 1 to 4" >&2; exit 2; }
[[ $mode == build || $config == RelWithDebInfo ]] || { echo '--release builds the program only; the tests use RelWithDebInfo' >&2; exit 2; }

step() { printf '\n==> %s\n' "$*"; }
die() { echo "ERROR: $*" >&2; exit 1; }
if [[ $mode != build ]]; then
    test_parent=$(realpath -e -- "${TMPDIR:-/tmp}") || die "The temporary folder ${TMPDIR:-/tmp} does not exist"
    case $test_parent/ in
        /var/tmp/*) ;;
        //|/var/*|/bin/*|/boot/*|/dev/*|/etc/*|/lib*|/opt/*|/proc/*|/root/|/sbin/*|/sys/*|/usr/*|"$root"/*|"${HOME:-/home}"/)
            die "Tests may not create files below $test_parent: set TMPDIR to a temporary folder" ;;
    esac
fi
[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die 'This script builds for Linux x86_64 only (Windows: tools\build.ps1).'

build_dir=$root/build/cmake/linux
[[ $config == Release ]] && build_dir=$root/build/cmake/linux-release
ffmpeg_version=$(awk '{ gsub(/\r/, "") } $1 == "version" { print $2 }' "$root/gpu/ffmpeg.txt")
[[ -n $ffmpeg_version ]] || die 'gpu/ffmpeg.txt has no version'
ffmpeg_prefix=$root/cache/deps/ffmpeg/$ffmpeg_version/linux

# A folder this script deletes must be one it owns inside the repository: never the root, an ancestor, .git or .claude.
safe_remove() {
    local target
    target=$(realpath -m -- "$1")
    [[ -n $target && $target == "$root"/?* && $target != "$root/.git"* && $target != "$root/.claude"* ]] ||
        die "Refusing to remove $1"
    rm -rf -- "$target"
}

check_tools() {
    local cc=${CC:-clang} cxx=${CXX:-clang++} missing=() tool module
    for tool in "$cc" "$cxx" cmake ninja pkg-config git curl make nasm tar xz sha256sum timeout; do
        command -v "$tool" >/dev/null || missing+=("$tool")
    done
    command -v ld.lld >/dev/null || missing+=(ld.lld)
    command -v glslang >/dev/null || command -v glslangValidator >/dev/null || missing+=(glslang)
    if command -v pkg-config >/dev/null; then
        for module in sdl3 freetype2 libpng zlib openssl libxxhash vulkan; do
            pkg-config --exists "$module" || missing+=("pkg-config:$module")
        done
    fi
    if ((${#missing[@]})); then
        echo "Missing: ${missing[*]}" >&2
        echo 'packaging/linux/ci-deps.sh prepares the Ubuntu 20.04 release build environment (docs/LINUX.md).' >&2
        exit 1
    fi
}

# gpu/deps.txt: pristine pinned checkouts stamped with .cfb_commit, shared with tools\build.ps1; CMake builds the patched
# copies (cmake/CfbPinnedSources.cmake).
sync_pinned_sources() {
    local path url commit dir
    while read -r path url commit; do
        [[ -z ${path:-} || $path == \#* ]] && continue
        dir=$(realpath -m -- "$root/gpu/$path")
        [[ -f $dir/.cfb_commit && $(<"$dir/.cfb_commit") == "$commit" ]] && continue
        echo "Fetching $path (${commit:0:7})"
        [[ -e $dir ]] && safe_remove "$dir"
        mkdir -p "$dir"
        git -C "$dir" init --quiet
        timeout 600 git -C "$dir" fetch --quiet --depth 1 "$url" "$commit" || die "git fetch failed for $url"
        git -C "$dir" -c advice.detachedHead=false checkout --quiet FETCH_HEAD
        if [[ -f $dir/.gitmodules ]]; then
            timeout 600 git -C "$dir" submodule update --quiet --init --recursive --depth 1 || die "submodules of $path failed"
        fi
        printf '%s' "$commit" >"$dir/.cfb_commit"
    done < <(tr -d '\r' <"$root/gpu/deps.txt")
}

# The LGPL FFmpeg of gpu/ffmpeg.txt in the cache, never the distribution's GPL build.
sync_ffmpeg() {
    if bash "$root/tools/build-ffmpeg-linux.sh" --check "$ffmpeg_prefix" >/dev/null 2>&1; then
        echo "FFmpeg $ffmpeg_version (LGPL): current in $ffmpeg_prefix"
    else
        step "Building FFmpeg $ffmpeg_version (LGPL, gpu/ffmpeg.txt)"
        CFB_JOBS=$jobs CC=${CC:-clang} timeout 3600 bash "$root/tools/build-ffmpeg-linux.sh" "$ffmpeg_prefix" "$root/cache/deps/ffmpeg/$ffmpeg_version/work-linux"
    fi
    check_lgpl_ffmpeg
}

check_lgpl_ffmpeg() {
    local library file
    for library in avcodec avutil swscale; do
        file=$(find "$ffmpeg_prefix/lib" -maxdepth 1 -type f -name "lib$library.so.*" | head -1)
        [[ -n $file ]] || die "$ffmpeg_prefix has no lib$library"
        grep -aqF 'LGPL version 2.1 or later' "$file" || die "$file is not an LGPL build"
        ! grep -aqE -- '--enable-(gpl|nonfree)' "$file" || die "$file was configured with GPL or nonfree parts"
    done
}

configure() {
    local cache=$build_dir/CMakeCache.txt fresh=()
    if [[ -f $build_dir/build.ninja && -f $cache ]] && grep -qs "CMAKE_BUILD_TYPE:STRING=$config" "$cache" &&
       grep -qs "CFB_FFMPEG_PREFIX:PATH=$ffmpeg_prefix" "$cache"; then
        return 0
    fi
    [[ -f $cache ]] && fresh=(--fresh)
    step "Configuring $config in $build_dir"
    cmake -S "$root" -B "$build_dir" -G Ninja "${fresh[@]}" -DCMAKE_BUILD_TYPE="$config" \
        -DCMAKE_C_COMPILER="${CC:-clang}" -DCMAKE_CXX_COMPILER="${CXX:-clang++}" -DCFB_FFMPEG_PREFIX="$ffmpeg_prefix"
}

build_targets() {
    step "Building $* (ninja -j $jobs: only what is out of date)"
    timeout --foreground 3600 ninja -C "$build_dir" -k 0 -j "$jobs" "$@"
}

# The build step of a run. After a failure only the targets a real ninja run confirms as built may run: a dry run lists
# nothing past the globbed directory check and the CMake re-run, so it cannot see a failed object. A timed out build
# confirms nothing.
build_step() {
    local name=$1 target
    shift
    set_stage Build
    if [[ -n $blocked_reason ]]; then record "$name" blocked 0 "$blocked_reason"; stale+=("$@"); return 0; fi
    run_step "$name" 3600 build_targets "$@"
    [[ ${results[-1]} != "$name|passed|"* ]] || return 0
    for target in "$@"; do
        if [[ ${results[-1]} == "$name|timed out|"* ]] ||
           ! timeout --foreground 1800 ninja -C "$build_dir" -j "$jobs" "$target" >/dev/null 2>&1; then
            stale+=("$target")
        fi
    done
}

prepare() {
    check_tools
    step "Toolchain $(${CC:-clang} --version | head -1), $config, -j $jobs"
    step 'Pinned sources (gpu/deps.txt)'
    sync_pinned_sources
    step "FFmpeg $ffmpeg_version (gpu/ffmpeg.txt, LGPL)"
    sync_ffmpeg
    ((deps_only)) && return 0
    ((clean)) && { step "Cleaning $build_dir"; safe_remove "$build_dir"; }
    configure
}

prepared_root() {
    local prepared=$root/game/prepared/CUSA14836-1.00
    [[ -f $prepared/data/Base.cpk ]] && echo "$prepared"
    return 0
}

unicorn_python() {
    command -v python3 >/dev/null && python3 -I -c 'import unicorn' >/dev/null 2>&1 && echo python3
    return 0
}

node_tool() {
    local node version
    node=$(command -v node) || return 1
    version=$("$node" --version | sed 's/^v//')
    [[ $(printf '%s\n22.15\n' "$version" | sort -V | head -1) == 22.15 ]] || return 1
    echo "$node"
}

# The development lobby (server/online/local) on a free loopback port, stopped whatever happens.
# Sets lobby_address; run in this shell, as a subshell's exit would stop the server.
lobby_pid='' lobby_log='' lobby_address=''
start_lobby() {
    local node=$1 waited
    lobby_log=$(mktemp "${TMPDIR:-/tmp}/cfb-lobby-XXXXXX")
    "$node" "$root/server/online/local/server.js" --host 127.0.0.1 --port 0 --db :memory: >"$lobby_log" 2>&1 &
    lobby_pid=$!
    trap stop_lobby EXIT
    for waited in $(seq 1 150); do
        grep -qm1 '^listening http://127\.0\.0\.1:[0-9]*' "$lobby_log" && break
        kill -0 "$lobby_pid" 2>/dev/null || break
        sleep 0.1
    done
    lobby_address=$(sed -n 's|^listening http://\(127\.0\.0\.1:[0-9]*\).*|\1|p' "$lobby_log" | head -1)
}
stop_lobby() {
    if [[ -n $lobby_pid ]]; then
        # Its status is the SIGTERM sent here (143); under set -e it must not end the run before the summary.
        kill "$lobby_pid" 2>/dev/null || true
        wait "$lobby_pid" 2>/dev/null || true
    fi
    [[ -n $lobby_log && $lobby_log == "${TMPDIR:-/tmp}"/cfb-lobby-?* ]] && rm -f -- "$lobby_log"
    lobby_pid='' lobby_log=''
    return 0
}

bin() { echo "$build_dir/bin/$1"; }

# The suites of tools\test.ps1 that run on Linux. cfb-memory-posix-tests stands for cfb-memory-windows-tests;
# cfb-hang-watchdog-tests covers the POSIX watchdog. Windows-only: the trg-updater helper's tests (not built here).
suites=(cfb-memory-posix-tests cfb-hang-watchdog-tests cfb-download-tests cfb-tests cfb-log-tests cfb-online-view-tests
    cfb-online-menu-tests cfb-build-diagnostics-tests cfb-import-registry-tests
    cfb-window-tests cfb-cursor-tests cfb-pad-logic-tests cfb-pad-tests cfb-runtime-tests cfb-thread-cancel-tests cfb-broken-pipe-tests
    cfb-tiling-tests cfb-device-lost-tests cfb-present-tests cfb-frame-pacing-tests cfb-engine-probe-tests
    cfb-game-timing-tests cfb-gameplay-probe-tests cfb-render-lifetime-tests cfb-shader-interface-tests
    cfb-pipeline-cache-tests cfb-abi-probe-tests cfb-isa-tests cfb-jaguar-recip-tests cfb-videodec-tests cfb-crash-tests
    cfb-launcher-render-tests cfb-launcher-ui-tests cfb-update-tests cfb-update-network-tests cfb-report-tests
    cfb-report-page-tests cfb-trophy-tests cfb-game-patch-tests cfb-savedata-tests cfb-addcont-tests
    cfb-build-compat-tests cfb-exit-game-tests cfb-no-clothes-tests cfb-file-overlay-tests cfb-controller-prompts-tests cfb-localization-tests
    cfb-rapunzel-font-tests cfb-native-text-tests cfb-movie-subtitles-tests cfb-movie-overlay-tests cfb-artwork-text-tests)
hr_native=(cfb-game-timing-tests cfb-frame-pacing-tests cfb-game-patch-tests cfb-engine-probe-tests
    cfb-gameplay-probe-tests cfb-present-tests cfb-jaguar-recip-tests cfb-build-compat-tests)
# Suites whose checks cover the telemetry of every rate at once.
hr_telemetry=(cfb-gameplay-probe-tests 'timing baseline self-test')

# The status run_suite recorded for a suite, empty when it did not run.
recorded_status() {
    local entry name status rest
    for entry in "${results[@]}"; do
        IFS='|' read -r name status rest <<<"$entry"
        [[ $name != "$1" ]] || echo "$status"
    done
}

python_self_tests() {
    if ! command -v python3 >/dev/null; then
        record 'timing baseline self-test' 'not run' 0 'python3 not found'
        return
    fi
    run_suite 'timing baseline self-test' 120 python3 -I -B "$root/scripts/timing_baseline_import.py" --self-test
    run_suite 'session log self-test' 120 python3 -I -B "$root/scripts/puzzle_capture.py" --self-test
}

unicorn_msg_dialog() {
    local python=$1
    if [[ " ${stale[*]} " == *" cfb-import-registry-tests "* ]]; then record 'Unicorn MsgDialog check' blocked 0 'its exporter was not built'; return; fi
    if [[ -z $python ]]; then record 'Unicorn MsgDialog check' 'not run' 0 'Python with the unicorn module is unavailable'; return; fi
    if [[ ! -f $eboot ]]; then record 'Unicorn MsgDialog check' 'not run' 0 'the USA 1.00 eboot.bin is unavailable'; return; fi
    run_suite 'Unicorn MsgDialog check' 120 "$python" -I -B "$root/tests/unicorn_msg_dialog.py" "$eboot" "$(bin cfb-import-registry-tests)"
}

run_native() {
    run_suite "$1" 600 bash -c 'set -o pipefail; "$1" | tee "$2"' _ "$(bin "$1")" "$2/$1.log"
}

# Every suite once; the native high refresh tests keep their output in $1 for the matrix.
run_suites() {
    local suite
    for suite in "${suites[@]}"; do
        if [[ " ${hr_native[*]} " == *" $suite "* ]]; then
            run_native "$suite" "$1"
        else
            run_suite "$suite" 600 "$(bin "$suite")"
        fi
    done
}

# The 30-240 FPS matrix of tools\test.ps1 -HighRefresh: MATRIX lines of every native test and the Unicorn run.
# With a folder argument the native tests already ran into it (the full test run), so their output is reused.
high_refresh() {
    local python test log=${1:-} matrix fps category
    python=$(unicorn_python)
    if [[ -z $log ]]; then
        log=$(mktemp -d "${TMPDIR:-/tmp}/cfb-high-refresh-XXXXXX")
        for test in "${hr_native[@]}"; do
            run_native "$test" "$log"
        done
    fi
    if [[ " ${stale[*]} " == *" cfb-gameplay-probe-tests "* ]]; then
        record 'Unicorn differential run' blocked 0 'its exporter was not built'
    elif [[ -n $python && -f $eboot ]]; then
        run_suite 'Unicorn differential run' 600 bash -c 'set -o pipefail; "$1" -I -B -u "$2" "$3" "$4" | tee "$5"' _ "$python" \
            "$root/tests/unicorn_gameplay_probe.py" "$eboot" "$(bin cfb-gameplay-probe-tests)" "$log/unicorn.log"
    else
        record 'Unicorn differential run' 'not run' 0 'needs Python with the unicorn module and the USA 1.00 eboot.bin'
    fi
    if command -v python3 >/dev/null; then
        local arguments=(-I -B "$root/scripts/timing_session_regression.py")
        [[ -d $root/build/logs ]] && arguments+=(--logs "$root/build/logs")
        run_suite 'session fixture regression' 120 bash -c 'set -o pipefail; python3 "${@:2}" | tee "$1"' _ "$log/fixtures.log" "${arguments[@]}"
    else
        record 'session fixture regression' 'not run' 0 'python3 not found'
    fi
    matrix=$(cat "$log"/*.log 2>/dev/null | grep -E '^MATRIX [0-9]+ \S+ (PASS|FAIL|SKIP) ' || true)
    local shared=() shared_telemetry=0 suite name file cause
    for suite in "${hr_native[@]}" 'timing baseline self-test' 'Unicorn differential run' 'session fixture regression'; do
        case $(recorded_status "$suite") in failed|crashed|'timed out'|blocked) ;; *) continue ;; esac
        case $suite in
            'Unicorn differential run') file=$log/unicorn.log ;;
            'session fixture regression') file=$log/fixtures.log ;;
            *) file=$log/$suite.log ;;
        esac
        ! grep -qsE '^MATRIX [0-9]+ \S+ FAIL ' "$file" || continue
        cause=$(grep -sm1 '^FAIL ' "$file" || true)
        shared+=("$suite $(recorded_status "$suite")${cause:+; first failure: $cause}")
        for name in "${hr_telemetry[@]}"; do
            [[ $name != "$suite" ]] || shared_telemetry=1
        done
    done
    local row='%-5s | %-14s | %-16s | %-12s | %-13s | %-10s | %-15s | %-13s | %-18s | %-9s | %-6s | %-10s\n'
    printf "\n$row" FPS 'Native patches' 'Gameplay cadence' 'Block timing' 'Script timing' 'Menu input' \
        'Menu animations' 'Dialog timing' 'Puzzle icon timing' Telemetry Pacing Result
    for fps in 30 60 90 120 144 165 240; do
        local cells=() result=PASS
        for category in patches cadence block script input menu dialog puzzle telemetry pacing; do
            local rows
            rows=$(awk -v f="$fps" -v c="$category" '$2 == f && $3 == c { print $4 }' <<<"$matrix")
            local value=PASS
            if [[ -z $rows ]]; then value=MISSING; incomplete=1
            elif grep -q FAIL <<<"$rows"; then value=FAIL; failed=1
            elif grep -q SKIP <<<"$rows"; then value=SKIP; incomplete=1
            fi
            if [[ $value == FAIL ]]; then result=FAIL
            elif [[ $value != PASS && $result == PASS ]]; then result=INCOMPLETE
            fi
            [[ $category != telemetry || $value == FAIL ]] || ((!shared_telemetry)) || value='FAIL*'
            cells+=("$value")
        done
        if ((${#shared[@]})) && [[ $result != FAIL ]]; then result='FAIL*'; fi
        printf "$row" "$fps" "${cells[@]}" "$result"
        matrix_rates+=("$fps $result")
    done
    for cause in "${shared[@]}"; do
        echo "FAIL* shared by every FPS, not specific to one: $cause"
    done
    awk '$2 == 0 && $3 == "refused" { found = 1; if ($4 == "FAIL") bad = 1 }
         END { print "Unl.  | Unlimited is unsupported: " (!found ? "MISSING" : bad ? "FAIL" : "refused safely") }' <<<"$matrix"
    grep -E '^MATRIX 0 refused PASS' <<<"$matrix" >/dev/null || incomplete=1
    case $log in "${TMPDIR:-/tmp}"/cfb-high-refresh-?*) rm -rf -- "$log" ;; esac
}

# The high refresh matrix goes to its log; the report keeps one result per rate.
high_refresh_step() {
    set_stage HighRefresh
    high_refresh "$1" >>"$validation_dir/high-refresh.log"
}

full_tests() {
    local node=$1 test
    set_stage 'Standard tests'
    mapfile -t worker_tests < <(find "$root/server/online/test" -name '*.test.js' | sort)
    if [[ -n $node ]]; then
        run_suite 'cfb Worker tests' 900 bash -c 'cd "$1" && "$2" --test "${@:3}"' _ "$root/server/online" "$node" "${worker_tests[@]}"
    else
        record 'cfb Worker tests' blocked 0 'Node.js 22.15 or later is needed'
    fi
    run_suite 'patch workflow tests' 300 cmake "-DCFB_TEST_DIR=$build_dir/patch-workflow-tests" -P "$root/tests/patch_workflow_tests.cmake"
    run_suite 'Linux FFmpeg script tests' 300 bash "$root/tests/linux_ffmpeg_tests.sh"
    run_suite 'Linux lobby stop tests' 60 bash "$root/tests/linux_lobby_stop_tests.sh"
    run_suite 'Linux test runner tests' 120 bash "$root/tests/linux_test_runner_tests.sh"
    run_suite 'Linux package check tests' 120 bash "$root/tests/linux_package_tests.sh"
    run_suite 'Linux updater UI script tests' 60 bash "$root/tests/linux_updater_ui_tests.sh"
    build_step build-tests "${suites[@]}" cfb-online-hle-tests
    set_stage 'Standard tests'
    run_suite 'updater test target settings' 60 bash -c 'commands=$(ninja -C "$1" -t commands cfb-updater-ui) && ! grep -q -- -NOTFOUND <<<"$commands"' _ "$build_dir"
    hr_log=$(mktemp -d "${TMPDIR:-/tmp}/cfb-high-refresh-XXXXXX")
    run_suites "$hr_log"
    unicorn_msg_dialog "$(unicorn_python)"
    python_self_tests
    if [[ -z $node || -n $blocked_reason || " ${stale[*]} " == *" cfb-online-hle-tests "* ]]; then
        record cfb-online-hle-tests blocked 0 "${blocked_reason:-it was not built or Node.js is missing}"
    else
        start_lobby "$node"
        trap 'stop_lobby; validation_abort' EXIT
        if [[ -n $lobby_address ]]; then
            run_suite cfb-online-hle-tests 600 env CFB_TEST_LOBBY="ws://$lobby_address/" "$(bin cfb-online-hle-tests)"
        else
            record cfb-online-hle-tests 'not run' 0 'the development lobby did not start'
        fi
        stop_lobby
        trap validation_abort EXIT
    fi
    high_refresh_step "$hr_log"
}

if [[ $mode == updater-ui ]]; then
    prepare
    build_targets cfb-updater-ui
    port_version=$(sed -n 's/^set(CFB_PORT_VERSION "\([0-9.]*\)").*/\1/p' "$root/CMakeLists.txt")
    exec bash "$root/tools/updater-ui-linux.sh" "$(bin cfb-updater-ui)" \
        "$root/dist/CatherineFullBodyPC-v$port_version-x86_64.AppImage"
fi

game_root=$(prepared_root)
[[ -n $game_root ]] && export CFB_GAME_ROOT=$game_root
eboot=$root/game/prepared/CUSA14836-1.00/eboot.bin
gpu_suites=(cfb-abi-probe-tests cfb-pipeline-cache-tests cfb-device-lost-tests cfb-present-tests
    cfb-shader-interface-tests cfb-render-lifetime-tests cfb-crash-tests)
controllers_suites=(cfb-tests cfb-pad-logic-tests cfb-pad-tests cfb-launcher-ui-tests cfb-localization-tests)
no_clothes_suites=(cfb-no-clothes-tests cfb-tests cfb-localization-tests)
timing_suites=(cfb-gameplay-probe-tests cfb-game-timing-tests cfb-frame-pacing-tests cfb-present-tests)
# Besides the preparation: the steps each mode records.
full_steps=$((${#suites[@]} + 15))
case $mode in
    build) title="Build ($config)" steps=1 ;;
    gameplay-probe) title='Gameplay probe tests' steps=2; [[ -n $game_root ]] || steps=3 ;;
    updater) title='Updater tests' steps=4 ;;
    bug-report) title='Bug Report tests' steps=3 ;;
    localization) title='Localization tests' steps=2; [[ -n $game_root ]] || steps=3 ;;
    gpu) title='Graphics tests' steps=$((1 + ${#gpu_suites[@]})) ;;
    packaging) title='Packaging tests' steps=5 ;;
    controllers) title='Controller tests' steps=$((1 + ${#controllers_suites[@]})); [[ -n $game_root ]] || steps=$((steps + 1)) ;;
    no-clothes) title='No Clothes tests' steps=$((1 + ${#no_clothes_suites[@]})) ;;
    timing-validation) title='Timing validation' steps=$((3 + ${#timing_suites[@]})) ;;
    high-refresh) title='High refresh validation' steps=$((3 + ${#hr_native[@]})) ;;
    unicorn) title='Unicorn checks' steps=3 ;;
    test) title='Tests' steps=$full_steps ;;
    validate-all) title='Full validation' steps=$((full_steps + 1)) ;;
esac
((!deps_only)) || steps=0

validation_start "$title" $((steps + 1))
trap validation_abort EXIT
trap 'exit 130' INT TERM
run_step dependencies 3600 prepare
[[ ${results[-1]} == 'dependencies|passed|'* ]] || blocked_reason='the dependencies or the configuration failed'

if ((!deps_only)); then
    case $mode in
        build) build_step build-game catherine_full_body ;;
        gameplay-probe)
            build_step build-tests cfb-gameplay-probe-tests
            set_stage 'Standard tests'
            run_suite cfb-gameplay-probe-tests 600 "$(bin cfb-gameplay-probe-tests)"
            [[ -n $game_root ]] || record 'prepared game image' blocked 0 'game/prepared/CUSA14836-1.00/data/Base.cpk is missing'
            ;;
        updater)
            build_step build-tests cfb-update-tests cfb-update-network-tests cfb-download-tests
            set_stage 'Standard tests'
            for test in cfb-update-tests cfb-update-network-tests cfb-download-tests; do run_suite "$test" 600 "$(bin "$test")"; done
            ;;
        bug-report)
            node=$(node_tool) || { node=''; blocked_reason='Node.js 22.15 or later is needed'; }
            export CFB_NODE=$node
            build_step build-tests cfb-report-tests cfb-report-page-tests
            set_stage 'Standard tests'
            for test in cfb-report-tests cfb-report-page-tests; do run_suite "$test" 600 "$(bin "$test")"; done
            ;;
        localization)
            build_step build-tests cfb-localization-tests
            set_stage 'Standard tests'
            run_suite cfb-localization-tests 600 "$(bin cfb-localization-tests)"
            [[ -n $game_root ]] || record 'prepared game image' blocked 0 'game/prepared/CUSA14836-1.00/data/Base.cpk is missing'
            ;;
        gpu)
            build_step build-tests "${gpu_suites[@]}"
            set_stage 'Standard tests'
            for test in "${gpu_suites[@]}"; do run_suite "$test" 600 "$(bin "$test")"; done
            ;;
        packaging)
            set_stage 'Standard tests'
            run_suite 'Linux package check tests' 120 bash "$root/tests/linux_package_tests.sh"
            run_suite 'Linux test runner tests' 120 bash "$root/tests/linux_test_runner_tests.sh"
            build_step build-tests cfb-build-diagnostics-tests cfb-abi-probe-tests
            set_stage 'Standard tests'
            run_suite cfb-build-diagnostics-tests 600 "$(bin cfb-build-diagnostics-tests)"
            run_suite cfb-abi-probe-tests 60 "$(bin cfb-abi-probe-tests)"
            ;;
        controllers)
            build_step build-tests "${controllers_suites[@]}"
            set_stage 'Standard tests'
            for test in "${controllers_suites[@]}"; do run_suite "$test" 600 "$(bin "$test")"; done
            [[ -n $game_root ]] || record 'prepared game image' blocked 0 'game/prepared/CUSA14836-1.00/data/Base.cpk is missing'
            ;;
        no-clothes)
            build_step build-tests "${no_clothes_suites[@]}"
            set_stage 'Standard tests'
            for test in "${no_clothes_suites[@]}"; do run_suite "$test" 600 "$(bin "$test")"; done
            ;;
        timing-validation)
            build_step build-tests "${timing_suites[@]}"
            set_stage 'Standard tests'
            for test in "${timing_suites[@]}"; do run_suite "$test" 600 "$(bin "$test")"; done
            python_self_tests
            ;;
        high-refresh)
            build_step build-tests "${hr_native[@]}"
            set_stage HighRefresh
            hr_log=$(mktemp -d "${TMPDIR:-/tmp}/cfb-high-refresh-XXXXXX")
            for test in "${hr_native[@]}"; do run_native "$test" "$hr_log"; done
            high_refresh_step "$hr_log"
            ;;
        unicorn)
            python=$(unicorn_python)
            build_step build-tests cfb-gameplay-probe-tests cfb-import-registry-tests
            set_stage 'Standard tests'
            if [[ " ${stale[*]} " == *" cfb-gameplay-probe-tests "* ]]; then
                record 'Unicorn gameplay probe' blocked 0 'its exporter was not built'
            elif [[ -z $python || ! -f $eboot ]]; then
                record 'Unicorn gameplay probe' 'not run' 0 'needs Python with the unicorn module and the USA 1.00 eboot.bin'
            else
                run_suite 'Unicorn gameplay probe' 600 "$python" -I -B "$root/tests/unicorn_gameplay_probe.py" "$eboot" \
                    "$(bin cfb-gameplay-probe-tests)"
            fi
            unicorn_msg_dialog "$python"
            ;;
        test|validate-all)
            [[ $mode != validate-all ]] || build_step build-game catherine_full_body
            node=$(node_tool) || node=''
            export CFB_NODE=$node
            full_tests "$node"
            ;;
    esac
fi
code=0
validation_finish || code=$?
exit "$code"
