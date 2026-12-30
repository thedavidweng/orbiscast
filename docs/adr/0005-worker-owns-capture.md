# 0005: The worker in SceRemotePlay owns the capture session

## Status

Accepted. Verified on a console (firmware 9.00).

## Context

Capturing on PS4 means holding things inside `SceRemotePlay`: an Avcap reference, the global capture request, an encoder handle and a buffer. That process belongs to the system and outlives the daemon. Whatever is still held when the daemon ends stays there until the console restarts, and Remote Play breaks.

The daemon used to track all of this from outside. It took the reference while attached with ptrace, released it later through another path, and kept flags for calls whose outcome it didn't know. No amount of care there helps when the daemon crashes or is killed.

## Decision

- The worker thread inside `SceRemotePlay` takes the session and gives it back. It has one release function, which runs on request, on exit and when its connection to the daemon is lost.
- The daemon keeps no ownership state. After a call that times out it closes the connection, and the worker releases the session once the call returns.
- ptrace and the kernel gates are used only to start the worker.
- The session is held only while someone is watching, recording or broadcasting. While Remote Play is connected, or five seconds after the last use, everything is released and only the idle worker remains.
- On exit the session is released before anything else is shut down.
- The global capture request is left alone when a Remote Play session is running, because it belongs to that session by then.

## Consequences

- A killed or crashed daemon no longer leaves a reference behind. `tests/test_ps4_lifecycle.c` kills it at each step, including in the middle of an Avcap call.
- An Avcap call that never returns still blocks its release. Nothing outside the process can fix that.
- The first picture after an idle period waits for the encoder to open.
