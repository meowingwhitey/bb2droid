#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Apply the changes listed in patches/series.txt to a LineageOS source tree.
#
#   apply-patches.sh <LineageOS source root> [--dry-run]
#
# Inside the build container:  /bb2droid/android/patches/apply-patches.sh /lineage [--dry-run]
#
# In each project the current HEAD is tagged q20-base and the changes go on top. To undo:
#   git -C <path> reset --hard q20-base
# repo sync tries to rebase projects that carry local commits, so undo before syncing again.
# Lines that are already applied are skipped (a patch: its subject is among the commits
# q20-base..HEAD; a merge: the target commit is an ancestor of HEAD), so the script can be
# run any number of times.
#
# Environment: BB2DROID_APPLY_HELD=1 also applies lines of grade "held".
set -euo pipefail

if [ $# -lt 1 ]; then
    # Usage: the comment block above, without the licence lines.
    awk 'NR > 3 && /^#/ { sub(/^# ?/, ""); print; next } NR > 3 { exit }' "$0" >&2
    exit 2
fi

ROOT=$(cd "$1" && pwd)
DRY=${2:-}
HERE=$(cd "$(dirname "$0")" && pwd)
SERIES="$HERE/series.txt"

# Committer of the local commits (git am keeps each patch's own author). A generic
# identity, so that the commits do not refer to a person or a machine.
export GIT_AUTHOR_NAME="bb2droid build" GIT_AUTHOR_EMAIL="build@localhost"
export GIT_COMMITTER_NAME="bb2droid build" GIT_COMMITTER_EMAIL="build@localhost"

fail=0
while IFS='|' read -r grade path action repo commit title; do
    # Comment and empty lines are skipped before any field is trimmed: xargs would stop on
    # an apostrophe in a comment.
    [[ "$grade" =~ ^[[:space:]]*(#|$) ]] && continue
    grade=$(echo "$grade" | xargs); path=$(echo "$path" | xargs); action=$(echo "$action" | xargs)
    repo=$(echo "$repo" | xargs); commit=$(echo "$commit" | xargs); title=$(echo "$title" | xargs -0 | sed 's/^ *//; s/ *$//')
    case "$grade" in ''|\#*) continue ;; esac

    dir="$ROOT/$path"
    echo "== [$grade] $path: $action $commit ($title)"
    if [ "$grade" = "held" ] && [ "${BB2DROID_APPLY_HELD:-0}" != 1 ] && [ "$DRY" != "--dry-run" ]; then
        echo "   held: not applied until decided (apply with BB2DROID_APPLY_HELD=1)"; continue
    fi
    if [ ! -d "$dir/.git" ] && [ ! -f "$dir/.git" ]; then
        echo "   skip: $path does not exist" >&2; fail=1; continue
    fi

    case "$action" in
        patch|unpatch)
            file="$HERE/$commit"
            [ -f "$file" ] || { echo "   patch file missing: $file" >&2; fail=1; continue; }
            rev=""; msg="$title"
            if [ "$action" = unpatch ]; then rev="-R"; msg="Revert \"$title\""; fi
            # The log is read to its end first. In a pipe grep -q ends at its match, git then writes
            # into a closed pipe, and with pipefail a patch that is there counted as one that is not.
            subjects=""
            if git -C "$dir" rev-parse -q --verify refs/tags/q20-base >/dev/null; then
                subjects=$(git -C "$dir" log --format=%s q20-base..HEAD)
            fi
            if grep -q -x -F -e "$msg" <<< "$subjects"; then
                echo "   already applied"; continue
            fi
            if ! git -C "$dir" apply --check $rev "$file"; then
                echo "   conflict: does not apply" >&2; fail=1; continue
            fi
            if [ "$DRY" = "--dry-run" ]; then echo "   dry-run: applies"; continue; fi
            git -C "$dir" rev-parse -q --verify refs/tags/q20-base >/dev/null || git -C "$dir" tag q20-base
            if [ "$action" = patch ]; then
                git -C "$dir" am -q "$file" || { git -C "$dir" am --abort; echo "   git am failed" >&2; fail=1; }
            else
                git -C "$dir" apply -R --index "$file"
                git -C "$dir" commit -q -m "$msg" -m "Reverse-applied $commit (q20 series.txt)."
            fi
            ;;
        pick)
            [ "$DRY" = "--dry-run" ] && continue
            git -C "$dir" rev-parse -q --verify refs/tags/q20-base >/dev/null || git -C "$dir" tag q20-base
            git -C "$dir" fetch -q --depth=2 "https://github.com/$repo" "$commit" || { echo "   fetch failed" >&2; fail=1; continue; }
            git -C "$dir" cherry-pick -x "$commit" || { git -C "$dir" cherry-pick --abort; echo "   conflict: not applied" >&2; fail=1; }
            ;;
        revert)
            [ "$DRY" = "--dry-run" ] && continue
            git -C "$dir" rev-parse -q --verify refs/tags/q20-base >/dev/null || git -C "$dir" tag q20-base
            if ! git -C "$dir" cat-file -e "$commit^{commit}" 2>/dev/null; then
                # A shallow clone may not have the commit. Fetch it with its parent only.
                git -C "$dir" fetch -q --depth=2 "https://github.com/$repo" "$commit" || { echo "   fetch failed" >&2; fail=1; continue; }
            fi
            git -C "$dir" revert --no-edit "$commit" || { git -C "$dir" revert --abort; echo "   conflict: not applied" >&2; fail=1; }
            ;;
        merge)
            # Merge <repository> up to <commit> into the current branch (used to bring the
            # official project's security patches into a fork that has stopped moving).
            if git -C "$dir" cat-file -e "$commit^{commit}" 2>/dev/null \
               && git -C "$dir" merge-base --is-ancestor "$commit" HEAD 2>/dev/null; then
                echo "   already applied"; continue
            fi
            if [ "$DRY" = "--dry-run" ]; then echo "   dry-run: a merge is not checked in advance"; continue; fi
            git -C "$dir" rev-parse -q --verify refs/tags/q20-base >/dev/null || git -C "$dir" tag q20-base
            if [ "$(git -C "$dir" rev-parse --is-shallow-repository)" = true ]; then
                # A shallow clone does not show the common ancestor. Deepen our side by one
                # step (the parents of the fork's merge commit); the fetch below brings the
                # full history of the other side (several minutes for frameworks/base).
                remote=$(git -C "$dir" remote | head -1)
                git -C "$dir" fetch -q --no-tags --deepen=1 "$remote" "$(git -C "$dir" rev-parse q20-base)" \
                    || { echo "   fetch (deepen) failed" >&2; fail=1; continue; }
            fi
            git -C "$dir" fetch -q --no-tags "https://github.com/$repo" "$commit" || { echo "   fetch failed" >&2; fail=1; continue; }
            git -C "$dir" merge -q --no-ff --no-edit -m "Merge $repo $commit" -m "$title (q20 series.txt)." "$commit" \
                || { git -C "$dir" merge --abort; echo "   conflict: not merged" >&2; fail=1; }
            ;;
        *)
            echo "   unknown action: $action" >&2; fail=1 ;;
    esac
done < "$SERIES"

exit $fail
