#!/usr/bin/env bash
# The Linux release flow for a checkout on a Windows drive (tools\package-release.ps1 starts it through wsl.exe in the
# UbuntuBuild distribution): mirrors the sources into a Linux folder, builds, runs the headless Linux suites, packages
# and verifies the AppImage, and copies it into the checkout's dist/. Local only: nothing is published or uploaded, and
# neither the program nor the AppImage is ever started. Adapted from shadow-of-the-beast-pc. The earlier AppImage in
# dist/ stays until the new one is built, verified and copied (tools/_publish.sh).
#
#   tools/package-release-linux.sh [--clean] [--skip-build] [--skip-tests] [--jobs N]
#
# A Windows drive is slow to build on and has no Unix file modes, so only what changed is mirrored into
# ${CFB_WSL_BUILD_DIR:-${UB_WORK:-~/.cache/catherine-full-body-pc-build}}. Needs the build environment of UbuntuBuild (or of
# packaging/linux/ci-deps.sh) and rsync.
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project cfb --config release -- bash "$0" "$@"
source=$(cd -- "$(dirname -- "$0")/.." && pwd)
clean=0 skip_build=0 skip_tests=0 jobs=4
while (($#)); do
    case $1 in
        --clean) clean=1 ;;
        --skip-build) skip_build=1 ;;
        --skip-tests) skip_tests=1 ;;
        --jobs) shift; jobs=${1:-} ;;
        -h|--help) sed -n '2,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
[[ $jobs =~ ^[1-4]$ ]] || { echo "--jobs takes 1 to 4" >&2; exit 2; }
[[ ${UB_JOBS:-} =~ ^[1-4]$ ]] && ((jobs > UB_JOBS)) && jobs=$UB_JOBS

step() { printf '\n==> %s\n' "$*"; }
die() { echo "ERROR: $*" >&2; exit 1; }
. "$source/tools/_publish.sh"

[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die 'This needs Linux x86_64 (WSL2 on a 64-bit PC).'
command -v rsync >/dev/null || die 'rsync is missing. UbuntuBuild is provisioned once for all projects (ub-doctor checks it); on another Ubuntu 20.04 machine run packaging/linux/ci-deps.sh.'

# rsync --delete removes what the checkout does not have: anything the mirror should not hold stops the release first.
check_mirror() { # mirror source marker
    local entry leaf found
    for entry in "$1"/* "$1"/.[!.]* "$1"/..?*; do
        [[ -e $entry || -L $entry ]] || continue
        leaf=${entry##*/}
        [[ ! -L $entry ]] || die "$entry is a link"
        case $leaf in
            "$3" | .ub-lastuse | build | cache | out | dist) continue ;;
            user | user_data | logs | game | savedata) die "$entry may hold personal data; nothing was changed" ;;
        esac
        [[ -e $2/$leaf ]] || die "$entry is not part of the checkout; nothing was changed"
    done
    for entry in "$1/dist" "$1/out"; do
        [[ -d $entry ]] || continue
        found=$(find "$entry" -maxdepth 3 \( -name user -o -name user_data -o -name logs -o -name game -o -name savedata \) -print -quit)
        [[ -z $found ]] || die "$found may hold personal data; nothing was changed"
    done
}

mirror=${CFB_WSL_BUILD_DIR:-${UB_WORK:-${XDG_CACHE_HOME:-$HOME/.cache}/catherine-full-body-pc-build}}
mkdir -p "$mirror"
mirror=$(cd -- "$mirror" && pwd)
# Below the home folder, or exactly the UB_WORK folder of ub-run (two levels, project and configuration, below its work root).
own=0
if [[ -n ${UB_WORK:-} && $mirror == "$(realpath -m -- "$UB_WORK")" && $mirror == "$(realpath -m -- "${UB_WORK_ROOT:-/var/lib/ubuntu-build/work}")"/?*/?* ]]; then own=1; fi
[[ $mirror != "$source" && $mirror != "$source"/* && $source != "$mirror"/* && ( $mirror == "$HOME"/?* || $own == 1 ) ]] ||
    die "The build folder $mirror must be a folder of its own below $HOME (or the UB_WORK folder of ub-run), outside the checkout."
# The mirror step deletes what the checkout does not have, so it only runs in a folder it made its own.
marker=.cfb-release-mirror
[[ -f $mirror/$marker || -z $(ls -A -- "$mirror" | grep -vxF .ub-lastuse || true) ]] ||
    die "$mirror holds other files; name an empty folder in CFB_WSL_BUILD_DIR."
check_mirror "$mirror" "$source" "$marker"
mkdir -p "$source/dist"
assert_output_dir "$source/dist" "$source"
: >"$mirror/$marker"

step "Mirroring the sources into $mirror"
# Content, not timestamps, decides what is copied: a restored older file must still rebuild. Game data, user data and
# builds (including the Windows FFmpeg) never cross; the pinned sources are fetched again on Linux.
rsync -rl --checksum --no-times --delete --chmod=D755,F644 --exclude "/$marker" --exclude /.ub-lastuse \
    --exclude '/.git' --exclude '/.claude' --exclude '/game' --exclude '/user' --exclude '/cache' --exclude '/logs' \
    --exclude '/build' --exclude '/dist' --exclude '/out' --exclude '/.venv' --exclude 'node_modules' --exclude '.wrangler' \
    --exclude '/gpu/third_party/imgui' --exclude '/gpu/third_party/magic_enum' --exclude '/gpu/third_party/miniz' \
    --exclude '/gpu/third_party/xbyak' --exclude '/third_party/trg-launcher' \
    "$source/" "$mirror/"
chmod +x "$mirror"/tools/*.sh "$mirror"/packaging/linux/*.sh "$mirror"/packaging/linux/AppRun

cd "$mirror"
if ((clean)); then
    for folder in build/cmake/linux build/cmake/linux-release build/appimage; do
        [[ -e $folder ]] && rm -rf -- "${mirror:?}/$folder"
    done
fi
incomplete=0
if ((!skip_build)); then
    step 'Linux Release build'
    bash tools/build.sh --release --jobs "$jobs"
    if ((!skip_tests)); then
        step 'Headless Linux suites (nothing is started)'
        # The mirror has no game data, so checks that need it report INCOMPLETE; only a failure stops the release.
        log=$(mktemp)
        tests=0
        bash tools/build.sh --test --jobs "$jobs" 2>&1 | tee "$log" || tests=$?
        if ((tests == 2)) && grep -q '^INCOMPLETE: ' "$log"; then incomplete=1; fi
        rm -f -- "$log"
        ((tests == 0 || incomplete)) || die "The Linux suites failed (exit $tests)."
    fi
fi
mkdir -p "$mirror/out"
release=$(mktemp -d "$mirror/out/release.XXXXXX")
staging=''
cleanup_release() {
    if [[ -n $staging ]]; then remove_staging "$source/dist" "$staging"; fi
    case $release in "$mirror"/out/release.??????) rm -rf -- "$release" ;; esac
}
trap cleanup_release EXIT
bash tools/package-linux.sh --skip-build --out-dir "$release"

step "Copying the AppImage into $source/dist"
shopt -s nullglob
images=("$release"/CatherineFullBodyPC-v*-x86_64.AppImage)
((${#images[@]} == 1)) || die "Expected one AppImage in $release, found ${#images[@]}"
name=$(basename -- "${images[0]}" .AppImage)
recover_publications "$source/dist"
staging=$(new_staging "$source/dist")
cp -- "$release/$name.AppImage" "$release/$name.AppImage.sha256" "$staging/"
cp -r -- "$release/$name-symbols" "$staging/"
cmp -s -- "$release/$name.AppImage" "$staging/$name.AppImage" || die 'the copied AppImage differs from the verified one'
(cd "$staging" && sha256sum -c -- "$name.AppImage.sha256")
publish_set "$source/dist" "$staging" "$name"
printf '\nLinux AppImage: %s\n' "$source/dist/$name.AppImage"
if ((incomplete)); then
    echo 'WARNING: the Linux suites were INCOMPLETE (a check did not execute); they do not validate this AppImage.'
fi
