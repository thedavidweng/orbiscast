#!/usr/bin/env bash
set -euo pipefail

failed=0
while IFS= read -r -d '' file; do
  if grep -nE '[[:blank:]]+$' "$file" >/dev/null; then
    printf 'FAIL: trailing whitespace: %s\n' "$file" >&2
    failed=1
  fi
  if [ "$(tail -c 1 "$file" | wc -l | tr -d ' ')" -eq 0 ]; then
    printf 'FAIL: missing final newline: %s\n' "$file" >&2
    failed=1
  fi
  if grep -n $'\r' "$file" >/dev/null; then
    printf 'FAIL: carriage return: %s\n' "$file" >&2
    failed=1
  fi
done < <(find src ps5 tests -type f \( -name '*.c' -o -name '*.h' \) -print0)

exit "$failed"
