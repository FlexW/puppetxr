#!/usr/bin/env bash
# tools/release.sh <version>
# Starts a release (docs/building.md, Releasing) from Linux or macOS: on an up to date, clean
# main, sets the CMake project version, turns the Unreleased section of CHANGELOG.md into
# <version> with today's date, commits "release <version>", tags v<version> and pushes both.
# The tag starts .github/workflows/release.yml, which drafts the GitHub release.
#
# tools/release.sh --aur <version>
# Once that release is published, on Arch Linux: sets the version and checksums of the AUR
# packages puppetxr and puppetxr-bin, builds both and pushes them. puppetxr-git takes its
# version from the main branch when it is built and needs no update.

set -euo pipefail

aur=0
if [[ "${1:-}" == --aur ]]
then
    aur=1
    shift
fi
if [[ $# -ne 1 || ! "$1" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
then
    echo "usage: $0 [--aur] <major.minor.patch>" >&2
    exit 2
fi
version=$1
tag=v$version

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"

fail()
{
    echo "error: $*" >&2
    exit 1
}

#
# AUR
#

# update_aur_package <package> <release file>: in the current directory, clones the package into
# <package>/ and builds the new version in build-<package>/
update_aur_package()
{
    local package=$1
    local file=$2
    local sum
    local current

    sum=$(awk -v f="$file" '$2 == f { print $1 }' SHA256SUMS)
    [[ "$sum" =~ ^[0-9a-f]{64}$ ]] || fail "no checksum of $file in SHA256SUMS"
    current=$(sed -n 's/^pkgver=//p' "$package/PKGBUILD")
    [[ "$(printf '%s\n%s\n' "$current" "$version" | sort -V | head -n 1)" == "$current" ]] || fail "$package is at $current, newer than $version"
    # A package already at the version keeps its pkgrel, which a packaging fix may have raised
    [[ "$current" != "$version" ]] || return 0

    sed -i "s/^pkgver=.*/pkgver=$version/; s/^pkgrel=.*/pkgrel=1/; s/^sha256sums=.*/sha256sums=('$sum')/" "$package/PKGBUILD"
    (cd "$package" && makepkg --printsrcinfo > .SRCINFO)
    cp -r "$package" "build-$package"
    (cd "build-$package" && makepkg --noconfirm > ../"$package.log" 2>&1) || { tail -n 30 "$package.log" >&2; fail "$package does not build"; }
}

update_aur()
{
    local packages=(puppetxr puppetxr-bin)
    local files=("puppetxr-$version-src.tar.gz" "puppetxr-$version-linux-x86_64.tar.gz")
    local changed=()
    local pids=()
    local package
    local i

    command -v makepkg > /dev/null || fail "no makepkg: the AUR packages are built on Arch Linux"
    # Not /tmp: on Arch it is a tmpfs of half the RAM, too small for the LTO link of puppetxr
    cache=${XDG_CACHE_HOME:-$HOME/.cache}
    mkdir -p "$cache"
    work=$(mktemp -d "$cache/puppetxr-aur.XXXXXX")
    trap 'rm -rf "$work"' EXIT
    cd "$work"

    # A draft's files are not public, so this also checks that the release is published
    curl -fsSL -o SHA256SUMS "https://github.com/FlexW/puppetxr/releases/download/$tag/SHA256SUMS" || fail "no published release $tag"

    for package in "${packages[@]}"
    do
        git clone --quiet "ssh://aur@aur.archlinux.org/$package.git" "$package"
    done
    echo "Building ${packages[*]} $version"
    for i in "${!packages[@]}"
    do
        update_aur_package "${packages[i]}" "${files[i]}" &
        pids+=($!)
    done
    for i in "${!pids[@]}"
    do
        wait "${pids[i]}" || fail "${packages[i]} not updated, nothing pushed"
    done

    for package in "${packages[@]}"
    do
        if [[ -z "$(git -C "$package" status --porcelain)" ]]
        then
            echo "$package is already at $version"
            continue
        fi
        git -C "$package" --no-pager diff
        changed+=("$package")
    done
    [[ ${#changed[@]} -gt 0 ]] || return 0

    read -r -p "Push ${changed[*]} $version to the AUR? [y/N] " answer
    [[ "$answer" == y || "$answer" == Y ]] || fail "aborted"
    for package in "${changed[@]}"
    do
        # The AUR history is public: keep the packager's identity, not the one of this checkout
        git -C "$package" -c user.name="$(git -C "$package" log -1 --format=%an)" -c user.email="$(git -C "$package" log -1 --format=%ae)" commit --quiet -m "update to $version" -- PKGBUILD .SRCINFO
        git -C "$package" push --quiet origin HEAD:master
        echo "Pushed $package $version"
    done
}

if [[ $aur -eq 1 ]]
then
    update_aur
    exit 0
fi

#
# Checks
#

[[ "$(git rev-parse --abbrev-ref HEAD)" == main ]] || fail "not on main"
[[ -z "$(git status --porcelain --untracked-files=no)" ]] || fail "uncommitted changes"
git fetch --quiet --tags origin main
[[ "$(git rev-parse HEAD)" == "$(git rev-parse origin/main)" ]] || fail "main differs from origin/main"
! git rev-parse --quiet --verify "refs/tags/$tag" > /dev/null || fail "tag $tag exists"

current=$(sed -n 's/^project(puppetxr VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
[[ -n "$current" ]] || fail "no project version in CMakeLists.txt"
if [[ "$(printf '%s\n%s\n' "$current" "$version" | sort -V | head -n 1)" != "$current" ]]
then
    fail "$version is older than the current version $current"
fi

grep -q '^## Unreleased$' CHANGELOG.md || fail "no '## Unreleased' heading in CHANGELOG.md"
notes=$(awk '/^## Unreleased$/ { f = 1; next } f && /^## / { exit } f' CHANGELOG.md)
grep -q '[^[:space:]]' <<< "$notes" || fail "nothing under '## Unreleased' in CHANGELOG.md"

#
# Confirm
#

last=$(git describe --tags --abbrev=0 --match 'v*' 2> /dev/null || true)
echo "Commits since ${last:-the start}:"
git log --oneline --no-decorate ${last:+"$last.."}HEAD
echo
echo "Release notes of $tag:"
echo "$notes"
echo
read -r -p "Release $version and push $tag? [y/N] " answer
[[ "$answer" == y || "$answer" == Y ]] || fail "aborted"

#
# Release
#

# perl, not sed -i: BSD sed on macOS takes -i's argument as a backup suffix and has no \n
perl -pi -e "s/^project\\(puppetxr VERSION \\Q$current\\E /project(puppetxr VERSION $version /" CMakeLists.txt
perl -pi -e "s/^## Unreleased\$/## Unreleased\n\n## $version - $(date -u +%Y-%m-%d)/" CHANGELOG.md
git add CMakeLists.txt CHANGELOG.md
git commit --quiet -m "release $version"
git tag -a "$tag" -m "puppetxr $version"
git push --atomic origin main "$tag"

echo "Pushed $tag; the release workflow drafts the GitHub release, publish it after checking it, then run $0 --aur $version on Arch Linux."
