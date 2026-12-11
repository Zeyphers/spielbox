#!/bin/sh
# Build the current commit and publish it as the rolling `latest` release:
# the firmware zips for iPod Classic and iPod Video, their symbol maps, and
# the Spielbox Setup installers for macOS, Windows and Linux.
#
# By default, builds locally from a clean `git archive` extracted to a
# space-free directory ($SPIELBOX_RELEASE_DIR or /tmp/spielbox-release), so
# the zips and installers provably match the tag rather than uncommitted files.
# Pass --server user@host (or set SPIELBOX_BUILD_SERVER) to build remotely over
# SSH instead.
#
# Usage: ./release.sh [options]
#
#   --server U@H  build on a remote host over SSH (or set $SPIELBOX_BUILD_SERVER)
#   --root PATH   remote build directory relative to $HOME (default: spielbox-release)
#   -y            don't ask for confirmation before publishing
#   --draft       create the release as a draft
#   --dry-run     build and verify, then stop -- the existing release stands
#   --no-setup    skip building the Spielbox Setup installers

set -eu

SERVER=${SPIELBOX_BUILD_SERVER:-}
REMOTE_ROOT=${SPIELBOX_BUILD_ROOT:-spielbox-release}
LOCAL_ROOT=${SPIELBOX_RELEASE_DIR:-/tmp/spielbox-release}

TARGETS="ipod6g ipodvideo"
RELEASE=latest
SETUP_ASSETS="spielbox-setup-macos.zip spielbox-setup-windows.exe spielbox-setup-linux"

asset_name() {
    case "$1" in
        ipod6g)    echo "spielbox-ipod6g.zip" ;;
        ipodvideo) echo "spielbox-ipodvideo.zip" ;;
    esac
}

map_name() {
    case "$1" in
        ipod6g)    echo "symbols-ipod6g.map" ;;
        ipodvideo) echo "symbols-ipodvideo-5g.map" ;;
    esac
}

target_status() {
    case "$1" in
        ipod6g)    echo "iPod Classic 6G/7G | Tested on real hardware" ;;
        ipodvideo) echo "iPod Video 5G/5.5G | Untested on real hardware (simulator-tested; should work)" ;;
    esac
}

cd "$(dirname "$0")"

die() { echo "release: $*" >&2; exit 1; }
say() { echo; echo "==> $*"; }

run_build() {
    if [ -n "$SERVER" ]; then
        ssh "$SERVER" "$1"
    else
        sh -c "$1"
    fi
}

ASSUME_YES=
DRAFT=
DRY_RUN=
WITH_SETUP=1

while [ $# -gt 0 ]; do
    case "$1" in
        -y|--yes)   ASSUME_YES=1 ;;
        --draft)    DRAFT=--draft ;;
        --dry-run)  DRY_RUN=1 ;;
        --no-setup) WITH_SETUP= ;;
        --server)   [ $# -ge 2 ] || die "--server needs user@host"
                    SERVER=$2; shift ;;
        --root)     [ $# -ge 2 ] || die "--root needs a path"
                    REMOTE_ROOT=$2; shift ;;
        -h|--help)  awk 'NR>1 { if (!/^#/) exit; sub(/^# ?/, ""); print }' "$0"
                    exit 0 ;;
        -*)         die "unknown option '$1'" ;;
        *)          die "unexpected argument '$1' -- always publishes HEAD as '$RELEASE'" ;;
    esac
    shift
done

if [ -z "$SERVER" ] && [ -d "$HOME/rockbox-toolchain/bin" ]; then
    PATH="$HOME/rockbox-toolchain/bin:$PATH"
    export PATH
fi

# ---------------------------------------------------------------- preflight --

say "Checking the tree"

[ -z "$(git status --porcelain)" ] ||
    die "working tree is not clean -- commit or stash first, so the zips match the tag"

sh tools/check-settings-docs.sh ||
    die "settings and their documents disagree -- see the lines above"

UPSTREAM=$(git rev-parse --abbrev-ref '@{u}' 2>/dev/null) ||
    die "this branch has no upstream; push it before releasing"
[ "$(git rev-parse HEAD)" = "$(git rev-parse '@{u}')" ] ||
    die "HEAD differs from $UPSTREAM -- push first, so the tag names a published commit"

SLUG=$(git remote get-url origin | sed -e 's#^.*github\.com[:/]##' -e 's#\.git$##')
case "$SLUG" in
    */*) ;;
    *)   die "can't work out the GitHub repo from origin ($SLUG)" ;;
esac

BRANCH=$(git rev-parse --abbrev-ref HEAD)
SHA=$(git rev-parse HEAD)
COMMIT=$(git rev-parse --short HEAD)

say "Checking build tools"

if [ -n "$SERVER" ]; then
    ssh -o BatchMode=yes -o ConnectTimeout=10 "$SERVER" true 2>/dev/null ||
        die "can't reach $SERVER"
fi

run_build 'command -v arm-elf-eabi-gcc >/dev/null' ||
    die "no arm-elf-eabi-gcc on PATH"
command -v gh >/dev/null ||
    die "gh is not installed"
gh auth status >/dev/null 2>&1 ||
    die "gh is not authenticated (run: gh auth login)"

if [ -n "$WITH_SETUP" ]; then
    run_build 'command -v x86_64-w64-mingw32-gcc >/dev/null' ||
        die "no x86_64-w64-mingw32-gcc -- pass --no-setup to skip the setup app"
    if [ "$(run_build 'uname')" = "Darwin" ]; then
        run_build 'docker info >/dev/null 2>&1' ||
            die "Docker must be running to cross-build spielbox-setup-linux on macOS"
    fi
fi

# ------------------------------------------------------------------- notes --

say "Working out what has changed"

REMOTE_TAG=$(git ls-remote --tags origin "refs/tags/$RELEASE" 2>/dev/null || true)
PREV=$(printf '%s\n' "$REMOTE_TAG" | sed -n 's/^\([0-9a-f]\{7,\}\).*\^{}$/\1/p')
[ -n "$PREV" ] ||
    PREV=$(printf '%s\n' "$REMOTE_TAG" | sed -n 's/^\([0-9a-f]\{7,\}\).*/\1/p')

if [ -n "$PREV" ] && ! git cat-file -e "$PREV^{commit}" 2>/dev/null; then
    echo "  the $RELEASE release names $PREV, which isn't in this checkout --"
    echo "  listing the full history instead"
    PREV=
fi

if [ -n "$PREV" ]; then
    HEADING="Changes since the last release"
    CHANGES=$(git log --no-merges --pretty='- %s' "$PREV..HEAD")
else
    HEADING="Changes"
    CHANGES=$(git log --no-merges --pretty='- %s')
fi
[ -n "$CHANGES" ] || CHANGES="- Rebuilt from the same commit."
echo "  $(printf '%s\n' "$CHANGES" | wc -l | tr -d ' ') commits to list"

NOTES=$(mktemp)
trap 'rm -f "$NOTES"' EXIT

{
    printf 'Built from `%s` on `%s`.\n\n' "$COMMIT" "$BRANCH"
    if [ -n "$WITH_SETUP" ]; then
        printf '### Setup app (recommended)\n\n'
        printf '| file | system |\n| --- | --- |\n'
        printf '| `spielbox-setup-macos.zip` | macOS (Apple Silicon + Intel, macOS 11+) |\n'
        printf '| `spielbox-setup-windows.exe` | Windows (64-bit) |\n'
        printf '| `spielbox-setup-linux` | Linux (x86-64; needs WebKitGTK 4.1 and libusb) |\n\n'
        printf 'Download the setup app for your computer, plug in your iPod, and open it to install or update Spielbox, put Undertale, videos, Wikipedia, games, and ROMs on it, or back up saves.\n\n'
    fi
    printf '### Firmware zips (manual install)\n\n'
    printf '| file | player | status |\n| --- | --- | --- |\n'
    for target in $TARGETS; do
        printf '| `%s` | %s |\n' "$(asset_name "$target")" "$(target_status "$target")"
    done
    printf '\nUnzip onto the root of the player so the `.rockbox` folder sits at the top level. The `.map` files resolve a crash address from this build and do not need to be copied onto the iPod.\n\n'
    printf '### %s\n\n' "$HEADING"
    printf '%s\n' "$CHANGES"
} > "$NOTES"

# ------------------------------------------------------------------- plan ---

BUILD_DIR=$LOCAL_ROOT
[ -z "$SERVER" ] || BUILD_DIR="$REMOTE_ROOT/$RELEASE"

cat <<PLAN

  release    $RELEASE${DRAFT:+  (draft)}
  commit     $COMMIT on $BRANCH
  repo       $SLUG
  targets    $TARGETS
  setup app  ${WITH_SETUP:+yes (macOS, Windows, Linux)}${WITH_SETUP:-skipped}
  build in   ${SERVER:+$SERVER:}$BUILD_DIR

release notes
-------------
PLAN
cat "$NOTES"
echo

if [ -n "$DRY_RUN" ]; then
    echo "(--dry-run: will build and verify, then stop before publishing)"
elif [ -z "$ASSUME_YES" ]; then
    printf 'Build this and replace the %s release? [y/N] ' "$RELEASE"
    read -r reply
    case "$reply" in
        y|Y|yes|YES) ;;
        *) die "aborted" ;;
    esac
fi

# ------------------------------------------------------------------ build ---

say "Extracting clean source tree into ${SERVER:+$SERVER:}$BUILD_DIR"
run_build "rm -rf '$BUILD_DIR' && mkdir -p '$BUILD_DIR'"
git -c core.autocrlf=false -c core.eol=lf archive --format=tar HEAD | gzip -1 |
    run_build "tar xzf - -C '$BUILD_DIR'"

for target in $TARGETS; do
    say "Building $target"
    run_build "cd '$BUILD_DIR' && ./build-hw.sh $target"
done

if [ -n "$WITH_SETUP" ]; then
    say "Building Spielbox Setup installers"
    run_build "cd '$BUILD_DIR/tools/spielbox-setup' && make dist"
fi

# ----------------------------------------------------------------- verify ---

say "Checking the firmware zips"
for target in $TARGETS; do
    zip=$BUILD_DIR/build-hw-$target/rockbox.zip
    run_build "
        set -e
        [ -f '$zip' ] || { echo 'missing: $zip' >&2; exit 1; }
        [ -s '$BUILD_DIR/build-hw-$target/rockbox.map' ] ||
            { echo 'missing: $target rockbox.map' >&2; exit 1; }
        for want in .rockbox/themes/scrim.cfg \
                    .rockbox/wps/scrim.sbs .rockbox/wps/scrim/volband.bmp \
                    .rockbox/docs/settings-help.txt \
                    .rockbox/trim.config \
                    .rockbox/games/covers/rockblox.jpg \
                    .rockbox/fonts/LICENSE-Noto.txt \
                    .rockbox/rockbox.ipod; do
            unzip -l '$zip' | grep -q \"\$want\" ||
                { echo \"$target zip is missing \$want\" >&2; exit 1; }
        done
        printf '  %-10s ok  (%s)\n' '$target' \"\$(du -h '$zip' | cut -f1)\"
    "
done

if [ -n "$WITH_SETUP" ]; then
    say "Checking the setup installers"
    run_build "
        set -e
        cd '$BUILD_DIR/tools/spielbox-setup/out-dist'
        for f in $SETUP_ASSETS; do
            [ -s \"\$f\" ] || { echo \"missing: \$f\" >&2; exit 1; }
            printf '  %-28s ok  (%s)\n' \"\$f\" \"\$(du -h \"\$f\" | cut -f1)\"
        done
        unzip -l spielbox-setup-macos.zip | grep -q 'Spielbox Setup.app/Contents/MacOS/spielbox-setup' ||
            { echo 'spielbox-setup-macos.zip missing app binary' >&2; exit 1; }
    "
fi

# ------------------------------------------------------------------ stage ---

say "Staging copies in dist/"
rm -rf dist
mkdir -p dist

if [ -n "$SERVER" ]; then
    for target in $TARGETS; do
        scp "$SERVER:$BUILD_DIR/build-hw-$target/rockbox.zip" "dist/$(asset_name "$target")"
        scp "$SERVER:$BUILD_DIR/build-hw-$target/rockbox.map" "dist/$(map_name "$target")"
    done
    if [ -n "$WITH_SETUP" ]; then
        for f in $SETUP_ASSETS; do
            scp "$SERVER:$BUILD_DIR/tools/spielbox-setup/out-dist/$f" "dist/$f"
        done
    fi
else
    for target in $TARGETS; do
        cp "$BUILD_DIR/build-hw-$target/rockbox.zip" "dist/$(asset_name "$target")"
        cp "$BUILD_DIR/build-hw-$target/rockbox.map" "dist/$(map_name "$target")"
    done
    if [ -n "$WITH_SETUP" ]; then
        for f in $SETUP_ASSETS; do
            cp "$BUILD_DIR/tools/spielbox-setup/out-dist/$f" "dist/$f"
        done
    fi
fi

if [ -n "$DRY_RUN" ]; then
    say "Dry run: built and verified, nothing published"
    echo "  files in dist/"
    exit 0
fi

# ---------------------------------------------------------------- publish ---

say "Replacing the $RELEASE release"
gh release delete "$RELEASE" --repo "$SLUG" --yes --cleanup-tag || true
gh api --method DELETE --silent "repos/$SLUG/git/refs/tags/$RELEASE" 2>/dev/null || true

ASSETS="$(asset_name ipod6g) $(asset_name ipodvideo) $(map_name ipod6g) $(map_name ipodvideo)"
[ -z "$WITH_SETUP" ] || ASSETS="$SETUP_ASSETS $ASSETS"

gh release create "$RELEASE" \
    --repo "$SLUG" \
    --target "$SHA" \
    --title "Spielbox" \
    --notes-file "$NOTES" \
    $DRAFT \
    $(for a in $ASSETS; do printf 'dist/%s ' "$a"; done)

say "Published $COMMIT as $RELEASE"
echo "  https://github.com/$SLUG/releases/tag/$RELEASE"
echo "  local copies in dist/"
