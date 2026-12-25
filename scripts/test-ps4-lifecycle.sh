#!/usr/bin/env bash
# Usage: test-ps4-lifecycle.sh <patched payload directory> <PBS-Payload checkout>
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SRC=$1/src
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

cc -std=gnu11 -Wall -Wextra -Werror -Wno-constant-logical-operand -fsanitize=address,undefined \
  -DPBS_PS4 -DPBS_TEST_CONTROL -DPBS_PS4_REMOTE_AVCAP=1 -DPBS_PS4_WORKER_BOOT=1 -DPBS_PS4_EXPORTED_READ=1 \
  -I"$SRC" -I"$2/tests/stubs" "$ROOT/tests/test_ps4_lifecycle.c" \
  "$SRC"/platform/ps4/capture/{capture,remote,export_reader}.c "$SRC/platform/ps4/system/control.c" \
  "$SRC/ps4_stream/capture_quality.c" -o "$OUT/test"

failed=0
for scenario in clean-exit request-rejected release-rejected request-timeout standby-resume exit-during-remote-play; do
  if "$OUT/test" "$scenario"; then echo "PS4 lifecycle: $scenario OK"; else failed=1; fi
done
exit "$failed"
