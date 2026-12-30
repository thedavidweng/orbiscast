# 0006: A new daemon replaces the running one

## Status

Accepted. Verified on a console (firmware 9.00).

## Context

An update only took effect after the console restarted, which also loses the jailbreak. The daemon was never stopped because its teardown used to leave Remote Play broken. Since [0005](0005-worker-owns-capture.md) the worker gives everything back, so ending the daemon is safe.

GoldHEN's BinLoader runs every payload as a thread of one system process. Killing that process would take BinLoader with it, and code of a payload that has returned may be gone.

## Decision

- A daemon that starts looks for one that is already running. If it is a different build, it asks that one to end, waits until its log confirms that capture was given back and every thread has ended, and only then starts.
- It asks by calling the running daemon's own shutdown handler. Both are in the same process, and v01.06 and later already have that handler, so no installed version needs a restart. The handler is recognized by its machine code; `scripts/build-ps4.sh` fails if that changes.
- It changes nothing while the running daemon is broadcasting or recording, or while Remote Play is connected, and says what to do instead. If the running daemon can't be asked or doesn't confirm, it asks for a restart.
- A daemon that ends restores the signal handlers it replaced and joins all of its threads.
- Status reports a build ID, because two builds can have the same version.

## Consequences

- Opening the app after an update is enough.
- Each replacement leaves 16 KB in `SceRemotePlay` until the console restarts.
- `tests/test_ps4_handover.c` replaces daemons inside one process and unloads each one when it returns, so a thread or handler that is left behind crashes the test.
- A loader that gives every payload its own process still needs a restart after an update.
