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
#   tools/build.sh --gpu              the driver call probe, pipeline cache and other headless graphics tests
#   tools/build.sh --packaging        the packaging safety and test isolation checks
#   tools/build.sh --timing-validation build and run the timing, gameplay probe, frame pacing and presentation tests
#   tools/build.sh --high-refresh     the 30-240 FPS matrix: native timing tests, Unicorn differential run, fixtures
#   tools/build.sh --unicorn          the Unicorn gameplay probe and MsgDialog checks (Python with the unicorn module)
#   tools/build.sh --jobs N           at most N build jobs (1-4, default 4)
#
# Exit codes of the test modes: 0 everything ran and passed, 1 a failure, 2 a prerequisite was missing (NOT a pass).
# Missing tools or libraries are listed; packaging/linux/ci-deps.sh prepares the Ubuntu 20.04 release environment.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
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
        --gpu) mode=gpu ;;
        --packaging) mode=packaging ;;
        --timing-validation) mode=timing-validation ;;
        --high-refresh) mode=high-refresh ;;
        --unicorn) mode=unicorn ;;
        --jobs) shift; jobs=${1:-} ;;
        -h|--help) sed -n '2,23p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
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
    timeout 3600 ninja -C "$build_dir" -j "$jobs" "$@"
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

# Suite results: name|status|seconds|detail, printed as tools\test.ps1's TEST RESULT summary.
results=()
failed=0 incomplete=0
record() { results+=("$1|$2|$3|$4"); case $2 in failed|"timed out") failed=1 ;; "not run") incomplete=1 ;; esac; }
now_ms() { local now=${EPOCHREALTIME/[.,]/}; echo $((now / 1000)); }

# run_suite <name> <seconds> <command...>: bounded in time, its process group stopped on a timeout.
run_suite() {
    local name=$1 seconds=$2 begin code=0 elapsed temporary base=${TMPDIR:-/tmp}
    shift 2
    step "Running $name (bounded to $seconds s)"
    temporary=$(mktemp -d "$base/cfb-run-XXXXXX") || { record "$name" failed 0 'no temporary folder'; return 0; }
    begin=$(now_ms)
    TMPDIR=$temporary TMP=$temporary TEMP=$temporary timeout --kill-after=10 "$seconds" "$@" || code=$?
    elapsed=$(( ($(now_ms) - begin) / 1000 ))
    case $temporary in "$base"/cfb-run-??????) [[ -L $temporary ]] || rm -rf -- "$temporary" ;; esac
    if ((code == 0)); then record "$name" passed "$elapsed" ''
    elif ((code == 124 || code == 137)); then record "$name" 'timed out' "$elapsed" "no result within $seconds s; stopped"
    elif ((code == 77)); then record "$name" 'not run' "$elapsed" 'its inputs are unavailable'
    else record "$name" failed "$elapsed" "exit code $code"
    fi
    return 0
}

summary() {
    local entry name status seconds detail
    printf '\nTEST RESULT\n'
    for entry in "${results[@]}"; do
        IFS='|' read -r name status seconds detail <<<"$entry"
        printf '  %-10s %-34s %4ss %s\n' "${status^^}" "$name" "$seconds" "$detail"
    done
    if ((failed)); then echo 'FAILED'; exit 1; fi
    if ((incomplete)); then echo 'INCOMPLETE: a check did NOT execute; this is not a pass'; exit 2; fi
    echo 'PASSED'
    exit 0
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

check_tools
step "Toolchain $(${CC:-clang} --version | head -1), $config, -j $jobs"
step 'Pinned sources (gpu/deps.txt)'
sync_pinned_sources
step "FFmpeg $ffmpeg_version (gpu/ffmpeg.txt, LGPL)"
sync_ffmpeg
((deps_only)) && exit 0
((clean)) && { step "Cleaning $build_dir"; safe_remove "$build_dir"; }
configure

game_root=$(prepared_root)
[[ -n $game_root ]] && export CFB_GAME_ROOT=$game_root
eboot=$root/game/prepared/CUSA14836-1.00/eboot.bin

# The suites of tools\test.ps1 that run on Linux. cfb-memory-posix-tests stands for cfb-memory-windows-tests;
# cfb-hang-watchdog-tests covers the POSIX watchdog. Windows-only: the trg-updater helper's tests (not built here).
suites=(cfb-memory-posix-tests cfb-hang-watchdog-tests cfb-download-tests cfb-tests cfb-log-tests cfb-online-view-tests
    cfb-online-menu-tests cfb-build-diagnostics-tests cfb-import-registry-tests
    cfb-window-tests cfb-cursor-tests cfb-pad-tests cfb-runtime-tests cfb-thread-cancel-tests cfb-broken-pipe-tests
    cfb-tiling-tests cfb-device-lost-tests cfb-present-tests cfb-frame-pacing-tests cfb-engine-probe-tests
    cfb-game-timing-tests cfb-gameplay-probe-tests cfb-render-lifetime-tests cfb-shader-interface-tests
    cfb-pipeline-cache-tests cfb-abi-probe-tests cfb-isa-tests cfb-jaguar-recip-tests cfb-videodec-tests cfb-crash-tests
    cfb-launcher-render-tests cfb-launcher-ui-tests cfb-update-tests cfb-update-network-tests cfb-report-tests
    cfb-report-page-tests cfb-trophy-tests cfb-game-patch-tests cfb-savedata-tests cfb-addcont-tests
    cfb-build-compat-tests cfb-exit-game-tests cfb-file-overlay-tests cfb-controller-prompts-tests cfb-localization-tests
    cfb-rapunzel-font-tests cfb-native-text-tests cfb-movie-subtitles-tests cfb-movie-overlay-tests cfb-artwork-text-tests)
hr_native=(cfb-game-timing-tests cfb-frame-pacing-tests cfb-game-patch-tests cfb-engine-probe-tests cfb-present-tests
    cfb-jaguar-recip-tests cfb-build-compat-tests)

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
    if [[ -n $python && -f $eboot ]]; then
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
    printf '\n%-5s | %-14s | %-16s | %-12s | %-13s | %-8s\n' FPS 'Native patches' 'Gameplay cadence' 'Block timing' 'Script timing' Pacing
    for fps in 30 60 90 120 144 165 240; do
        local cells=()
        for category in patches cadence block script pacing; do
            local rows
            rows=$(awk -v f="$fps" -v c="$category" '$2 == f && $3 == c { print $4 }' <<<"$matrix")
            if [[ -z $rows ]]; then cells+=(MISSING); incomplete=1
            elif grep -q FAIL <<<"$rows"; then cells+=(FAIL); failed=1
            elif grep -q SKIP <<<"$rows"; then cells+=(SKIP); incomplete=1
            else cells+=(PASS); fi
        done
        printf '%-5s | %-14s | %-16s | %-12s | %-13s | %-8s\n' "$fps" "${cells[@]}"
    done
    awk '$2 == 0 && $3 == "refused" { found = 1; if ($4 == "FAIL") bad = 1 }
         END { print "Unl.  | Unlimited is unsupported: " (!found ? "MISSING" : bad ? "FAIL" : "refused safely") }' <<<"$matrix"
    grep -E '^MATRIX 0 refused PASS' <<<"$matrix" >/dev/null || incomplete=1
    case $log in "${TMPDIR:-/tmp}"/cfb-high-refresh-?*) rm -rf -- "$log" ;; esac
}

case $mode in
    build)
        build_targets catherine_full_body
        printf '\nBuilt %s\n' "$(bin catherine_full_body)"
        exit 0
        ;;
    gameplay-probe)
        build_targets cfb-gameplay-probe-tests
        run_suite cfb-gameplay-probe-tests 600 "$(bin cfb-gameplay-probe-tests)"
        [[ -n $game_root ]] || record 'prepared game image' 'not run' 0 'game/prepared/CUSA14836-1.00/data/Base.cpk is missing'
        summary
        ;;
    updater)
        build_targets cfb-update-tests cfb-update-network-tests cfb-download-tests
        run_suite cfb-update-tests 600 "$(bin cfb-update-tests)"
        run_suite cfb-update-network-tests 600 "$(bin cfb-update-network-tests)"
        run_suite cfb-download-tests 600 "$(bin cfb-download-tests)"
        summary
        ;;
    updater-ui)
        build_targets cfb-updater-ui
        port_version=$(sed -n 's/^set(CFB_PORT_VERSION "\([0-9.]*\)").*/\1/p' "$root/CMakeLists.txt")
        exec bash "$root/tools/updater-ui-linux.sh" "$(bin cfb-updater-ui)" \
            "$root/dist/CatherineFullBodyPC-v$port_version-x86_64.AppImage"
        ;;
    bug-report)
        node=$(node_tool) || { record 'Bug Report tests' 'not run' 0 'Node.js 22.15 or later is needed'; summary; }
        export CFB_NODE=$node
        build_targets cfb-report-tests cfb-report-page-tests
        run_suite cfb-report-tests 600 "$(bin cfb-report-tests)"
        run_suite cfb-report-page-tests 600 "$(bin cfb-report-page-tests)"
        summary
        ;;
    gpu)
        gpu_suites=(cfb-abi-probe-tests cfb-pipeline-cache-tests cfb-device-lost-tests cfb-present-tests
            cfb-shader-interface-tests cfb-render-lifetime-tests cfb-crash-tests)
        build_targets "${gpu_suites[@]}"
        for test in "${gpu_suites[@]}"; do
            run_suite "$test" 600 "$(bin "$test")"
        done
        summary
        ;;
    packaging)
        run_suite 'Linux package check tests' 120 bash "$root/tests/linux_package_tests.sh"
        run_suite 'Linux test runner tests' 60 bash "$root/tests/linux_test_runner_tests.sh"
        build_targets cfb-build-diagnostics-tests cfb-abi-probe-tests
        run_suite cfb-build-diagnostics-tests 600 "$(bin cfb-build-diagnostics-tests)"
        run_suite cfb-abi-probe-tests 60 "$(bin cfb-abi-probe-tests)"
        summary
        ;;
    timing-validation)
        build_targets cfb-gameplay-probe-tests cfb-game-timing-tests cfb-frame-pacing-tests cfb-present-tests
        for test in cfb-gameplay-probe-tests cfb-game-timing-tests cfb-frame-pacing-tests cfb-present-tests; do
            run_suite "$test" 600 "$(bin "$test")"
        done
        python_self_tests
        summary
        ;;
    high-refresh)
        build_targets cfb-game-timing-tests cfb-frame-pacing-tests cfb-game-patch-tests cfb-engine-probe-tests \
            cfb-gameplay-probe-tests cfb-present-tests cfb-jaguar-recip-tests cfb-build-compat-tests
        high_refresh
        summary
        ;;
    unicorn)
        python=$(unicorn_python)
        build_targets cfb-gameplay-probe-tests cfb-import-registry-tests
        if [[ -z $python || ! -f $eboot ]]; then
            record 'Unicorn gameplay probe' 'not run' 0 'needs Python with the unicorn module and the USA 1.00 eboot.bin'
        else
            run_suite 'Unicorn gameplay probe' 600 "$python" -I -B "$root/tests/unicorn_gameplay_probe.py" "$eboot" \
                "$(bin cfb-gameplay-probe-tests)"
        fi
        unicorn_msg_dialog "$python"
        summary
        ;;
    test)
        node=$(node_tool) || die 'Node.js 22.15 or later is needed for the report Worker tests: install it from https://nodejs.org.'
        export CFB_NODE=$node
        step "Running the cfb Worker tests (Node.js $("$node" --version), in-memory storage)"
        mapfile -t worker_tests < <(find "$root/server/online/test" -name '*.test.js' | sort)
        run_suite 'cfb Worker tests' 900 bash -c 'cd "$1" && "$2" --test "${@:3}"' _ "$root/server/online" "$node" "${worker_tests[@]}"
        run_suite 'patch workflow tests' 300 cmake "-DCFB_TEST_DIR=$build_dir/patch-workflow-tests" -P "$root/tests/patch_workflow_tests.cmake"
        run_suite 'Linux FFmpeg script tests' 300 bash "$root/tests/linux_ffmpeg_tests.sh"
        run_suite 'Linux lobby stop tests' 60 bash "$root/tests/linux_lobby_stop_tests.sh"
        run_suite 'Linux test runner tests' 60 bash "$root/tests/linux_test_runner_tests.sh"
        run_suite 'Linux package check tests' 120 bash "$root/tests/linux_package_tests.sh"
        run_suite 'Linux updater UI script tests' 60 bash "$root/tests/linux_updater_ui_tests.sh"
        build_targets "${suites[@]}" cfb-online-hle-tests
        run_suite 'updater test target settings' 60 bash -c 'commands=$(ninja -C "$1" -t commands cfb-updater-ui) && ! grep -q -- -NOTFOUND <<<"$commands"' _ "$build_dir"
        hr_log=$(mktemp -d "${TMPDIR:-/tmp}/cfb-high-refresh-XXXXXX")
        run_suites "$hr_log"
        unicorn_msg_dialog "$(unicorn_python)"
        high_refresh "$hr_log"
        python_self_tests
        start_lobby "$node"
        if [[ -n $lobby_address ]]; then
            run_suite cfb-online-hle-tests 600 env CFB_TEST_LOBBY="ws://$lobby_address/" "$(bin cfb-online-hle-tests)"
        else
            record cfb-online-hle-tests 'not run' 0 'the development lobby did not start'
        fi
        stop_lobby
        summary
        ;;
esac
