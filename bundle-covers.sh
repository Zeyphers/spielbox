#!/bin/sh
# Put the Games menu's covers into a rockbox.zip produced by `make zip`.
#
# apps-ipod/games/covers/<id>.jpg ships as .rockbox/games/covers/<id>.jpg,
# where the Games menu looks for a Native game's cover. A cover compiled in
# as a bitmap is held in RAM from boot; a file costs nothing until the menu
# renders it once into its cache.
#
# Usage: run from inside a build dir, or pass the build dir as an argument.
set -e

ROOT="$(cd "$(dirname "$0")" && pwd)"
BUILDDIR="$(cd "${1:-.}" && pwd)"
ZIP="$BUILDDIR/rockbox.zip"

if [ ! -f "$ZIP" ]; then
    echo "bundle-covers.sh: no rockbox.zip in $BUILDDIR -- run 'make zip' first" >&2
    exit 1
fi

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/.rockbox/games/covers"
cp "$ROOT"/apps-ipod/games/covers/*.jpg "$STAGE/.rockbox/games/covers/"

(cd "$STAGE" && zip -qr "$ZIP" .rockbox)

echo "bundled game covers into $ZIP"
