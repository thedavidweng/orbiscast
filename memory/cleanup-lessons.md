# Cleanup lessons

## 2026-12-16

- RTMP ports were parsed with `strtoul` without checking the complete field, so numeric prefixes such as `1935junk`, signed values, and leading whitespace were accepted. Validate every character before conversion; retain the existing 1–65535 range check and support for leading zeros.
- Added malformed-port and valid-boundary regression cases. The new tests failed before the fix; `mise run gate` passed afterward, including host loopback streaming, strict C11 syntax checks, formatting, and entrypoint conventions. Console integration was not exercised.

## 2026-12-19

- Host RTMP tests called `usleep` while requesting POSIX.1-2008 declarations, which hides that obsolete function on glibc. The strict C11 gate failed with an implicit-declaration error. Replaced both 25 ms polling waits with `nanosleep` and included `<time.h>`; production code and polling limits are unchanged.
- Use timing APIs exposed by the file's feature-test macros. The existing `mise run gate` is the regression check for host compilation and RTMP loopback behavior.
