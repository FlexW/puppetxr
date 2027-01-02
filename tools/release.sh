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
#
# tools/release.sh --winget <version>
# Once that release is published: writes the manifests of the winget package FlexW.PuppetXR and
# opens a pull request with them at microsoft/winget-pkgs, from the fork of the account gh is
# logged in to.

set -euo pipefail

aur=0
winget=0
if [[ "${1:-}" == --aur ]]
then
    aur=1
    shift
elif [[ "${1:-}" == --winget ]]
then
    winget=1
    shift
fi
if [[ $# -ne 1 || ! "$1" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]
then
    echo "usage: $0 [--aur|--winget] <major.minor.patch>" >&2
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
# winget
#

# write_winget_manifests <directory> <sha256> <release date>
write_winget_manifests()
{
    local id=FlexW.PuppetXR
    local url=https://github.com/FlexW/puppetxr
    local schema=1.10.0

    mkdir -p "$1"
    cat > "$1/$id.yaml" << EOF
# yaml-language-server: \$schema=https://aka.ms/winget-manifest.version.$schema.schema.json
PackageIdentifier: $id
PackageVersion: $version
DefaultLocale: en-US
ManifestType: version
ManifestVersion: $schema
EOF
    cat > "$1/$id.installer.yaml" << EOF
# yaml-language-server: \$schema=https://aka.ms/winget-manifest.installer.$schema.schema.json
PackageIdentifier: $id
PackageVersion: $version
Platform:
- Windows.Desktop
MinimumOSVersion: 10.0.17763.0
InstallerType: zip
NestedInstallerType: portable
NestedInstallerFiles:
- RelativeFilePath: puppetxr-windows-x64\\bin\\puppetxrctl.exe
  PortableCommandAlias: puppetxrctl
ReleaseDate: $3
Installers:
- Architecture: x64
  InstallerUrl: $url/releases/download/$tag/puppetxr-$version-windows-x64.zip
  InstallerSha256: $(tr a-f A-F <<< "$2")
ManifestType: installer
ManifestVersion: $schema
EOF
    cat > "$1/$id.locale.en-US.yaml" << EOF
# yaml-language-server: \$schema=https://aka.ms/winget-manifest.defaultLocale.$schema.schema.json
PackageIdentifier: $id
PackageVersion: $version
PackageLocale: en-US
Publisher: Felix Weilbach
PublisherUrl: https://github.com/FlexW
PublisherSupportUrl: $url/issues
PackageName: PuppetXR
PackageUrl: $url
License: MIT
LicenseUrl: $url/blob/$tag/LICENSE
ShortDescription: OpenXR simulator runtime that runs unmodified OpenXR apps without a headset
Description: |-
  PuppetXR is an OpenXR runtime that simulates a headset and two controllers, driven by keyboard
  and mouse or by scripts. It shows the app in a mirror window or runs headless, and records and
  replays sessions for bug reports and end-to-end tests.
Moniker: puppetxr
Tags:
- openxr
- simulator
- testing
- virtual-reality
- vr
- xr
ReleaseNotesUrl: $url/releases/tag/$tag
InstallationNotes: |-
  Run "puppetxrctl runtime activate" from an administrator prompt to make PuppetXR the OpenXR runtime of every app, and "puppetxrctl runtime deactivate" to undo it, also before uninstalling.
  For a single app set XR_RUNTIME_JSON to what "puppetxrctl runtime path" prints.
ManifestType: defaultLocale
ManifestVersion: $schema
EOF
}

update_winget()
{
    local upstream=microsoft/winget-pkgs
    local path=manifests/f/FlexW/PuppetXR
    local zip=puppetxr-$version-windows-x64.zip
    local branch=FlexW.PuppetXR-$version
    local title="New version: FlexW.PuppetXR version $version"
    local url=https://github.com/FlexW/puppetxr/releases/download/$tag
    local fields=()
    local sum
    local released
    local login
    local base
    local tree
    local commit
    local file
    local blob
    local answer

    command -v gh > /dev/null || fail "no gh: the pull request is opened with the GitHub CLI"
    command -v unzip > /dev/null || fail "no unzip"
    login=$(gh api user --jq .login) || fail "gh is not logged in"
    work=$(mktemp -d)
    # Out of it first: Windows does not delete the current directory
    trap 'cd / && rm -rf "$work"' EXIT

    # A draft's files are not public, so this also checks that the release is published
    curl -fsSL -o "$work/SHA256SUMS" "$url/SHA256SUMS" || fail "no published release $tag"
    curl -fsSL -o "$work/$zip" "$url/$zip" || fail "no $zip in release $tag"
    sum=$(awk -v f="$zip" '$2 == f { print $1 }' "$work/SHA256SUMS")
    [[ "$sum" =~ ^[0-9a-f]{64}$ ]] || fail "no checksum of $zip in SHA256SUMS"
    [[ "$( (sha256sum "$work/$zip" 2> /dev/null || shasum -a 256 "$work/$zip") | cut -d ' ' -f 1)" == "$sum" ]] || fail "$zip does not match SHA256SUMS"
    unzip -l "$work/$zip" > "$work/list"
    grep -q ' puppetxr-windows-x64/bin/puppetxrctl.exe$' "$work/list" || fail "$zip has its files in a folder with the version, which an upgrade would break: release a newer version"
    released=$(gh release view "$tag" --repo FlexW/puppetxr --json publishedAt --jq '.publishedAt[:10]')

    if gh api "repos/$upstream/contents/$path/$version" > /dev/null 2>&1
    then
        echo "winget already has $version"
        return 0
    fi
    gh api "repos/$upstream/contents/$path" > /dev/null 2>&1 || title="New package: FlexW.PuppetXR version $version"

    write_winget_manifests "$work/manifests" "$sum" "$released"
    cat "$work"/manifests/*.yaml
    if command -v winget > /dev/null
    then
        winget validate --manifest "$(cygpath -w "$work/manifests")" || fail "winget rejects the manifests"
    fi
    read -r -p "Open the pull request \"$title\" at $upstream as $login? [y/N] " answer
    [[ "$answer" == y || "$answer" == Y ]] || fail "aborted"

    # Through the API: a clone of winget-pkgs is gigabytes
    gh repo view "$login/winget-pkgs" > /dev/null 2>&1 || gh repo fork "$upstream" --clone=false
    gh repo sync "$login/winget-pkgs" --source "$upstream" --branch master
    base=$(gh api "repos/$login/winget-pkgs/git/ref/heads/master" --jq .object.sha)
    # Relative paths: Git Bash does not translate a /tmp path behind the @ for gh, a Windows program
    cd "$work/manifests"
    for file in *.yaml
    do
        # Not the content in the tree: gh takes all -f before any -F and would put it in entries of its own
        blob=$(gh api "repos/$login/winget-pkgs/git/blobs" -F "content=@$file" --jq .sha)
        fields+=(-f "tree[][path]=$path/$version/$file" -f "tree[][mode]=100644" -f "tree[][type]=blob" -f "tree[][sha]=$blob")
    done
    tree=$(gh api "repos/$login/winget-pkgs/git/commits/$base" --jq .tree.sha)
    tree=$(gh api "repos/$login/winget-pkgs/git/trees" -f "base_tree=$tree" "${fields[@]}" --jq .sha)
    commit=$(gh api "repos/$login/winget-pkgs/git/commits" -f "message=$title" -f "tree=$tree" -f "parents[]=$base" --jq .sha)
    gh api "repos/$login/winget-pkgs/git/refs" -f "ref=refs/heads/$branch" -f "sha=$commit" > /dev/null || fail "branch $branch exists in $login/winget-pkgs; delete it to try again"
    gh pr create --repo "$upstream" --base master --head "$login:$branch" --title "$title" --body "Release notes: https://github.com/FlexW/puppetxr/releases/tag/$tag"
}

if [[ $winget -eq 1 ]]
then
    update_winget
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

echo "Pushed $tag; the release workflow drafts the GitHub release, publish it after checking it, then run $0 --aur $version on Arch Linux and $0 --winget $version."
