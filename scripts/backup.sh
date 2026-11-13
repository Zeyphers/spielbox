#!/bin/sh
# Backs up the whole workspace to the private GitHub repos. Safe to run at
# any time, from any checkout; it never changes a checkout's files, index or
# branch.
#
#   scripts/backup.sh
#
# 1. Pushes every firmware branch and tag to origin (Zeyphers/podbox).
# 2. Saves each checkout's uncommitted work as a snapshot branch,
#    wip/<branch>, replaced on every run and removed once the checkout is
#    clean. Restore from one with
#    `git checkout origin/wip/<branch> -- <path>`.
# 3. Copies the workspace's agent instructions into podbox-ports/workspace/,
#    then commits and pushes podbox-ports and snapshots its own loose work.
#
# Never uploaded: anything .gitignore'd, agent histories (.freebuff/), game
# data (discs, ROMs, WADs, .zim), model weights and any file over 50 MB.

set -f      # the exclude patterns below are for git, not the shell
ROOT=$(git rev-parse --show-toplevel) || exit 1
WS=$(cd "$ROOT/.." && pwd)
PORTS="$WS/podbox-ports"
SKIP=":(exclude).freebuff :(exclude)n64-rebuild-shots :(glob,exclude)**/.build/** \
:(glob,exclude)**/*.iso :(glob,exclude)**/*.ISO :(glob,exclude)**/*.cue \
:(glob,exclude)**/*.chd :(glob,exclude)**/*.z64 :(glob,exclude)**/*.n64 \
:(glob,exclude)**/*.v64 :(glob,exclude)**/*.wad :(glob,exclude)**/*.WAD \
:(glob,exclude)**/*.zim :(glob,exclude)**/data.win :(glob,exclude)**/*.llmcraft \
:(glob,exclude)**/.env :(glob,exclude)**/*.pem :(glob,exclude)**/*.key"
failed=0

# Snapshot of $1's uncommitted work, pushed as wip/<branch>.
snapshot()
{
    dir=$1
    branch=$(git -C "$dir" rev-parse --abbrev-ref HEAD)
    [ "$branch" = HEAD ] && branch=detached-$(git -C "$dir" rev-parse --short HEAD)
    # shellcheck disable=SC2086
    if [ -z "$(git -C "$dir" status --porcelain -- . $SKIP)" ]; then
        # clean now: a snapshot left from an earlier run is out of date
        if git -C "$dir" ls-remote --exit-code -q origin "refs/heads/wip/$branch" >/dev/null; then
            git -C "$dir" push -q origin ":refs/heads/wip/$branch" 2>/dev/null &&
                echo "  $(basename "$dir"): clean, old wip/$branch removed"
        fi
        return
    fi
    idx=$(mktemp)
    export GIT_INDEX_FILE="$idx"
    git -C "$dir" read-tree HEAD
    # shellcheck disable=SC2086
    git -C "$dir" add -A -- . $SKIP
    git -C "$dir" diff --cached --name-only --diff-filter=AM HEAD |
    while IFS= read -r f; do
        if [ "$(git -C "$dir" cat-file -s ":$f")" -gt 50000000 ]; then
            git -C "$dir" rm -q --cached -- "$f"
            echo "  not saved (over 50 MB): $f"
        fi
    done
    tree=$(git -C "$dir" write-tree)
    unset GIT_INDEX_FILE
    rm -f "$idx"
    commit=$(git -C "$dir" commit-tree "$tree" -p HEAD \
             -m "Uncommitted work in $(basename "$dir") on $branch, $(date '+%Y-%m-%d %H:%M')")
    if out=$(git -C "$dir" push -q -f origin "$commit:refs/heads/wip/$branch" 2>&1); then
        echo "  $(basename "$dir"): uncommitted work saved as wip/$branch"
    else
        echo "$out"
        echo "  $(basename "$dir"): FAILED to save uncommitted work"
        failed=1
    fi
}

echo "Firmware branches -> $(git -C "$ROOT" remote get-url origin)"
if ! git -C "$ROOT" push -q origin --all || ! git -C "$ROOT" push -q origin --tags; then
    echo "  some branches or tags were not pushed (see above): a rewritten"
    echo "  branch or moved tag needs merging or an explicit force-push"
    failed=1
fi
list=$(mktemp)
git -C "$ROOT" worktree list --porcelain | sed -n 's/^worktree //p' > "$list"
while IFS= read -r dir; do
    snapshot "$dir"
done < "$list"
rm -f "$list"

echo "podbox-ports -> $(git -C "$PORTS" remote get-url origin)"
git -C "$PORTS" pull -q --rebase --autostash || failed=1
mkdir -p "$PORTS/workspace/skills"
for f in CLAUDE.md AGENTS.md knowledge.md; do
    [ -f "$WS/$f" ] && cp "$WS/$f" "$PORTS/workspace/$f"
done
[ -d "$HOME/.claude/skills/podbox-add-game" ] &&
    cp -R "$HOME/.claude/skills/podbox-add-game" "$PORTS/workspace/skills/"
git -C "$PORTS" add -- workspace
if ! git -C "$PORTS" diff --cached --quiet -- workspace; then
    git -C "$PORTS" commit -q -m "Back up the workspace's agent instructions" -- workspace
fi
git -C "$PORTS" push -q origin HEAD || failed=1
snapshot "$PORTS"

if [ "$failed" -ne 0 ]; then
    echo "Backup finished with problems (above)."
    exit 1
fi
echo "Everything is backed up."
