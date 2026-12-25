# 0004: Keep the PS4 daemon as source in this repository

## Status

Accepted

## Context

The PS4 daemon was built from a separate PBS-Payload checkout. `scripts/build-release.sh` rewrote ten of its files with about 80 text replacements at build time. The code that ran on consoles existed in no repository, so nobody could read or review it as a whole, and its tests did not run in the gate.

That hid a real defect. The daemon takes an Avcap reference inside `SceRemotePlay`, a system process that outlives it. Upstream code took and released that reference in one place, a replacement here took it again in another, and three paths never gave it back. Remote Play then stayed broken until the console restarted.

## Decision

- The PS4 daemon's source lives in `src/platform/ps4` and `src/common`, and its web viewer in `web/viewer`. All of it is edited directly.
- Only code that the release build compiles was imported. Upstream's diagnostic variants were removed.
- The import changed no behavior: the PS4 daemon, the PS5 payload and the audio plugin were byte-identical to the ones the patched build produced.
- Upstream changes are ported by hand when they are needed.

## Consequences

- A release needs only this repository and the builder image.
- `tests/test_ps4_lifecycle.c` runs the real capture lifecycle in the gate.
- The capture state still lives inside `SceRemotePlay`. If the daemon is killed or crashes, nothing releases it. This decision does not fix that; [0005](0005-worker-owns-capture.md) does.
