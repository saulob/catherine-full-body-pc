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
cp "$repo/packaging/licenses/THIRD-PARTY-LICENSES-LINUX.txt" "$shipped/$license_dir/THIRD-PARTY-LICENSES-LINUX.txt"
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

# Integrity checks: tampered downloads, bad hashes, unexpected files/dependencies, missing libs, wrong runtime, divergence.
fake_bin=$work/fake-bin
mkdir -p "$fake_bin" "$work/dl-cache"
cat >"$fake_bin/curl" <<'EOF'
#!/usr/bin/env bash
if [[ -n ${CFB_FAKE_CURL_ARGS:-} ]]; then printf '%s\n' "$*" >"$CFB_FAKE_CURL_ARGS"; fi
out=
while (($#)); do
    if [[ $1 == -o ]]; then out=$2; shift; fi
    shift
done
printf '%s' "${CFB_FAKE_CURL_BODY:-tampered-bytes}" >"$out"
EOF
chmod 755 "$fake_bin/curl"

good_body='pinned-input-ok'
good_sha=$(printf '%s' "$good_body" | sha256sum | cut -d' ' -f1)
bad_target=$work/pinned-bad
check 'a tampered download is refused by pinned_input' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/dl-cache" UB_RUNTIME_STORE="" XDG_CACHE_HOME="$work/empty-cache" CFB_FAKE_CURL_BODY="evil-bytes" pinned_input "$bad_target" "$good_sha" "https://example.invalid/tool" >/dev/null 2>&1) && [[ ! -e $bad_target && ! -e $bad_target.part && ! -e $work/dl-cache/$good_sha ]]'
check 'pinned_input refuses a non-HTTPS URL' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/dl-cache" UB_RUNTIME_STORE="" XDG_CACHE_HOME="$work/empty-cache" CFB_FAKE_CURL_BODY="$good_body" pinned_input "$bad_target" "$good_sha" "http://example.invalid/tool" >/dev/null 2>&1) && [[ ! -e $bad_target ]]'
printf 'corrupted-local' >"$bad_target"
check 'a corrupted local file with wrong hash is refused by pinned_input' \
    '! (UB_DL_CACHE="$work/dl-cache" UB_RUNTIME_STORE="" XDG_CACHE_HOME="$work/empty-cache" pinned_input "$bad_target" "$good_sha" >/dev/null 2>&1) && [[ ! -e $bad_target ]]'
good_target=$work/pinned-good
curl_args=$work/curl-args.txt
check 'a valid download matching its SHA-256 is accepted and cached' \
    '(PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/dl-cache" UB_RUNTIME_STORE="" XDG_CACHE_HOME="$work/empty-cache" CFB_FAKE_CURL_BODY="$good_body" CFB_FAKE_CURL_ARGS="$curl_args" pinned_input "$good_target" "$good_sha" "https://example.invalid/tool" >/dev/null 2>&1) && [[ -x $good_target && -f $work/dl-cache/$good_sha ]]'
check 'pinned_input enforces HTTPS and TLS 1.2 flags on curl' \
    'grep -q -- "--proto =https" "$curl_args" && grep -q -- "--tlsv1.2" "$curl_args"'

# build-appimage-runtime.sh download() and build.sh fetch_pinned(): atomic .part, HTTPS-only, symlink refusal.
rt_dl_out=$work/rt-dl-target
check 'build-appimage-runtime.sh download refuses tampered bytes and leaves no target file' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/rt-dl-cache" CFB_FAKE_CURL_BODY="tampered" bash -c '\''set -euo pipefail; eval "$(sed -n "/^fail() /p;/^download() {/,/^}/p" "$1/tools/build-appimage-runtime.sh")"; download "https://example.invalid/a.tar.gz" "$2" "$3"'\'' _ "$repo" "$rt_dl_out" "$good_sha" >/dev/null 2>&1) && [[ ! -e $rt_dl_out ]] && ! compgen -G "$rt_dl_out.part.*" >/dev/null'
check 'build-appimage-runtime.sh download refuses non-HTTPS URL' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/rt-dl-cache" CFB_FAKE_CURL_BODY="$good_body" bash -c '\''set -euo pipefail; eval "$(sed -n "/^fail() /p;/^download() {/,/^}/p" "$1/tools/build-appimage-runtime.sh")"; download "http://example.invalid/a.tar.gz" "$2" "$3"'\'' _ "$repo" "$rt_dl_out" "$good_sha" >/dev/null 2>&1) && [[ ! -e $rt_dl_out ]]'
fp_out=$work/fp-target
check 'build.sh fetch_pinned refuses tampered bytes and leaves no target file' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/fp-dl-cache" CFB_FAKE_CURL_BODY="tampered" bash -c '\''set -euo pipefail; step() { :; }; die() { exit 1; }; eval "$(sed -n "/^fetch_pinned() {/,/^}/p" "$1/tools/build.sh")"; fetch_pinned "https://example.invalid/x.whl" "$2" "$3"'\'' _ "$repo" "$good_sha" "$fp_out" >/dev/null 2>&1) && [[ ! -e $fp_out ]] && ! compgen -G "$fp_out.part.*" >/dev/null'
check 'build.sh fetch_pinned refuses non-HTTPS URL' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/fp-dl-cache" CFB_FAKE_CURL_BODY="$good_body" bash -c '\''set -euo pipefail; step() { :; }; die() { exit 1; }; eval "$(sed -n "/^fetch_pinned() {/,/^}/p" "$1/tools/build.sh")"; fetch_pinned "http://example.invalid/x.whl" "$2" "$3"'\'' _ "$repo" "$good_sha" "$fp_out" >/dev/null 2>&1) && [[ ! -e $fp_out ]]'
mkdir -p "$work/sym-cache"
printf '%s' "$good_body" >"$work/real-cached"
ln -s "$work/real-cached" "$work/sym-cache/$good_sha"
check 'build.sh fetch_pinned ignores a symlinked cache entry' \
    '! (PATH="$fake_bin:$PATH" UB_DL_CACHE="$work/sym-cache" CFB_FAKE_CURL_BODY="wrong" bash -c '\''set -euo pipefail; step() { :; }; die() { exit 1; }; eval "$(sed -n "/^fetch_pinned() {/,/^}/p" "$1/tools/build.sh")"; fetch_pinned "https://example.invalid/x.whl" "$2" "$3"'\'' _ "$repo" "$good_sha" "$fp_out" >/dev/null 2>&1) && [[ ! -e $fp_out ]]'

printf 'wrong-runtime' >"$work/wrong-runtime"
check 'build-appimage-runtime.sh refuses CFB_APPIMAGE_RUNTIME with wrong SHA-256' \
    '! (CFB_APPIMAGE_RUNTIME="$work/wrong-runtime" bash "$repo/tools/build-appimage-runtime.sh" "$work/rt-out" "$work/rt-work" >/dev/null 2>&1) && [[ ! -e $work/rt-out ]]'
check 'build-appimage-runtime.sh --check refuses a file without AppImage type-2 magic' \
    '! bash "$repo/tools/build-appimage-runtime.sh" --check "$work/wrong-runtime" >/dev/null 2>&1'

# Unexpected files, unexpected dependencies, missing libraries, debug sections and RenderDoc/Vulkan layers in AppDir.
unexp=$work/unexp
mkdir -p "$unexp/usr/share" "$unexp/usr/lib/compat" "$unexp/$license_dir"
echo 'unexpected' >"$unexp/usr/share/unexpected.txt"
printf 'MZ\x90\x00' >"$unexp/usr/share/winbin"
printf 'fake-so' >"$unexp/usr/lib/libvulkan.so.1"
printf 'fake-compat' >"$unexp/usr/lib/compat/libfoo.so.1"
printf 'Libraries bundled\n' >"$unexp/$license_dir/SYSTEM-PACKAGES.txt"
sample_so=$(find /usr/lib/x86_64-linux-gnu -maxdepth 1 -type f -name 'libpng16.so.*' -o -name 'libfreetype.so.*' | head -1)
if [[ -n $sample_so ]] && command -v patchelf >/dev/null && command -v objcopy >/dev/null; then
    cp -- "$sample_so" "$unexp/usr/lib/libunlisted.so.1"
    patchelf --remove-rpath "$unexp/usr/lib/libunlisted.so.1"
    patchelf --force-rpath --set-rpath '/tmp/evil' "$unexp/usr/lib/libunlisted.so.1"
    mkdir -p "$unexp/usr/bin"
    cp -- "$(type -P true)" "$unexp/usr/bin/$program"
    chmod 755 "$unexp/usr/bin/$program"
    patchelf --add-needed libcfb_missing_test_999.so "$unexp/usr/bin/$program"
    patchelf --add-needed librenderdoc.so "$unexp/usr/bin/$program"
    printf 'dbg' >"$work/dbg.bin"
    objcopy --add-section .debug_info="$work/dbg.bin" "$unexp/usr/bin/$program"
fi
out=$(checked "$unexp")
check 'an unexpected file outside the AppDir allowlist is refused' '[[ $out == *"unexpected file: usr/share/unexpected.txt"* ]]'
check 'a Windows PE binary is refused in AppDir' '[[ $out == *"Windows program: usr/share/winbin"* ]]'
check 'a bundled host library (libvulkan) is refused' '[[ $out == *"the player'\''s system provides this library: usr/lib/libvulkan.so.1"* ]]'
check 'a non-compat library in usr/lib/compat is refused' '[[ $out == *"unexpected file: usr/lib/compat/libfoo.so.1"* ]]'
if [[ -n $sample_so ]] && command -v patchelf >/dev/null && command -v objcopy >/dev/null; then
    check 'an unlisted bundled library is refused' '[[ $out == *"unlisted bundled library: usr/lib/libunlisted.so.1"* ]]'
    check 'a bundled library without DT_RPATH $ORIGIN is refused' '[[ $out == *"usr/lib/libunlisted.so.1 does not carry DT_RPATH \$ORIGIN alone"* ]]'
    check 'a missing shared library is reported as unresolved' '[[ $out == *"unresolved:"*"libcfb_missing_test_999.so"* ]]'
    check 'a RenderDoc dependency is refused' '[[ $out == *"usr/bin/$program links RenderDoc or a Vulkan layer"* ]]'
    check 'DWARF debug sections in an ELF are refused' '[[ $out == *"debug sections in usr/bin/$program"* ]]'
fi

# AppDir permissions, Linux runtime license notices, .eh_frame and C++ compat provider checks.
perm_dir=$work/perm-dir
mkdir -p "$perm_dir/$doc_dir" "$perm_dir/$license_dir" "$perm_dir/usr/bin" "$perm_dir/usr/lib/compat"
echo 'readme' >"$perm_dir/$doc_dir/README.txt"
chmod 755 "$perm_dir/$doc_dir/README.txt"
echo 'world' >"$perm_dir/$license_dir/LICENSE.txt"
chmod 666 "$perm_dir/$license_dir/LICENSE.txt"
printf 'AppImage runtime: type2-runtime\n' >"$perm_dir/$license_dir/THIRD-PARTY-LICENSES-LINUX.txt"
if command -v objcopy >/dev/null; then
    cp -- "$(type -P true)" "$perm_dir/usr/bin/$program"
    chmod 755 "$perm_dir/usr/bin/$program"
    objcopy --remove-section=.eh_frame "$perm_dir/usr/bin/$program"
fi
out=$(checked "$perm_dir")
check 'world-writable files in AppDir are refused' '[[ $out == *"world-writable entry"*"$license_dir/LICENSE.txt"* ]]'
check 'unexpected executable permission on non-binary AppDir files is refused' '[[ $out == *"unexpected executable permission"*"$doc_dir/README.txt"* ]]'
check 'incomplete THIRD-PARTY-LICENSES-LINUX.txt is refused' '[[ $out == *"THIRD-PARTY-LICENSES-LINUX.txt has no notice for AppImage runtime component libfuse"* ]]'
if command -v objcopy >/dev/null; then
    check 'an executable missing .eh_frame is refused' '[[ $out == *"usr/bin/$program is missing .eh_frame unwind metadata"* ]]'
fi
for rt_comp in type2-runtime libfuse squashfuse Zstandard zlib mimalloc musl libgcc; do
    check "packaging/licenses/THIRD-PARTY-LICENSES-LINUX.txt documents $rt_comp" \
        'grep -qF "AppImage runtime: $rt_comp" "$repo/packaging/licenses/THIRD-PARTY-LICENSES-LINUX.txt"'
done

# C++ compat library provider check: an ELF needing GLIBCXX_3.4.* fails if compat libstdc++ does not provide it.
compat_dir=$work/compat-dir
mkdir -p "$compat_dir/usr/bin" "$compat_dir/usr/lib" "$compat_dir/usr/lib/compat"
fmt_so=$(find /usr/local/lib /usr/lib/x86_64-linux-gnu -maxdepth 1 -type f -name 'libfmt.so.*' 2>/dev/null | head -1)
if [[ -n $fmt_so ]]; then
    cp -- "$fmt_so" "$compat_dir/usr/lib/libfmt.so.9"
    cp -- "$(type -P true)" "$compat_dir/usr/lib/compat/libstdc++.so.6"
    cp -- "$(type -P true)" "$compat_dir/usr/lib/compat/libgcc_s.so.1"
    chmod 644 "$compat_dir/usr/lib/libfmt.so.9" "$compat_dir/usr/lib/compat/libstdc++.so.6" "$compat_dir/usr/lib/compat/libgcc_s.so.1"
    out=$(checked "$compat_dir")
    check 'required GLIBCXX version absent from usr/lib/compat is refused' \
        '[[ $out == *"usr/lib/libfmt.so.9 requires GLIBCXX_"*", not provided by usr/lib/compat"* ]]'
fi

# Static shell-execution regression: launcher/file_browser.cpp and patched trg-launcher must not invoke popen/system.
check 'launcher/file_browser.cpp does not call std::system or popen' \
    '! grep -qE "\b(popen|system)\s*\(" "$repo/launcher/file_browser.cpp"'
if [[ -d $repo/third_party/trg-launcher ]]; then
    trg_copy=$work/trg-patched
    cp -a "$repo/third_party/trg-launcher" "$trg_copy"
    rm -rf "$trg_copy/.git" "$trg_copy/.cfb_commit"
    patch_ok=1
    for p in "$repo"/gpu/patches/trg-launcher/00*.patch; do
        git -C "$trg_copy" apply --ignore-whitespace "$p" >/dev/null 2>&1 || { patch_ok=0; break; }
    done
    check 'trg-launcher patch series applies cleanly including 0027-posix-no-shell.patch' '((patch_ok == 1))'
    check 'patched trg-launcher platform.cpp and download.cpp contain no popen or system calls' \
        '! grep -qE "\b(popen|system)\s*\(" "$trg_copy/src/platform.cpp" "$trg_copy/src/download.cpp"'
fi

# Synthetic static ELF runtime + SquashFS AppImage: embedded runtime verification, staging divergence and .sha256 failure.
if command -v mksquashfs >/dev/null && command -v unsquashfs >/dev/null && command -v objcopy >/dev/null && command -v patchelf >/dev/null; then
    . "$repo/patches/appimage-runtime/baseline.env"
    mark="https://github.com/AppImage/type2-runtime/commit/${RUNTIME_COMMIT:0:7}+extract-fallback"
    syn_rt=$work/syn-runtime
    cp -- "$(type -P true)" "$syn_rt"
    while IFS= read -r need; do
        [[ -n $need ]] && patchelf --remove-needed "$need" "$syn_rt"
    done < <(readelf -d -W "$syn_rt" | awk -F'[][]' '/\(NEEDED\)/{print $2}')
    dd if=/dev/zero bs=16 count=1 of="$work/md5.bin" status=none
    printf '%s\0' "$mark" >"$work/mark.bin"
    objcopy --add-section .digest_md5="$work/md5.bin" --add-section .cfb_mark="$work/mark.bin" "$syn_rt"
    printf 'AI\002' | dd of="$syn_rt" bs=1 seek=8 count=3 conv=notrunc status=none
    chmod 755 "$syn_rt"

    check 'synthetic runtime passes build-appimage-runtime.sh --check' \
        'bash "$repo/tools/build-appimage-runtime.sh" --check "$syn_rt" >/dev/null 2>&1'

    syn_appdir=$work/syn-appdir
    mkdir -p "$syn_appdir/usr/bin"
    echo 'payload-v1' >"$syn_appdir/usr/bin/marker"
    mksquashfs "$syn_appdir" "$work/syn.sqfs" -noappend -quiet >/dev/null

    ver=$(project_version "$repo/CMakeLists.txt")
    syn_img="$work/$(appimage_name "$ver")"
    cat "$syn_rt" "$work/syn.sqfs" >"$syn_img"
    chmod 755 "$syn_img"
    (cd "$work" && sha256sum -- "$(basename -- "$syn_img")" >"$(basename -- "$syn_img").sha256")

    check 'verify_embedded_runtime accepts a matching runtime with filled .digest_md5' \
        '(cp "$syn_img" "$work/md5_filled.AppImage" && sec=$(readelf -S -W "$syn_rt" | awk '\''{for(i=1;i<NF-3;i++)if($i==".digest_md5")print $(i+3)}'\'') && printf "0123456789abcdef" | dd of="$work/md5_filled.AppImage" bs=1 seek=$((16#$sec)) count=16 conv=notrunc status=none && verify_embedded_runtime "$work/md5_filled.AppImage" "$syn_rt" >/dev/null 2>&1)'

    tampered_img="$work/tampered-rt.AppImage"
    cp "$syn_img" "$tampered_img"
    printf 'X' | dd of="$tampered_img" bs=1 seek=16 count=1 conv=notrunc status=none
    check 'verify_embedded_runtime refuses a tampered runtime byte' \
        '! verify_embedded_runtime "$tampered_img" "$syn_rt" >/dev/null 2>&1'

    run_verify_stub() { # image [expected_appdir]
        SYN_RT="$syn_rt" bash -c '
            set -euo pipefail
            . "$1/tools/package-linux.sh"
            pinned_runtime() { cp -- "$SYN_RT" "$1"; }
            check_appdir() { return 0; }
            verify_appimage "$2" "${3:-}"
        ' _ "$repo" "$1" "${2:-}" 2>&1
    }
    check 'verify_appimage passes when runtime, SquashFS, staging and .sha256 match' \
        'run_verify_stub "$syn_img" "$syn_appdir" >/dev/null'

    diverged_dir=$work/diverged-appdir
    cp -a "$syn_appdir" "$diverged_dir"
    echo 'payload-v2' >"$diverged_dir/usr/bin/marker"
    out=$(run_verify_stub "$syn_img" "$diverged_dir" || true)
    check 'verify_appimage refuses staging vs AppImage divergence' \
        '[[ $out == *"the AppImage differs from the staged AppDir"* ]]'

    cp "$syn_img.sha256" "$work/good.sha256"
    printf '%064d  %s\n' 0 "$(basename -- "$syn_img")" >"$syn_img.sha256"
    out=$(run_verify_stub "$syn_img" || true)
    check 'verify_appimage refuses a mismatched .AppImage.sha256' \
        '[[ $out == *"does not match the AppImage"* ]]'

    rm -f "$syn_img.sha256"
    out=$(run_verify_stub "$syn_img" || true)
    check 'verify_appimage refuses a missing .AppImage.sha256' \
        '[[ $out == *"missing $(basename -- "$syn_img").sha256"* ]]'
    mv "$work/good.sha256" "$syn_img.sha256"

    mkdir -p "$work/bad-sqfs"
    bad_sqfs="$work/bad-sqfs/$(appimage_name "$ver")"
    cp "$syn_rt" "$bad_sqfs"
    printf 'not-a-squashfs-filesystem' >>"$bad_sqfs"
    chmod 755 "$bad_sqfs"
    out=$(run_verify_stub "$bad_sqfs" || true)
    check 'verify_appimage refuses a corrupted SquashFS payload' \
        '[[ $out == *"the AppImage could not be read"* ]]'
fi

echo "linux package check: $checks checks, $failures failures"
[[ $failures == 0 ]]
