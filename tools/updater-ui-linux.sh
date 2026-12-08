#!/usr/bin/env bash
# tools\test.ps1 -Linux -UpdaterUI: a manual look at the self-update of a COPY of the release AppImage in a throwaway
# folder, with a synthetic release served on 127.0.0.1. It opens the launcher, so only a person runs it.
#   updater-ui-linux.sh CFB_UPDATER_UI APPIMAGE
set -euo pipefail

ui_version=0.1.1
ui_prefix=cfb-updater-ui-
ui_minutes=30
ui_asset=CatherineFullBodyPC-v$ui_version-x86_64.AppImage

ui_die() { echo "ERROR: $*" >&2; exit 1; }
ui_sha() { sha256sum -- "$1" | cut -d' ' -f1; }

ui_new_folder() { # repository
    local parent repository
    parent=$(realpath -e -- "${TMPDIR:-/tmp}") || return 1
    repository=$(realpath -e -- "$1") || return 1
    [[ $parent/ != "$repository"/* && $parent/ != */.git/* && $parent/ != */.claude/* ]] || return 1
    mktemp -d "$parent/${ui_prefix}XXXXXXXX"
}

# Removes only a folder ui_new_folder made directly in $2, and never through a link.
ui_remove_folder() { # folder parent
    local folder parent
    [[ -n ${1:-} && ! -L $1 && -d $1 ]] || return 1
    folder=$(realpath -e -- "$1") || return 1
    parent=$(realpath -e -- "$2") || return 1
    [[ ${folder%/*} == "$parent" && ${folder##*/} == "$ui_prefix"???????? ]] || return 1
    rm -rf --one-file-system -- "$folder"
}

# program/ is the test launcher, app/ the installed AppImage with the player's data beside it, served/ the release.
ui_prepare() { # folder test-launcher appimage repository
    local folder=$1 name=${3##*/} file
    mkdir -p "$folder"/{program/assets/launcher,app/user/savedata/1/CUSA14836,app/user/trophy/updater-ui} \
        "$folder"/{app/game,app/logs,served,temp}
    cp -- "$2" "$folder/program/cfb-updater-ui"
    cp -- "$4"/assets/launcher/header-art.png "$4"/assets/launcher/sponsor-heart.png "$folder/program/assets/launcher/"
    echo 'Prepared by tools/updater-ui-linux.sh.' >"$folder/program/updater-ui-test.txt"
    cp -- "$3" "$folder/app/$name"
    for file in user/savedata/1/CUSA14836/SAVE0.DAT user/trophy/updater-ui/keep.bin game/updater-ui-player-file.bin \
        logs/updater-ui-older.log; do
        echo "synthetic player data: $file" >"$folder/app/$file"
        (cd "$folder/app" && sha256sum -- "$file") >>"$folder/player.sha256"
    done
    printf '%s\n' "# Updater UI test: the player's settings" 'updater_ui_test = keep' >"$folder/app/user/cfb.ini"
    chmod 755 "$folder/program/cfb-updater-ui" "$folder/app/$name"
    # Bytes after the AppImage's filesystem are ignored, so the updated file runs and differs from the installed one.
    cp -- "$3" "$folder/served/$ui_asset"
    printf '\0updater ui %s' "$ui_version" >>"$folder/served/$ui_asset"
    echo '<!doctype html><title>Synthetic release notes</title><p>Nothing here was published.</p>' >"$folder/served/notes.html"
}

ui_release_json() { # folder base-url
    printf '{"tag_name":"v%s","draft":false,"prerelease":false,"html_url":"%s/notes.html","assets":[{"name":"%s","browser_download_url":"%s/%s","size":%s}]}\n' \
        "$ui_version" "$2" "$ui_asset" "$2" "$ui_asset" "$(stat -c %s -- "$1/served/$ui_asset")" >"$1/release.json"
}

# Prints every check; false when one failed.
ui_check() { # folder installed-name
    local folder=$1 installed=$2 failed=0
    report() { if eval "$2" >/dev/null 2>&1; then echo "  OK   $1"; else echo "  FAIL $1"; failed=1; fi; }
    report 'package downloaded from the local server' 'grep -qF "GET /$ui_asset " "$folder/server.log"'
    report 'the installed file is the new AppImage' '[[ $(ui_sha "$folder/app/$installed") == "$(ui_sha "$folder/served/$ui_asset")" ]]'
    report 'its permissions are kept' '[[ -x $folder/app/$installed ]]'
    report 'no swap, backup or journal file is left' '[[ -z $(find "$folder/app" -maxdepth 1 -name ".*trg-update*") ]]'
    report 'save data, trophies, game folder and earlier log unchanged' '(cd "$folder/app" && sha256sum -c --quiet ../player.sha256)'
    report "player's settings kept" 'grep -qxF "updater_ui_test = keep" "$folder/app/user/cfb.ini"'
    return "$failed"
}

# This run's processes, told apart by the marker they inherit through the restart.
ui_pids() { # folder
    local environment
    for environment in /proc/[0-9]*/environ; do
        if grep -qzxF -- "CFB_UI_RUN=$1" "$environment" 2>/dev/null; then echo "${environment//[!0-9]/}"; fi
    done
}

ui_main() {
    (($# == 2)) || ui_die 'usage: updater-ui-linux.sh CFB_UPDATER_UI APPIMAGE'
    local program=$1 appimage=$2 root folder parent server port='' name idle=0 deadline current variable passed=0
    root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
    [[ -x $program ]] || ui_die "Missing test launcher: $program"
    [[ -f $appimage ]] || ui_die "Missing $appimage: build it first with tools/package-release-linux.sh --skip-tests"
    [[ -n ${DISPLAY:-}${WAYLAND_DISPLAY:-} ]] || ui_die 'No display: this test opens the launcher.'
    command -v python3 >/dev/null || ui_die 'python3 is needed for the local server.'
    current=$(sed -n 's/^set(CFB_PORT_VERSION "\([0-9.]*\)").*/\1/p' "$root/CMakeLists.txt")
    [[ -n $current ]] || ui_die 'CMakeLists.txt has no CFB_PORT_VERSION.'
    name=${appimage##*/}
    folder=$(ui_new_folder "$root") || ui_die "Unsafe temporary folder '${TMPDIR:-/tmp}'."
    parent=${folder%/*}
    ui_prepare "$folder" "$program" "$appimage" "$root"

    python3 -I -u -m http.server 0 --bind 127.0.0.1 --directory "$folder/served" >"$folder/server.log" 2>&1 &
    server=$!
    trap 'kill "$server" 2>/dev/null || true; for pid in $(ui_pids "$folder"); do kill "$pid" 2>/dev/null || true; done' EXIT
    for ((deadline = SECONDS + 10; SECONDS < deadline; )); do
        port=$(sed -n 's/^Serving HTTP on 127\.0\.0\.1 port \([0-9]*\).*/\1/p' "$folder/server.log")
        [[ -n $port ]] && break
        sleep 0.2
    done
    [[ -n $port ]] || ui_die "The local server did not start; see $folder/server.log"
    ui_release_json "$folder" "http://127.0.0.1:$port"

    printf '\nMANUAL UPDATER TEST\n  Throwaway installation: %s\n' "$folder/app"
    printf '  In the launcher that opens now, check:\n'
    printf '    1. the banner: Update available, Version %s\n' "$ui_version"
    printf '    2. UPDATE NOW: the download progress and the verification (both can be very brief)\n'
    printf '    3. RESTART TO UPDATE: the launcher closes and the AppImage opens by itself\n'
    printf '    4. close the reopened launcher: the results are printed here a few seconds later\n'
    printf '  The reopened launcher still shows v%s: the synthetic release reuses the same build.\n' "$current"
    printf '  Do not use Play, Online or Bug Report in this test.\n\n'

    # The launcher gets no CFB_ variable of this shell (it could point at the real game) and its own TMPDIR.
    for variable in $(compgen -e); do [[ $variable != CFB_* ]] || unset "$variable"; done
    unset APPDIR ARGV0 OWD
    (cd "$folder/program" && exec env CFB_UI_RUN="$folder" CFB_UPDATE_TEST=1 CFB_UPDATE_TEST_CURRENT_VERSION="$current" \
        CFB_UPDATE_TEST_RELEASE_JSON="$folder/release.json" \
        CFB_UPDATE_TEST_ASSET_SHA256="$(ui_sha "$folder/served/$ui_asset")" APPIMAGE="$folder/app/$name" \
        TMPDIR="$folder/temp" ./cfb-updater-ui --launcher >"$folder/launcher.log" 2>&1) &

    deadline=$((SECONDS + ui_minutes * 60))
    while ((idle < 5)); do
        ((SECONDS < deadline)) || { echo "The launcher was still open after $ui_minutes minutes."; break; }
        sleep 1
        if [[ -n $(ui_pids "$folder") ]]; then idle=0; else idle=$((idle + 1)); fi
    done

    echo
    if ui_check "$folder" "$name" && ((idle >= 5)); then passed=1; fi
    if ((passed)) && ui_remove_folder "$folder" "$parent"; then
        printf '\nUPDATER UI TEST: AUTOMATIC CHECKS PASSED\n'
        return 0
    fi
    printf '\n  The test folder was kept for inspection: %s\nUPDATER UI TEST: FAILED\n' "$folder"
    return 1
}

if [[ ${BASH_SOURCE[0]} == "$0" ]]; then ui_main "$@"; fi
