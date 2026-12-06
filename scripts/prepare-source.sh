#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Clone Kodi 21.3-Omega, check that the tag is the expected commit, and apply the patch(es).
# usage: scripts/prepare-source.sh [--with-gap] <new-directory>
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
with_gap=0
dir=""

for arg in "$@"; do
  case "$arg" in
    --with-gap)
      with_gap=1
      ;;
    -h|--help)
      echo "usage: $0 [--with-gap] <new-directory>"
      echo "  default:    applies patches/0001-*.patch (output reorder workaround)"
      echo "  --with-gap: also applies patches/0002-*.patch (keyframe-gap prevention patch, under test)"
      exit 0
      ;;
    -*)
      echo "unknown option: $arg" >&2
      echo "usage: $0 [--with-gap] <new-directory>" >&2
      exit 2
      ;;
    *)
      if [ -n "$dir" ]; then
        echo "unexpected extra argument: $arg" >&2
        exit 2
      fi
      dir="$arg"
      ;;
  esac
done

if [ -z "$dir" ]; then
  echo "usage: $0 [--with-gap] <new-directory>" >&2
  exit 2
fi

tag=21.3-Omega
commit=a3a448d26b8d560a65655dab2cd122994dc4e146

if [ -e "$dir" ]; then
  echo "$dir already exists" >&2
  exit 1
fi

git clone --quiet --depth 1 --branch "$tag" https://github.com/xbmc/xbmc.git "$dir"
actual=$(git -C "$dir" rev-parse HEAD)
if [ "$actual" != "$commit" ]; then
  echo "tag $tag points at $actual, expected $commit; not applying" >&2
  exit 1
fi

patches=("$here"/patches/0001-*.patch)
if [ "$with_gap" -eq 1 ]; then
  patches+=("$here"/patches/0002-*.patch)
fi

for patch in "${patches[@]}"; do
  git -C "$dir" apply --check "$patch"
  git -C "$dir" apply "$patch"
  echo "applied $(basename "$patch")"
done

if [ "$with_gap" -eq 1 ]; then
  echo "Kodi $tag ($commit) with 0001 + 0002 (keyframe-gap prevention, under test) is in $dir"
else
  echo "Kodi $tag ($commit) with the workaround (0001) is in $dir"
fi
git -C "$dir" status --short
