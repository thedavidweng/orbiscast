#!/usr/bin/env bash
# Usage: build-ps4.sh <generated include dir> <output elf>
set -euo pipefail
ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
generated=$1
out=$2
src=$ROOT/src
ps4=$src/platform/ps4
bearssl=$ROOT/third_party/bearssl

"${CC:-${PS4_PAYLOAD_SDK:?Set PS4_PAYLOAD_SDK}/bin/orbis-clang}" -O2 -Wall -Wextra -Wno-unused-parameter \
  -DPBS_PS4 -DORBISCAST_VERSION="\"${ORBISCAST_VERSION:?Set ORBISCAST_VERSION}\"" -DORBISCAST_PS4_NOTIFY=1 -DORBISCAST_HAS_VO_AACENC=1 \
  -I"$src" -I"$generated" -I/opt/vo-aacenc/include -I"$bearssl/inc" -I"$bearssl" \
  "$ps4/main.c" "$ps4"/capture/{capture,remote}.c "$ps4"/worker/{client,remote,boot}.c \
  "$ps4/capture/export_reader.c" "$ps4/system/control.c" \
  "$src/common/process/inject.c" "$src/common/http/server.c" \
  "$src/stream_target.c" "$src/capture_quality.c" \
  "$src"/rtmp/{amf0,h264_flv,rtmp_tls,rtmp_client,rtmp_bridge}.c "$src/audio/aac_udp.c" \
  "$VO_AACENC_LIB" "$BEARSSL_LIB" \
  "$src/common/input/controller.c" "$src/common/diagnostics/problem_log.c" \
  "$ps4"/system/{credentials,kernel_write,layout,layout_runtime}.c -o "$out"
