# 0003: Capture on PS5 inside our own process

## Status

Accepted. Supersedes the PS5 profiles named in ADR 0002: PS5 offers 720p and 1080p.

## Context

The PS5 build used the PBS-Payload PS5 backend with small patches. That backend drives `Avcap2` inside `SceRemotePlay` through `ptrace` and per-firmware code offsets, starts at 1440p, and registers a virtual controller. Users reported that the build does not work. No project maintainer has a PS5, so each defect in that chain takes a report from someone else to find.

ProsperoSunshine, ps5-twitch-live and ps5-discord-ng call `Avcap2` from their own payload process instead, and have users streaming on consoles from 8.60 to 14.23.

## Decision

- `ps5/capture.c` loads `libSceAvcap2` and `libSceResourceArbitrator` into the payload and calls them directly. It derives from ProsperoSunshine. Nothing is injected into `SceRemotePlay`, and no virtual controller is registered: `scePadInit` hangs payloads on several firmwares.
- `src/avcap2_record.c` builds the `sceAvcap2OpenVideo` record for each firmware range. It is plain data and has host tests.
  - 8.60 and later use the records ProsperoSunshine streams with. From 8.60 to 10.x their rate fields are not known, so the bitrate setting picks a fixed QP.
  - Below 8.60 the layout comes from the PBS-Payload profiles. Only 4.03 has streamed with it.
- `ps5/main.c` replaces the PBS PS5 program. The shared HTTP server, RTMP bridge and AAC encoder are the ones the PS4 daemon uses.
- When a title change ends capture, the payload reopens it and keeps the RTMP connection. The broadcast ends after 60 seconds without capture.
- Capture is offered at 720p and 1080p. Higher modes need another arbitrator resource and fail on outputs that are not 4K.
- The payload ends when the console enters rest mode, because its sockets do not survive it. A newly sent copy replaces a running one.

## Consequences

- One capture path covers all firmwares, and a new firmware needs a record layout instead of code offsets.
- The capture code runs in host tests against a fake `Avcap2`. Behavior on a console still depends on user reports; `/data/orbiscast/ps5.log` records the firmware and the result of each step for them.
- PS5 code derived from ProsperoSunshine is GPL-3.0-only, so `orbiscast-ps5.elf` as a whole is too.
