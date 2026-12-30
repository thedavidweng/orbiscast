#!/usr/bin/env bash
# Usage: build-ps4.sh <generated include dir> <output elf>
set -euo pipefail
ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
generated=$1
out=$2
src=$ROOT/src
ps4=$src/platform/ps4
bearssl=$ROOT/third_party/bearssl

cc=${CC:-${PS4_PAYLOAD_SDK:?Set PS4_PAYLOAD_SDK}/bin/orbis-clang}

# The worker is copied into SceRemotePlay, where an address the linker filled in would crash it.
"$cc" -O2 -DPBS_PS4 -I"$src" -c "$ps4/worker/remote.c" -o "$out.worker.o"
if readelf -SW "$out.worker.o" | grep -q '\.relapbs_worker_remote'; then
  echo "worker/remote.c refers to code or data outside its own section" >&2
  exit 1
fi
rm "$out.worker.o"

"$cc" -O2 -Wall -Wextra -Wno-unused-parameter \
  -DPBS_PS4 -DORBISCAST_VERSION="\"${ORBISCAST_VERSION:?Set ORBISCAST_VERSION}\"" -DORBISCAST_BUILD="\"${ORBISCAST_BUILD:?Set ORBISCAST_BUILD}\"" -DORBISCAST_PS4_NOTIFY=1 -DORBISCAST_HAS_VO_AACENC=1 \
  -I"$src" -I"$generated" -I/opt/vo-aacenc/include -I"$bearssl/inc" -I"$bearssl" \
  "$ps4/main.c" "$ps4/capture/capture.c" "$ps4"/worker/{client,remote,boot}.c \
  "$ps4/system/control.c" \
  "$src/common/process/inject.c" "$src/common/http/server.c" \
  "$src/stream_target.c" "$src/capture_quality.c" \
  "$src"/rtmp/{amf0,h264_flv,rtmp_tls,rtmp_client,rtmp_bridge}.c "$src/audio/aac_udp.c" \
  "$VO_AACENC_LIB" "$BEARSSL_LIB" \
  "$src/common/input/controller.c" "$src/common/diagnostics/problem_log.c" \
  "$ps4"/system/{credentials,handover,kernel_write,layout,layout_runtime}.c -o "$out"

# The next version recognizes the running daemon by these instructions (platform/ps4/system/handover.c).
objdump=${OBJDUMP:-$(command -v llvm-objdump || echo "$PS4_PAYLOAD_SDK/bin/llvm-objdump")}
if ! "$objdump" -d "$out" | grep -A6 '<oc_handle_shutdown_signal>:' | awk '{for (i = 2; i <= NF && $i ~ /^[0-9a-f][0-9a-f]$/; i++) printf "%s", $i}' |
  grep -qE '^554889e548c705[0-9a-f]{8}010000005dc3'; then
  echo "oc_handle_shutdown_signal changed: the next version could not replace this one without a restart" >&2
  exit 1
fi
