#!/usr/bin/env bash
# Headless tests of tools/build-ffmpeg-linux.sh: the real script against a stand-in FFmpeg in a temporary folder. Only
# configure and the installed files are faked; nothing is compiled or downloaded.
set -uo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
sandbox=$(mktemp -d "${TMPDIR:-/tmp}/cfb ffmpeg.XXXXXX")
trap 'rm -rf -- "$sandbox"' EXIT
checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$2"; then
        failures=$((failures + 1))
        echo "FAIL: $1"
    fi
}

project=$sandbox/project
prefix=$project/cache/linux
work=$project/cache/work
script=$project/tools/build-ffmpeg-linux.sh
mkdir -p "$project/tools" "$project/gpu" "$work" "$sandbox/src/ffmpeg/"
cp "$repo/tools/build-ffmpeg-linux.sh" "$script"
cat >"$sandbox/src/ffmpeg/configure" <<'EOF'
#!/bin/sh
echo "License: LGPL version 2.1 or later"
echo '#define HAVE_X86ASM 1' >config.h
printf 'all:\n\t@true\ninstall:\n\tbash src/install.sh "$(DESTDIR)/ffmpeg"\n' >Makefile
EOF
cat >"$sandbox/src/ffmpeg/install.sh" <<'EOF'
set -e
mkdir -p "$1/lib/pkgconfig"
for item in avcodec:62 avutil:60 swscale:9; do
    name=${item%:*} major=${item#*:}
    echo "LGPL version 2.1 or later" >"$1/lib/lib$name.so.$major.0.0"
    ln -sf "lib$name.so.$major.0.0" "$1/lib/lib$name.so.$major"
    ln -sf "lib$name.so.$major" "$1/lib/lib$name.so"
    echo 'prefix=/ffmpeg' >"$1/lib/pkgconfig/lib$name.pc"
    mkdir -p "$1/include/lib$name"
    : >"$1/include/lib$name/$name.h"
done
EOF
chmod +x "$sandbox/src/ffmpeg/configure"
echo license >"$sandbox/src/ffmpeg/LICENSE.md"
echo lgpl >"$sandbox/src/ffmpeg/COPYING.LGPLv2.1"
tar -cJf "$work/ffmpeg-9.9.9.tar.xz" -C "$sandbox/src" ffmpeg
printf 'version 9.9.9\nurl https://example.invalid/ffmpeg.tar.xz\nsha256 %s\nconfigure --disable-everything\nlinux --enable-pthreads\n' \
    "$(sha256sum <"$work/ffmpeg-9.9.9.tar.xz" | cut -d' ' -f1)" >"$project/gpu/ffmpeg.txt"

# The tools the script asks for; only make runs, on the stand-in's own Makefile.
mkdir -p "$sandbox/bin"
for tool in nasm clang; do printf '#!/bin/sh\nexit 0\n' >"$sandbox/bin/$tool"; chmod +x "$sandbox/bin/$tool"; done
export PATH=$sandbox/bin:$PATH CC=clang

run() { timeout 60 bash "$script" "$@" >"$sandbox/out.log" 2>&1; }

run --check "$prefix"; rc=$?
check "an empty prefix is not current" '[[ $rc != 0 && ! -e $prefix ]]'
run "$prefix" "$work"; rc=$?
check "three libraries with their links build and publish" '[[ $rc == 0 ]]'
check "the prefix holds libraries, links, licences and manifest" \
    '[[ -L $prefix/lib/libavcodec.so && -f $prefix/share/licenses/ffmpeg/BUILD.txt && $(wc -l <"$prefix/share/licenses/ffmpeg/cfb-libs.sha256") == 3 ]]'
check "pkg-config files name the published prefix" 'grep -qxF "prefix=$prefix" "$prefix/lib/pkgconfig/libavcodec.pc"'
check "no staging is left" '! compgen -G "$work/stage.*" >/dev/null'
run --check "$prefix"; rc=$?
check "a finished prefix is current" '[[ $rc == 0 ]]'
echo changed >>"$prefix/lib/libavutil.so.60.0.0"
run --check "$prefix"; rc=$?
check "a modified library is stale" '[[ $rc != 0 ]]'
run "$prefix" "$work"; rc=$?
check "a stale prefix is rebuilt" '[[ $rc == 0 ]] && grep -q "installed in" "$sandbox/out.log"'
printf '\n# changed\n' >>"$project/gpu/ffmpeg.txt"
run --check "$prefix"; rc=$?
check "another pin is stale" '[[ $rc != 0 ]]'
mkdir -p "$sandbox/foreign" && : >"$sandbox/foreign/keep"
run "$sandbox/foreign" "$work"; rc=$?
check "a folder with other files is refused and kept" '[[ $rc != 0 && -f $sandbox/foreign/keep ]]'

# Tampered download and curl TLS/protocol flags.
cat >"$sandbox/bin/curl" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$*" >"${CFB_FFMPEG_CURL_ARGS:?}"
out=
while (($#)); do
    if [[ $1 == -o ]]; then out=$2; shift; fi
    shift
done
printf 'tampered-tarball' >"$out"
EOF
chmod +x "$sandbox/bin/curl"
rm -f "$work/ffmpeg-9.9.9.tar.xz"
CFB_FFMPEG_CURL_ARGS="$sandbox/curl-args.txt" run "$sandbox/bad-prefix" "$work"; rc=$?
check "a tampered FFmpeg download is refused and leaves no tarball" \
    '[[ $rc != 0 && ! -e $work/ffmpeg-9.9.9.tar.xz && ! -e $work/ffmpeg-9.9.9.tar.xz.part ]]'
check "FFmpeg download enforces HTTPS and TLS 1.2 on curl" \
    'grep -q -- "--proto =https" "$sandbox/curl-args.txt" && grep -q -- "--tlsv1.2" "$sandbox/curl-args.txt"'

echo "linux ffmpeg: $checks checks, $failures failures"
[[ $failures == 0 ]]
