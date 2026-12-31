#!/usr/bin/env bash
# Builds two daemons as libraries and replaces one by the other inside one process.
set -euo pipefail
cd "$(dirname -- "${BASH_SOURCE[0]}")/.."

out=build/handover
rm -rf "$out/generated"
mkdir -p "$out"
ORBISCAST_GOOGLE_CLIENT_ID=test ORBISCAST_GOOGLE_CLIENT_SECRET=test python3 scripts/embed-web.py "$out/generated"
bash scripts/build-bearssl.sh "$out/libbearssl.a" "$out/bearssl"
for build in a b; do
  cc -std=gnu11 -g -Wall -Wextra -Werror -fPIC -shared -DPBS_PS4 -DOC_HANDOVER_HOST_TEST -DORBISCAST_BUILD="\"$build\"" \
    -DORBISCAST_DIR='"build/handover"' -DORBISCAST_PLUGIN_MIC='"build/handover/mic"' \
    -Isrc -I"$out/generated/include" -Ithird_party/bearssl/inc -Ithird_party/bearssl \
    tests/handover_daemon.c src/platform/ps4/system/handover.c src/common/http/server.c src/common/input/controller.c \
    src/common/diagnostics/problem_log.c src/stream_target.c src/capture_quality.c src/rtmp/*.c src/audio/*.c \
    "$out/libbearssl.a" -lpthread -o "build/handover-$build.so"
done
cc -std=gnu11 -Wall -Wextra -Werror -DPBS_PS4 -DOC_HANDOVER_HOST_TEST -Isrc tests/test_ps4_handover.c \
  src/platform/ps4/system/handover.c -lpthread -ldl -o build/ps4-handover-tests
./build/ps4-handover-tests
