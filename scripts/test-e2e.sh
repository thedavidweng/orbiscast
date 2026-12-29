#!/usr/bin/env bash
# Builds the daemon's server and the console app's requests for this machine and signs in through them.
set -euo pipefail
cd "$(dirname -- "${BASH_SOURCE[0]}")/.."

out=build/e2e
rm -rf "$out"
mkdir -p "$out"
ORBISCAST_GOOGLE_CLIENT_ID=e2e ORBISCAST_GOOGLE_CLIENT_SECRET=e2e python3 scripts/embed-web.py "$out/generated"
bash scripts/build-bearssl.sh "$out/libbearssl.a"
cc -std=gnu11 -Wall -Wextra -Werror -DPBS_PS4 -DORBISCAST_DIR='"data"' -DORBISCAST_PLUGIN_MIC='"mic"' \
  -Isrc -I"$out/generated/include" -Ithird_party/bearssl/inc -Ithird_party/bearssl \
  tests/e2e/daemon.c src/common/http/server.c src/common/input/controller.c src/common/diagnostics/problem_log.c \
  src/stream_target.c src/capture_quality.c src/rtmp/*.c src/audio/*.c "$out/libbearssl.a" -lpthread -o "$out/daemon"
cc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function tests/e2e/console_app.c -o "$out/console-app"
node --test tests/e2e/signin.test.mjs
