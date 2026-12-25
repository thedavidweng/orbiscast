#!/usr/bin/env bash
# Usage: build-ps5.sh <staged payload dir> <output elf>
# Runs after payload/build.sh, which generates the embedded web pages.
set -euo pipefail
payload=$1
out=$2
app=$payload/src/ps4_stream

"${CC:-${PS5_PAYLOAD_SDK:?Set PS5_PAYLOAD_SDK}/bin/prospero-clang}" -O2 -Wall -Wextra -Wno-unused-parameter \
  -DORBISCAST_VERSION="\"${ORBISCAST_VERSION:?Set ORBISCAST_VERSION}\"" -DORBISCAST_PS4_NOTIFY=1 ${VO_AACENC_FLAGS--DORBISCAST_HAS_VO_AACENC=1} \
  ${EXTRA_CFLAGS-} \
  -I"$payload/src" -I"$payload/build/generated" -I"$app" \
  -I"${VO_AACENC_INCLUDE:-/opt/vo-aacenc/include}" -I"$BEARSSL_DIR/inc" -I"$BEARSSL_DIR" \
  "$payload/ps5/main.c" "$payload/ps5/capture.c" "$app"/*.c \
  "$payload/src/common/http/server.c" "$payload/src/common/input/controller.c" \
  ${EXTRA_SOURCES-} ${VO_AACENC_LIB-} "$BEARSSL_LIB" -o "$out"
