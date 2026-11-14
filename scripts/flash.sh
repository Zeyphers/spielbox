#!/bin/sh
# Installs this checkout's hardware build on a mounted iPod.
#
#   scripts/flash.sh [/Volumes/IPOD]
#
# Reads the player's model from its own rockbox-info.txt and unpacks
# build-hw-<model>/rockbox.zip over it. The zip carries the firmware, codecs,
# fonts and theme but never config.cfg, the database, saves or wiki packs, so
# those stay as they are. The firmware it replaces is kept as
# .rockbox/rockbox.ipod.prev. Build first: ./build-hw.sh ipod6g (or 5g).
# Refuses a build older than this checkout's code; FORCE=1 overrides.
#
# DEVTEST=1 installs the build with Undertale's unattended tests instead
# (./build-hw.sh ipod6g devtest, scripts/devtest.sh). Without it this
# installs the normal firmware, which is also how to leave the test one.

MNT=${1:-/Volumes/IPOD}
ROOT=$(git rev-parse --show-toplevel) || exit 1
INFO="$MNT/.rockbox/rockbox-info.txt"

if [ ! -r "$INFO" ]; then
    echo "No Rockbox install found at $MNT (is the iPod mounted?)"
    exit 1
fi
target=$(sed -n 's/^Target: //p' "$INFO")
zip="$ROOT/build-hw-$target${DEVTEST:+-devtest}/rockbox.zip"
if [ ! -f "$zip" ]; then
    echo "No build for this iPod ($target): run ./build-hw.sh $target${DEVTEST:+ devtest} first"
    exit 1
fi

built=$(unzip -p "$zip" .rockbox/rockbox-info.txt | sed -n 's/^Version: //p')
# Stale only if code changed since the build; scripts and docs do not count.
if ! git -C "$ROOT" diff --quiet "${built%%-*}" HEAD -- . ':(exclude)scripts' \
        ':(exclude)docs' ':(glob,exclude)**/*.md' 2>/dev/null && [ -z "$FORCE" ]; then
    echo "The build ($built) is older than this checkout's code:"
    echo "rebuild with ./build-hw.sh $target${DEVTEST:+ devtest}, or FORCE=1 to flash it anyway"
    exit 1
fi

echo "Flashing $built${DEVTEST:+ (test build)} onto the $target at $MNT"
cp "$MNT/.rockbox/rockbox.ipod" "$MNT/.rockbox/rockbox.ipod.prev" || exit 1
unzip -o -q "$zip" -d "$MNT" || exit 1
sync
if unzip -p "$zip" .rockbox/rockbox.ipod | cmp -s - "$MNT/.rockbox/rockbox.ipod"; then
    echo "Done. Eject the iPod to restart it into the new firmware."
else
    echo "The firmware on the iPod does not match the build: run this again"
    exit 1
fi
