#!/usr/bin/env bash
# tools/package-linux.sh's local-path and stale-name check on the texts the AppImage really ships, and the safe
# publication into dist (tools/_publish.sh). Synthetic files in a temporary folder; builds and starts nothing.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$repo/tools/package-linux.sh"
work=$(mktemp -d "${TMPDIR:-/tmp}/cfb-package-tests-XXXXXX")
trap '[[ $work == "${TMPDIR:-/tmp}"/cfb-package-tests-?* && -d $work && ! -L $work ]] && rm -rf -- "$work"' EXIT

checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$2"; then failures=$((failures + 1)); echo "FAIL: $1"; fi
}
# The synthetic AppDir is incomplete, so the check always fails; its last line proves it ran to the end under set -e.
checked() { # appdir
    bash -c 'set -euo pipefail; . "$1/tools/package-linux.sh"; check_appdir "$2"' _ "$repo" "$1" 2>&1 || true
}
stale() { grep -c 'local path or stale name' <<<"$out" || true; }

shipped=$work/shipped
mkdir -p "$shipped/$license_dir" "$shipped/$doc_dir"
cp "$repo/docs/THIRD-PARTY.md" "$shipped/$license_dir/THIRD-PARTY.md"
cp "$repo/packaging/licenses/THIRD-PARTY-LICENSES.txt" "$shipped/$license_dir/THIRD-PARTY-LICENSES.txt"
cp "$repo/LICENSE" "$shipped/$license_dir/LICENSE.txt"
cp "$repo/assets/source/controller/LICENSE-Gamepad-Asset-Pack.txt" "$shipped/$license_dir/LICENSE-Gamepad-Asset-Pack.txt"
cp "$repo/packaging/README-linux.txt" "$shipped/$doc_dir/README.txt"
cp "$repo/packaging/linux/AppRun" "$shipped/AppRun"
cp "$repo/packaging/linux/$desktop_file" "$shipped/$desktop_file"
out=$(checked "$shipped")
check 'the shipped texts carry no local path or stale name' '[[ $(stale) == 0 ]]'
check 'the check runs to its end' '[[ $out == *"AppDir check failed:"* ]]'

other=$work/other
mkdir -p "$other/$license_dir" "$other/$doc_dir"
echo 'Alienation PC' >"$other/$doc_dir/README.txt"
out=$(checked "$other")
check "another port's name is still refused elsewhere" '[[ $out == *"stale name '\''alienation'\'' in $doc_dir/README.txt"* ]]'

paths=$work/paths
mkdir -p "$paths/$license_dir"
echo 'Alienation PC, S:/VisualStudio/repos' >"$paths/$license_dir/THIRD-PARTY.md"
out=$(checked "$paths")
check 'a local path is still refused in the credits' '[[ $out == *"stale name '\''VisualStudio'\'' in $license_dir/THIRD-PARTY.md"* ]]'

pattern=$(personal_path_pattern)
personal() { # text [encoding]
    printf '%s' "$1" | iconv -f utf-8 -t "${2:-utf-8}" >"$work/text"
    LC_ALL=C grep -a -q -P -- "$pattern" "$work/text"
}
for text in 'C:\Users\Marisol\x.c' 'e:/users/someone' '/mnt/c/Users/other/src' '\Users\Marisol\x' '/home/builder/src/a.c'; do
    check "a personal folder is refused: $text" 'personal "$text"'
    check "and as UTF-16: $text" 'personal "$text" utf-16le'
done
for text in 'C:\Users\' '/home/' '/home/%s/.config' 'https://api.example.com/users/name/repos' 'Users/groups'; do
    check "not a personal folder: $text" '! personal "$text" && ! personal "$text" utf-16le'
done
check 'no user name is written into the check' '! grep -q -i "users.saulo" "$repo/tools/package-linux.sh"'


# Publication into dist (tools/_publish.sh) with synthetic files: refusals, failures at every step, an interruption.
release=CatherineFullBodyPC-v9.9.9-x86_64
staged() { # dist content
    local folder
    folder=$(new_staging "$1")
    mkdir "$folder/$release-symbols"
    echo "$2 debug" >"$folder/$release-symbols/catherine_full_body.debug"
    echo "$2 image" >"$folder/$release.AppImage"
    (cd "$folder" && sha256sum -- "$release.AppImage" >"$release.AppImage.sha256")
    echo "$folder"
}
# fail: "retire <item>" or "place <item>" makes that move fail once, or end the process with "stop".
publish() ( # dist content [fail] [stop]
    publish_dist=$1 fail=${3:-} stop=${4:-} failed_once=0
    publish_staging=$(staged "$1" "$2")
    trap 'remove_staging "$publish_dist" "$publish_staging"' EXIT
    eval "real_$(declare -f publish_move)"
    publish_move() {
        local step=''
        if [[ $2 == */retired/* ]]; then step="retire ${2##*/}"
        elif [[ $1 != */retired/* && $2 == "$publish_dist"/* ]]; then step="place ${2##*/}"
        fi
        if [[ -n $fail && $step == "$fail" ]] && ((!failed_once)); then
            failed_once=1
            [[ -z $stop ]] || exit 9
            return 1
        fi
        real_publish_move "$@"
    }
    publish_set "$publish_dist" "$publish_staging" "$release"
)
snapshot() { # dist
    (cd "$1" && find . -path './.staging.*' -prune -o -type f -print0 | sort -z | xargs -0 -r sha256sum &&
        find . -path './.staging.*' -prune -o \( -type d -o -type l \) -print | sort)
}
staging_left() { compgen -G "$1/.staging.*" >/dev/null; }

dist=$work/dist
mkdir -p "$dist/user/savedata" "$dist/logs"
echo settings >"$dist/user/cfb.ini"
echo save >"$dist/user/savedata/data.bin"
echo log >"$dist/logs/a.log"
data=$(snapshot "$dist")
check 'a failing first publication fails' '! publish "$dist" first "place $release.AppImage" 2>/dev/null'
check 'and leaves only the data that was there' '[[ $(snapshot "$dist") == "$data" ]]'
check 'the first publication' 'publish "$dist" first && [[ -f $dist/$release.AppImage.sha256 ]]'
check 'a later one replaces it' 'publish "$dist" second && grep -q second "$dist/$release.AppImage"'
check 'no staging folder is left' '! staging_left "$dist"'
check 'player data beside the AppImage is untouched' '[[ $(cat "$dist/user/cfb.ini" "$dist/user/savedata/data.bin" "$dist/logs/a.log") == $(printf "settings\nsave\nlog") ]]'
released=$(snapshot "$dist")

for step in "retire $release.AppImage.sha256" "retire $release.AppImage" "retire $release-symbols" \
    "place $release-symbols" "place $release.AppImage" "place $release.AppImage.sha256"; do
    check "a failure at '$step' is reported" '! publish "$dist" third "$step" >/dev/null 2>&1'
    check "a failure at '$step' keeps the earlier files" '[[ $(snapshot "$dist") == "$released" ]] && ! staging_left "$dist"'
done

code=0
publish "$dist" third "place $release.AppImage" stop >/dev/null 2>&1 || code=$?
check 'the interrupted publication stopped half way' '((code == 9)) && [[ ! -e $dist/$release.AppImage.sha256 ]]'
recover_publications "$dist" 2>/dev/null
check 'the next packaging puts the earlier files back' '[[ $(snapshot "$dist") == "$released" ]]'

echo mine >"$dist/$release-symbols/notes.txt"
before=$(snapshot "$dist")
check 'a symbols folder with other files is not replaced' '! publish "$dist" third >/dev/null 2>&1'
check 'and nothing changes' '[[ $(snapshot "$dist") == "$before" ]]'
rm -- "$dist/$release-symbols/notes.txt"
mkdir "$work/elsewhere"
mv -- "$dist/$release-symbols" "$work/kept-symbols"
ln -s "$work/elsewhere" "$dist/$release-symbols"
check 'a linked symbols folder is refused' '! publish "$dist" third >/dev/null 2>&1 && [[ -z $(ls -A "$work/elsewhere") ]]'

accepted() { (assert_output_dir "$1" "$repo") >/dev/null 2>&1; }
ln -s "$work/elsewhere" "$work/linked"
for folder in '' / /usr /usr/lib /etc /var/lib "$HOME" "$repo" "$(dirname -- "$repo")" "$repo/tools" "$repo/.git" "$repo/.claude" \
    "$work/linked" "$work/dist/../elsewhere" "$work/missing"; do
    check "refused as an output folder: '$folder'" '! accepted "$folder"'
done
check 'a temporary output folder is accepted' 'accepted "$work/elsewhere"'

eval "$(sed -n '/^check_mirror() {/,/^}$/p' "$repo/tools/package-release-linux.sh")"
mirrored() { (check_mirror "$work/mirror" "$repo" .cfb-release-mirror) >/dev/null 2>&1; }
mkdir -p "$work/mirror/tools" "$work/mirror/build" "$work/mirror/dist"
check 'a build mirror is accepted' 'mirrored'
for entry in user logs game notes.txt dist/user out/release.x/logs; do
    mkdir -p "$work/mirror/$entry"
    check "a mirror holding $entry is refused" '! mirrored'
    top=${entry%%/*}
    case $top in
        dist | out) rmdir -- "$work/mirror/$entry" ;;
        *) rmdir -- "$work/mirror/$top" ;;
    esac
done
check 'no packaging script deletes earlier artifacts' '! grep -qE "rm -r?f .*[$][{]?(source|dist|symbols|appdir)" "$repo/tools/package-linux.sh" "$repo/tools/package-release-linux.sh"'

echo "linux package check: $checks checks, $failures failures"
[[ $failures == 0 ]]
