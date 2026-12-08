#!/usr/bin/env bash
# tools/updater-ui-linux.sh on stand-in files: preparation, checks and cleanup. Builds, starts and downloads nothing.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$repo/tools/updater-ui-linux.sh"
work=$(mktemp -d "${TMPDIR:-/tmp}/cfb-updater-ui-tests-XXXXXX")
trap '[[ $work == "${TMPDIR:-/tmp}"/cfb-updater-ui-tests-?* && -d $work && ! -L $work ]] && rm -rf -- "$work"' EXIT

checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$2"; then failures=$((failures + 1)); echo "FAIL: $1"; fi
}

installed=CatherineFullBodyPC-v0.1.0-x86_64.AppImage
echo 'stand-in launcher' >"$work/launcher"
echo 'stand-in AppImage' >"$work/$installed"
mkdir "$work/temp"
folder=$(TMPDIR=$work/temp ui_new_folder "$repo")
check 'the throwaway folder is made in the temporary folder' '[[ $folder == "$(realpath "$work/temp")"/cfb-updater-ui-???????? ]]'
check 'a temporary folder inside the repository is refused' '! TMPDIR=$repo/tools ui_new_folder "$repo" >/dev/null'

ui_prepare "$folder" "$work/launcher" "$work/$installed" "$repo"
ui_release_json "$folder" http://127.0.0.1:4321
check 'the installation is a copy of the AppImage with the test marker' \
    'cmp -s "$folder/app/$installed" "$work/$installed" && [[ -f $folder/program/updater-ui-test.txt ]]'
check 'the synthetic release starts with the same bytes and differs' \
    'cmp -s -n "$(stat -c %s "$work/$installed")" "$folder/served/$ui_asset" "$work/$installed" && ! cmp -s "$folder/served/$ui_asset" "$work/$installed"'
check 'the release offers the new AppImage from this PC' \
    'grep -qF "\"browser_download_url\":\"http://127.0.0.1:4321/$ui_asset\",\"size\":$(stat -c %s "$folder/served/$ui_asset")" "$folder/release.json"'

: >"$folder/server.log"
check 'an installation nothing updated fails' '! ui_check "$folder" "$installed" >/dev/null'
echo "127.0.0.1 - - \"GET /$ui_asset HTTP/1.1\" 200 -" >"$folder/server.log"
cp "$folder/served/$ui_asset" "$folder/app/$installed"
check 'an updated installation passes' 'ui_check "$folder" "$installed" >/dev/null'
touch "$folder/app/.$installed.trg-update.pending"
check 'a journal left behind fails' '! ui_check "$folder" "$installed" >/dev/null'
rm -- "$folder/app/.$installed.trg-update.pending"
echo changed >"$folder/app/user/savedata/1/CUSA14836/SAVE0.DAT"
check 'changed save data fails' '! ui_check "$folder" "$installed" >/dev/null'

CFB_UI_RUN=$folder sleep 20 &
marked=$!
for ((attempt = 0; attempt < 50; attempt++)); do
    [[ -n $(ui_pids "$folder") ]] && break
    sleep 0.1
done
check "only this run's processes are found" '[[ $(ui_pids "$folder") == "$marked" ]]'
kill "$marked"

check 'the parent folder is never removed' '! ui_remove_folder "$work/temp" "$work" && [[ -d $work/temp ]]'
ln -s "$folder" "$work/temp/cfb-updater-ui-linklink"
check 'a link is never removed through' '! ui_remove_folder "$work/temp/cfb-updater-ui-linklink" "$work/temp" && [[ -d $folder ]]'
check 'its own folder is removed' 'ui_remove_folder "$folder" "$work/temp" && [[ ! -e $folder ]]'

echo "linux updater UI script: $checks checks, $failures failures"
[[ $failures == 0 ]]
