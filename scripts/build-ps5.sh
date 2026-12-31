#!/usr/bin/env bash
# Usage: build-ps5.sh <generated include dir> <output elf>
set -euo pipefail
ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
generated=$1
out=$2
src=$ROOT/src
bearssl=$ROOT/third_party/bearssl

"${CC:-${PS5_PAYLOAD_SDK:?Set PS5_PAYLOAD_SDK}/bin/prospero-clang}" -O2 -Wall -Wextra -Wno-unused-parameter \
  -DORBISCAST_VERSION="\"${ORBISCAST_VERSION:?Set ORBISCAST_VERSION}\"" -DORBISCAST_BUILD="\"${ORBISCAST_BUILD:?Set ORBISCAST_BUILD}\"" -DORBISCAST_PS4_NOTIFY=1 -DORBISCAST_HAS_VO_AACENC=1 \
  -I"$src" -I"$generated" -I"$src/rtmp" -I"$src/audio" -I/opt/vo-aacenc/include -I"$bearssl/inc" -I"$bearssl" \
  "$ROOT/ps5/main.c" "$ROOT/ps5/capture.c" \
  "$src/audio/aac_udp.c" "$src/rtmp/amf0.c" "$src/avcap2_record.c" "$src/capture_quality.c" \
  "$src"/rtmp/{h264_flv,rtmp_bridge,rtmp_client,rtmp_tls}.c "$src/stream_target.c" \
  "$src/common/http/server.c" "$src/common/input/controller.c" \
  "$VO_AACENC_LIB" "$BEARSSL_LIB" -o "$out"
