# Publishing an AppImage, its .sha256 and its symbols into a dist folder (tools\_release.ps1's counterpart): they are
# written and checked in a staging folder of this run and moved into place only then. Sourced; the caller defines die.

# A folder to publish into: it exists, goes through no link and is no system, home or repository folder. Inside the
# checkout only dist/ and out/ are accepted.
assert_output_dir() { # dir root
    local dir=$1 root=$2 real
    [[ -n $dir ]] || die 'the output folder is empty'
    case /$dir/ in */./* | */../* | */.git/* | */.claude/*) die "refusing the output folder $dir" ;; esac
    [[ -d $dir && ! -L $dir ]] || die "$dir is not a folder"
    real=$(realpath -e -- "$dir")
    [[ $real == "$(realpath -s -- "$dir")" ]] || die "$dir goes through a link"
    case $real/ in
        /var/tmp/* | /var/lib/ubuntu-build/tmp/?* | /var/lib/ubuntu-build/work/?*/?*/?*) ;;
        // | /bin/* | /boot/* | /dev/* | /etc/* | /lib* | /opt/* | /proc/* | /sbin/* | /sys/* | /usr/* | /var/* | /tmp/ | "${HOME:-/home}"/)
            die "refusing the output folder $real" ;;
    esac
    [[ $root/ != "$real"/* ]] || die "refusing the output folder $real: the repository or a folder above it"
    [[ $real/ != "$root"/* || $real/ == "$root"/dist/* || $real/ == "$root"/out/* ]] ||
        die "refusing the output folder $real: inside the repository but not dist/ or out/"
}

# The symbols folder of an earlier packaging holds one file; anything else in it is somebody's.
symbols_replaceable() { # folder
    [[ -e $1 || -L $1 ]] || return 0
    [[ -d $1 && ! -L $1 ]] || return 1
    local entry
    for entry in "$1"/* "$1"/.[!.]* "$1"/..?*; do
        [[ -e $entry || -L $entry ]] || continue
        [[ $entry == "$1/catherine_full_body.debug" && -f $entry && ! -L $entry ]] || return 1
    done
}

new_staging() { # dist
    local staging
    staging=$(mktemp -d "$1/.staging.XXXXXX") || return 1
    echo "$$" >"$staging/owner"
    echo "$staging"
}

# Removes this run's staging folder, unless it still holds a file of the previous release.
remove_staging() { # dist staging
    [[ -d $2 && ! -L $2 ]] || return 0
    case $2 in "$1"/.staging.??????) ;; *) die "not a staging folder: $2" ;; esac
    [[ -f $2/owner && $(<"$2/owner") == "$$" ]] || die "not the staging folder of this run: $2"
    if [[ -d $2/retired && -n $(ls -A -- "$2/retired") ]]; then
        echo "kept: $2 (it holds files of the previous release)" >&2
        return 0
    fi
    rm -rf -- "$2"
}

publish_move() { # source target
    [[ ! -e $2 && ! -L $2 ]] || { echo "refusing to move onto $2" >&2; return 1; }
    mv -T -- "$1" "$2"
}

restore_publication() { # dist staging
    local dist=$1 staging=$2 name item
    name=$(sed -n '1s/^name //p' "$staging/publish")
    [[ $name =~ ^CatherineFullBodyPC-v[0-9]+\.[0-9]+\.[0-9]+-x86_64$ ]] || die "unreadable publish journal in $staging"
    for item in "$name.AppImage.sha256" "$name.AppImage" "$name-symbols"; do
        if [[ -e $dist/$item && ! -e $staging/$item ]] &&
            { ! grep -qxF "had $item" "$staging/publish" || [[ -e $staging/retired/$item ]]; }; then
            publish_move "$dist/$item" "$staging/$item" || return 1
        fi
    done
    for item in "$name-symbols" "$name.AppImage" "$name.AppImage.sha256"; do
        if [[ -e $staging/retired/$item ]]; then
            publish_move "$staging/retired/$item" "$dist/$item" || return 1
        fi
    done
}

# Puts back the previous release of a packaging that was stopped while publishing.
recover_publications() { # dist
    local staging owner
    for staging in "$1"/.staging.??????; do
        [[ -d $staging && ! -L $staging && -f $staging/publish && -f $staging/owner ]] || continue
        ! grep -qx committed "$staging/publish" || continue
        owner=$(<"$staging/owner")
        [[ $owner =~ ^[0-9]+$ ]] || continue
        [[ $owner == "$$" ]] || ! kill -0 "$owner" 2>/dev/null || die "process $owner may still be packaging in $staging"
        restore_publication "$1" "$staging" || die "could not undo the interrupted packaging in $staging"
        echo "an interrupted packaging was undone: $staging" >&2
    done
}

# Moves <name>-symbols, <name>.AppImage and <name>.AppImage.sha256 from the staging folder into dist. The checksum
# leaves first and arrives last, so it never stands beside another AppImage. A failure puts the previous files back.
publish_set() { # dist staging name
    local dist=$1 staging=$2 name=$3 item target
    local items=("$name-symbols" "$name.AppImage" "$name.AppImage.sha256")
    for item in "${items[@]}"; do
        [[ -e $staging/$item && ! -L $staging/$item ]] || die "nothing to publish: $item is missing from the staging folder"
        target=$dist/$item
        [[ ! -L $target ]] || die "$target is a link"
        if [[ $item == *-symbols ]]; then
            symbols_replaceable "$target" || die "$target holds other files; nothing was changed"
        elif [[ -e $target && ! -f $target ]]; then
            die "$target is not a file"
        fi
    done
    mkdir -- "$staging/retired"
    {
        echo "name $name"
        for item in "${items[@]}"; do
            if [[ -e $dist/$item ]]; then echo "had $item"; fi
        done
    } >"$staging/publish"
    local failed=0
    for item in "$name.AppImage.sha256" "$name.AppImage" "$name-symbols"; do
        if ((!failed)) && [[ -e $dist/$item ]]; then
            publish_move "$dist/$item" "$staging/retired/$item" || failed=1
        fi
    done
    for item in "${items[@]}"; do
        if ((!failed)); then
            publish_move "$staging/$item" "$dist/$item" || failed=1
        fi
    done
    if ((failed)); then
        restore_publication "$dist" "$staging" || die "the previous release is in $staging/retired"
        die 'publishing failed; the previous release was kept'
    fi
    echo committed >>"$staging/publish"
    rm -f -- "$staging/retired/$name.AppImage.sha256" "$staging/retired/$name.AppImage" \
        "$staging/retired/$name-symbols/catherine_full_body.debug"
    if [[ -d $staging/retired/$name-symbols ]]; then rmdir -- "$staging/retired/$name-symbols"; fi
}
