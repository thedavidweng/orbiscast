#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
BSSL_DIR=${BEARSSL_DIR:-"$ROOT/third_party/bearssl"}
OUT_LIB=${1:?Usage: build-bearssl.sh <output.a> [obj-dir]}
OBJ_DIR=${2:-"${OUT_LIB%.a}.obj"}
CC_BIN=${CC:-cc}
AR_BIN=${AR:-ar}

if [[ -f "$OUT_LIB" ]]; then
  if [[ -z $(find "$BSSL_DIR/src" "$BSSL_DIR/inc" "$BSSL_DIR/trust_anchors.c" "$BSSL_DIR/trust_anchors.h" -newer "$OUT_LIB" -print -quit 2>/dev/null) ]]; then
    exit 0
  fi
fi

mkdir -p "$(dirname -- "$OUT_LIB")" "$OBJ_DIR"
rm -rf "${OBJ_DIR:?}"/*

CFLAGS=(
  -O2
  -fPIC
  -I"$BSSL_DIR/inc"
  -I"$BSSL_DIR/src"
  -I"$BSSL_DIR"
  -DBR_USE_URANDOM=1
  -DBR_USE_GETENTROPY=0
  -DBR_USE_WIN32_RAND=0
  -DBR_RDRAND=0
  -DBR_AES_X86NI=0
  -DBR_SSE2=0
)

JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
SRCS=()
while IFS= read -r f; do
  SRCS+=("$f")
done < <(find "$BSSL_DIR/src" -name '*.c' | LC_ALL=C sort)
SRCS+=("$BSSL_DIR/trust_anchors.c")

OBJS=()
pids=()
for idx in "${!SRCS[@]}"; do
  src="${SRCS[$idx]}"
  obj="$OBJ_DIR/$(printf '%03d' "$idx")_$(basename -- "${src%.c}").o"
  OBJS+=("$obj")
  "$CC_BIN" "${CFLAGS[@]}" -c "$src" -o "$obj" &
  pids+=($!)
  if (( ${#pids[@]} >= JOBS )); then
    wait "${pids[0]}"
    pids=("${pids[@]:1}")
  fi
done
for pid in "${pids[@]}"; do
  wait "$pid"
done

rm -f "$OUT_LIB"
"$AR_BIN" rcs "$OUT_LIB" "${OBJS[@]}"
