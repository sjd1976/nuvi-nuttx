#!/bin/sh
# Isolated work trees for parallel agents/tasks (each has its own sources AND its own build).
#
#   scripts/wt.sh new NAME      create ../nuvi-nuttx-wt/NAME on branch wt/NAME in the superproject, nuttx and apps
#   scripts/wt.sh list          list work trees
#   scripts/wt.sh rm NAME       remove it (refuses if anything is uncommitted; branches are kept)
#
# nuttx/ and apps/ inside the work tree are linked worktrees of the main checkout's submodule repos (no clone,
# no network, shared objects), branched from their `nuvi` branch.  blobs/, private/ and CLAUDE.local.md are
# symlinks to the main checkout (gitignored).  Merge back from the main checkout, e.g.:
#   git -C nuttx merge wt/NAME; git -C apps merge wt/NAME; git merge wt/NAME   (then commit the gitlinks)
set -eu

MAIN=$(cd "$(dirname "$0")/.." && cd "$(dirname "$(git rev-parse --path-format=absolute --git-common-dir)")" && pwd)
ROOT=${NUVI_WT_ROOT:-$(dirname "$MAIN")/nuvi-nuttx-wt}
cmd=${1:-}; name=${2:-}

need_name() { case "$name" in ''|*/*|.*) echo "usage: $0 $cmd NAME" >&2; exit 2;; esac; }

case "$cmd" in
new)
  need_name; wt=$ROOT/$name
  [ ! -e "$wt" ] || { echo "$wt exists" >&2; exit 1; }
  mkdir -p "$ROOT"
  git -C "$MAIN" worktree add -q -b "wt/$name" "$wt" HEAD
  for m in nuttx apps; do
    rmdir "$wt/$m" 2>/dev/null || true
    git -C "$MAIN/$m" worktree add -q -b "wt/$name" "$wt/$m" nuvi
  done
  for l in blobs private CLAUDE.local.md GEMINI.md; do
    [ -e "$MAIN/$l" ] && ln -s "$MAIN/$l" "$wt/$l"
  done
  # LVGL source archive: saves the download on the first build
  for z in "$MAIN"/apps/graphics/lvgl/*.zip; do [ -f "$z" ] && cp -p "$z" "$wt/apps/graphics/lvgl/"; done
  echo "$wt  (branch wt/$name in superproject, nuttx, apps)"
  ;;
list)
  git -C "$MAIN" worktree list
  ;;
rm)
  need_name; wt=$ROOT/$name
  [ -d "$wt" ] || { echo "no $wt" >&2; exit 1; }
  for d in "$wt/nuttx" "$wt/apps" "$wt"; do
    if [ -n "$(git -C "$d" status --porcelain --ignore-submodules=all |
               grep -v -E '^\?\? (blobs|private|CLAUDE\.local\.md|GEMINI\.md)$' || true)" ]; then
      echo "uncommitted changes in $d - commit or discard first" >&2; exit 1
    fi
  done
  for m in nuttx apps; do git -C "$MAIN/$m" worktree remove --force "$wt/$m"; done
  rm -f "$wt/blobs" "$wt/private" "$wt/CLAUDE.local.md" "$wt/GEMINI.md"
  git -C "$MAIN" worktree remove --force "$wt"
  echo "removed $wt (branches wt/$name kept; delete with git branch -d once merged)"
  ;;
*)
  sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 2
  ;;
esac
