#!/bin/sh
#
# Undertale device tests: put a queue of scripts on the player, let the
# player run them by itself, and read the frames back.
#
#   scripts/devtest.sh push tests        copy every *.txt as the queue
#   scripts/devtest.sh run               eject, so the player reboots and runs them
#   scripts/devtest.sh pull [dir]        copy results and frames back (default: .build/devtest)
#   scripts/devtest.sh status            show the result lines
#
# The player runs /Undertale/tests/*.txt at boot, in name order, when
# /Undertale/tests/queue exists. Each script gets its own engine session and
# writes frames to /Undertale/tests/out/<name>/ plus a line to
# /Undertale/tests/results.txt; the queue file is removed when the last
# script finishes, so the next boot is a normal one.

set -eu

DEV=${UT_DEV:-/Volumes/IPOD}
TESTS="$DEV/Undertale/tests"
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(dirname "$HERE")

usage()
{
    echo "usage: $0 push <script-dir> | run | pull [dir] | status" >&2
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
    rm -f "$TESTS"/*.txt
    for f in "$dir"/*.txt; do
        [ -e "$f" ] || continue
        cp "$f" "$TESTS/"
        echo "  $(basename "$f")"
    done
    : > "$TESTS/queue"
    sync
    echo "queued in $TESTS"
    ;;
run)
    need_dev
    sync
    echo "ejecting $DEV so the player reboots and runs the queue"
    if ! diskutil eject "$DEV" >/dev/null 2>&1; then
        umount "$DEV" || true
    fi
    echo "unplug the player now: it reboots, runs the queue on its own, and"
    echo "the results are on the disk the next time it is plugged in. If it"
    echo "stays dark, power-cycle it by hand; the queue runs at boot."
    echo "waiting for it to come back..."
    i=0
    while [ $i -lt 180 ]; do
        if [ -f "$DEV/Undertale/tests/results.txt" ] &&
           [ ! -f "$DEV/Undertale/tests/queue" ]; then
            echo "done: $DEV/Undertale/tests/results.txt"
            exit 0
        fi
        i=$((i + 1))
        sleep 2
    done
    echo "$0: still waiting; the player has to be plugged in again, then" >&2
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
