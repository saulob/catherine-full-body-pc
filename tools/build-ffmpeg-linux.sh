#!/usr/bin/env bash
# Builds the FFmpeg pinned in gpu/ffmpeg.txt into PREFIX on Linux (LGPL, shared); tools/build.sh runs it. Nothing is
# rebuilt while PREFIX holds the unchanged build of the current pin and script.
# Windows has its own script (tools/build-ffmpeg.sh), whose stamp must not change for a Linux fix.
#
#   tools/build-ffmpeg-linux.sh PREFIX WORK      build when PREFIX is not current; WORK keeps the downloaded tarball
#   tools/build-ffmpeg-linux.sh --check PREFIX   fails unless PREFIX holds that build
#
# Exit 3: a build is needed and a tool it needs is missing.
set -euo pipefail
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
die() { echo "ERROR: $*" >&2; exit 1; }
usage='usage: tools/build-ffmpeg-linux.sh PREFIX WORK | --check PREFIX'
check_only=0
if [[ ${1:-} == --check ]]; then
    check_only=1
    shift
fi
prefix=$(realpath -m -- "${1:?$usage}")

pin=$root/gpu/ffmpeg.txt
field() { tr -d '\r' <"$pin" | awk -v key="$1" '$1 == key { $1 = ""; sub(/^ /, ""); print }'; }
version=$(field version) url=$(field url) sha256=$(field sha256)
[[ -n $version && $url == https://* && $sha256 =~ ^[0-9a-f]{64}$ ]] || die "$pin needs version, an https url and sha256"
read -r -a options <<<"$(field configure) $(field linux) --enable-pic"
cc=${CC:-clang}
names=(avcodec avutil swscale)
stamp=$prefix/share/licenses/ffmpeg/cfb-build.stamp
expected=$(cat "$pin" "${BASH_SOURCE[0]}" | sha256sum | cut -d' ' -f1)

prefix_problem() {
    local dir=$1 name
    for name in "${names[@]}"; do
        compgen -G "$dir/lib/lib$name.so.*" >/dev/null || { echo "lib/lib$name.so is missing"; return; }
        [[ -f $dir/lib/pkgconfig/lib$name.pc ]] || { echo "lib$name.pc is missing"; return; }
        [[ -f $dir/include/lib$name/$name.h ]] || { echo "include/lib$name/$name.h is missing"; return; }
    done
    for name in BUILD.txt LICENSE.md COPYING.LGPLv2.1 cfb-libs.sha256; do
        [[ -s $dir/share/licenses/ffmpeg/$name ]] || { echo "share/licenses/ffmpeg/$name is missing"; return; }
    done
    (cd "$dir" && sha256sum -c --status share/licenses/ffmpeg/cfb-libs.sha256 2>/dev/null) ||
        { echo 'a library differs from the one that was built'; return; }
    ! grep -qE -- '--enable-(gpl|nonfree)' "$dir/share/licenses/ffmpeg/BUILD.txt" || echo 'BUILD.txt names a non-LGPL configuration'
}

if [[ -f $stamp && $(<"$stamp") == "$expected" && -z $(prefix_problem "$prefix") ]]; then
    echo "FFmpeg $version is current in $prefix"
    exit 0
fi
((check_only)) && die "$prefix does not hold the FFmpeg $version of gpu/ffmpeg.txt and tools/build-ffmpeg-linux.sh"
work=$(realpath -m -- "${2:?$usage}")

# PREFIX is replaced as a whole: only a folder of an earlier build, or an empty one, may be.
[[ $prefix == /*/* && "$root/" != "$prefix"/* ]] || die "PREFIX must not contain the repository: $prefix"
if [[ -e $prefix && ! -f $stamp ]] && { [[ ! -d $prefix ]] || [[ -n $(ls -A -- "$prefix") ]]; }; then
    die "$prefix holds files tools/build-ffmpeg-linux.sh did not install"
fi
[[ $work == /*/* ]] || die "WORK must be an absolute folder below the root: $work"
missing=()
for tool in "$cc" make nasm curl tar xz sha256sum awk; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
if ((${#missing[@]})); then
    echo "Missing: ${missing[*]} (packaging/linux/ci-deps.sh installs them, docs/LINUX.md)" >&2
    exit 3
fi

mkdir -p -- "$work"
tarball=$work/ffmpeg-$version.tar.xz
if ! echo "$sha256  $tarball" | sha256sum -c --status - 2>/dev/null; then
    echo "Fetching FFmpeg $version"
    rm -f -- "$tarball.part"
    curl -fsSL --proto =https --tlsv1.2 --connect-timeout 30 --max-time 600 --retry 3 -o "$tarball.part" "$url" ||
        { rm -f -- "$tarball.part"; die "download failed: $url"; }
    echo "$sha256  $tarball.part" | sha256sum -c --status - || { rm -f -- "$tarball.part"; die "$url does not match its pinned SHA-256"; }
    mv -f -- "$tarball.part" "$tarball"
fi

stage=$(mktemp -d "$work/stage.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT
mkdir -- "$stage/src"
tar -xJf "$tarball" -C "$stage/src" --strip-components=1
echo "Building FFmpeg $version into $prefix"
# A neutral prefix and the relative source folder keep paths of this machine out of the libraries.
(cd "$stage" && src/configure --prefix=/ffmpeg --cc="$cc" "${options[@]}" >configure.log 2>&1) ||
    { tail -40 "$stage/configure.log" >&2; die 'FFmpeg configure failed'; }
grep -qx 'License: LGPL version 2.1 or later' "$stage/configure.log" || die 'FFmpeg was not configured as LGPL 2.1 or later'
grep -q '^#define HAVE_X86ASM 1' "$stage/config.h" || die 'FFmpeg was configured without its x86 assembly'
(cd "$stage" && make -j"${CFB_JOBS:-4}" >make.log 2>&1) || { tail -40 "$stage/make.log" >&2; die 'FFmpeg build failed'; }
(cd "$stage" && make install DESTDIR="$stage/install" >install.log 2>&1) ||
    { tail -20 "$stage/install.log" >&2; die 'FFmpeg install failed'; }

staged=$stage/install/ffmpeg
sed -i "s|=/ffmpeg|=$prefix|g" "$staged"/lib/pkgconfig/*.pc
built=()
for name in "${names[@]}"; do
    for lib in "$staged/lib/lib$name.so."*; do
        [[ -f $lib && ! -L $lib ]] || continue
        ! grep -aqF -- "$work" "$lib" || die "lib$name.so names the build folder"
        built+=("lib/${lib##*/}")
    done
done
((${#built[@]} == ${#names[@]})) || die "FFmpeg installed ${built[*]:-no libraries}, expected ${names[*]}"
mkdir -p -- "$staged/share/licenses/ffmpeg"
cp -f -- "$stage/src/LICENSE.md" "$stage/src/COPYING.LGPLv2.1" "$staged/share/licenses/ffmpeg/"
printf '%s\n%s\n' "FFmpeg $version, $url (SHA-256 $sha256)" "./configure ${options[*]}" >"$staged/share/licenses/ffmpeg/BUILD.txt"
(cd "$staged" && sha256sum -- "${built[@]}") >"$staged/share/licenses/ffmpeg/cfb-libs.sha256"
problem=$(prefix_problem "$staged")
[[ -z $problem ]] || die "the staged FFmpeg is incomplete: $problem"
printf '%s' "$expected" >"$staged/share/licenses/ffmpeg/cfb-build.stamp"
rm -rf -- "$prefix"
mkdir -p -- "$prefix"
cp -a -- "$staged/." "$prefix/"
echo "FFmpeg $version installed in $prefix"
