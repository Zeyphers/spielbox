#!/bin/sh
#
# Undertale device tests: put a queue of scripts on the player, let the
# player run them by itself, and read the frames back.
#
#   scripts/devtest.sh run tests         all of it: push, eject, wait, pull
#   scripts/devtest.sh push tests        copy every *.txt as the queue
#   scripts/devtest.sh run               eject, wait for the player, pull
#   scripts/devtest.sh pull [dir]        copy results and frames back (default: .build/devtest)
#   scripts/devtest.sh status            show the result lines
#
# The player needs the test firmware: ./build-hw.sh ipod6g devtest, then
# DEVTEST=1 scripts/flash.sh. A normal build has none of this in it, and
# flashing one (scripts/flash.sh) is how to go back.
#
# Nothing has to be touched. When this script ejects the drive, the player
# leaves USB mode by itself, restarts first if new firmware was copied in the
# same session, removes /Undertale/tests/queue and runs /Undertale/tests/*.txt
# in name order, then offers the drive back and this script collects
# /Undertale/tests/results.txt and the frames in /Undertale/tests/out/<name>/.
#
# The first run on a player has no test folder yet for it to go by, so that
# once it waits on the USB screen: unplug it, and plug it back in when it
# says "Tests done: plug in".
#
# At the player, the Hold switch or any button stops a batch and leaves it on
# the menu, Hold set beforehand keeps one from starting, and the queue is
# gone before the first script runs, so a restart is always a normal start.

set -eu

DEV=${UT_DEV:-/Volumes/IPOD}
TESTS="$DEV/Undertale/tests"
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(dirname "$HERE")

usage()
{
    echo "usage: $0 run [script-dir] | push <script-dir> | pull [dir] | status" >&2
    exit 2
}

need_dev()
{
    if [ ! -d "$DEV/Undertale" ]; then
        echo "$0: $DEV/Undertale is not mounted (is the player plugged in?)" >&2
        exit 1
    fi
}

cmd=${1:-}
[ -n "$cmd" ] || usage
shift || true

case $cmd in
push)
    dir=${1:-}
    [ -n "$dir" ] || usage
    [ -d "$dir" ] || { echo "$0: no such directory $dir" >&2; exit 1; }
    need_dev
    mkdir -p "$TESTS"
    rm -rf "$TESTS/out" "$TESTS/results.txt"
    rm -f "$TESTS"/*.txt "$TESTS"/._*
    for f in "$dir"/*.txt; do
        [ -e "$f" ] || continue
        cp -X "$f" "$TESTS/"
        echo "  $(basename "$f")"
    done
    : > "$TESTS/queue"
    sync
    echo "queued in $TESTS"
    ;;
run)
    [ -z "${1:-}" ] || "$0" push "$1"
    need_dev
    sync
    echo "ejecting $DEV: the player runs the queue and comes back by itself"
    if ! diskutil eject "$DEV" >/dev/null 2>&1; then
        umount "$DEV" || true
    fi
    echo "(still on its USB screen after a few seconds? unplug it, and plug"
    echo "it back in when it says \"Tests done: plug in\")"
    i=0
    while [ $i -lt 450 ]; do
        if [ -f "$DEV/Undertale/tests/results.txt" ] &&
           [ ! -f "$DEV/Undertale/tests/queue" ]; then
            exec "$0" pull
        fi
        i=$((i + 1))
        sleep 2
    done
    echo "$0: the player has not come back; once it is plugged in," >&2
    echo "     $0 pull" >&2
    exit 1
    ;;
pull)
    dest=${1:-$ROOT/.build/devtest}
    need_dev
    mkdir -p "$dest"
    rm -rf "$dest/out"
    [ -d "$TESTS/out" ] && cp -R "$TESTS/out" "$dest/"
    [ -f "$TESTS/results.txt" ] && cp "$TESTS/results.txt" "$dest/"
    [ -f "$DEV/Undertale/log.txt" ] && cp "$DEV/Undertale/log.txt" "$dest/"
    # The frames again as PNG, which is what an image viewer opens.
    python3 - "$dest" <<'EOF' || true
import os, re, struct, sys, zlib

def chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data +
            struct.pack(">I", zlib.crc32(kind + data)))

for root, _, names in os.walk(sys.argv[1]):
    for name in names:
        if not name.endswith(".ppm"):
            continue
        data = open(os.path.join(root, name), "rb").read()
        head = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
        if not head:
            continue
        w, h = int(head.group(1)), int(head.group(2))
        rows = b"".join(b"\0" + data[head.end() + y * w * 3:
                                      head.end() + (y + 1) * w * 3]
                        for y in range(h))
        with open(os.path.join(root, name[:-4] + ".png"), "wb") as out:
            out.write(b"\x89PNG\r\n\x1a\n" +
                      chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                      chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
EOF
    echo "results in $dest"
    cat "$dest/results.txt" 2>/dev/null || true
    ;;
status)
    need_dev
    cat "$TESTS/results.txt" 2>/dev/null || echo "(no results yet)"
    ;;
*)
    usage
    ;;
esac
