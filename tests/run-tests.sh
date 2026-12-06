#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build and run the tests against the patched Kodi tree.
# usage: tests/run-tests.sh <patched-kodi-directory>
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
kodi=${1:?usage: $0 <patched-kodi-directory>}
src="$kodi/xbmc/cores/VideoPlayer/DVDCodecs/Video"
test -f "$src/MediaCodecOutputReorder.cpp" || { echo "$src has no MediaCodecOutputReorder.cpp; is patch 0001 applied?" >&2; exit 1; }

out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

echo "=== reorder guard tests ==="
${CXX:-g++} -std=c++17 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$src" "$here/test_reorder.cpp" "$src/MediaCodecOutputReorder.cpp" -o "$out/test_reorder"
"$out/test_reorder" "$here/fixtures"

if [ ! -f "$src/MediaCodecKeyframeGap.cpp" ]; then
  echo "MediaCodecKeyframeGap.cpp not present (patch 0002 not applied); skipping keyframe-gap tests."
  exit 0
fi

echo "=== keyframe-gap & watch tests ==="
mkdir -p "$out/fixture-dbg"
${CXX:-g++} -std=c++17 -O2 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
  -I"$src" "$here/test_keyframe_gap.cpp" "$src/MediaCodecKeyframeGap.cpp" -o "$out/test_keyframe_gap"
"$out/test_keyframe_gap" "$here/fixtures" \
  --emit-debug-log "$out/synthetic-debug.log" \
  --emit-cancel-debug-log "$out/cancelled-lifecycle.log" \
  --emit-fixture-debug-dir "$out/fixture-dbg"

echo "=== offline debug recount checks ==="
python3 "$here/recount_gap1_debug.py" "$out/synthetic-debug.log" \
  --expect-mode A --expect-decoder OMX.MTK.VIDEO.DECODER.HEVC \
  --expect-mime video/hevc --expect-surface 1 --expect-gate-reason active \
  --expect-min-gap-ms 30 >/dev/null
echo "recount OK: synthetic-debug.log"

python3 "$here/recount_gap1_debug.py" "$out/cancelled-lifecycle.log" \
  --expect-mode A --expect-decoder OMX.MTK.VIDEO.DECODER.HEVC \
  --expect-mime video/hevc --expect-surface 1 --expect-gate-reason active \
  --expect-min-gap-ms 30 --require-clean >/dev/null
echo "recount OK: cancelled-lifecycle.log (--require-clean)"

for fix in timing-run filmed-run gap-control-1 gap-control-2; do
  python3 "$here/recount_gap1_debug.py" "$out/fixture-dbg/$fix.debug.log" \
    --expect-mode C --expect-decoder OMX.MTK.VIDEO.DECODER.HEVC \
    --expect-mime video/hevc --expect-surface 1 >/dev/null
  echo "recount OK: $fix.debug.log (full-history certified)"
done

python3 "$here/recount_gap1_debug.py" "$out/fixture-dbg/gap-treatment-1.debug.log" \
  --expect-mode C --expect-decoder OMX.MTK.VIDEO.DECODER.HEVC \
  --expect-mime video/hevc --expect-surface 1 --require-clean >/dev/null
echo "recount OK: gap-treatment-1.debug.log (--require-clean)"
