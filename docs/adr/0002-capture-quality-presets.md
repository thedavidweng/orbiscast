# 0002: Capture quality presets, bitrate defaults, and persistence

## Status

Accepted

## Context

OrbisCast previously inherited upstream `PBS-Payload` defaults of 10 Mbps on PS4 and 60 Mbps on PS5, paired with a 32-slot shared A/V ring buffer (~300 ms at 60 fps video plus ~47 fps AAC audio). On typical home or Wi-Fi uplinks below 10 Mbps, a brief network stall filled the ring, forced `wait_keyframe`, and dropped video for up to 2 seconds until the next IDR frame, producing choppy streams. Users also had no bitrate control and PS4 returned HTTP 501 for `/capture/profile`.

On PS4, `OpenVideoEx` failure (`rc < 0 || !handle`) quarantines the capture slot for the remainder of the session to avoid poisoning `libSceAvcap` or breaking `SceRemotePlay`. Only profile `19` (720p60) is hardware-verified across PS4 consoles; lower resolution profiles (360p/540p) are not yet mapped in `PBS-Payload`, and profile `20` (1080p60) exceeds the base PS4 video-core budget.

## Decision

1. **Lower broadcast defaults and expose console-style bitrate presets**:
   - Default to 4.5 Mbps (`4500` kbps) on PS4 and 6.0 Mbps (`6000` kbps) on PS5.
   - Offer discrete upload-friendly presets from 1.0 to 10.0 Mbps (`1000`, `1500`, `2500`, `3500`, `4500`, `6000`, `8000`, `10000` kbps) via `POST /capture/bitrate?kbps=<N>` and `/config.json` (`bitrate_kbps`, `bitrate_max_kbps`, `bitrate_presets`), applied through a clean capture stop/close/reopen cycle without tearing down `SceRemotePlay`.
   - Keep PS4 `profile_mask` restricted to verified 720p (`1u`) until lower PS4 profiles or Neo-safe 1080p profiles are hardware-verified, while keeping the resolution selector dynamic across `/config.json` `resolutions` (so PS5 exposes 720p/1080p/1440p/2160p and future verified PS4 profiles plug in without UI or API changes).
2. **Persist capture quality separately from `/oc/settings`**:
   - Store `{height, bitrate_kbps}` in `/data/orbiscast/capture.cfg` (`0600`, atomic rename) instead of `/data/orbiscast/settings.json` so destination changes or OAuth sign-out never overwrite capture settings.
   - Write `capture.cfg` only after a capture reopen succeeds so a failed switch cannot poison the next boot.
3. **Harden the RTMP bridge for slow/jittery uplinks**:
   - Expand the ring from 32 to 128 slots (~1.2 s) with a 4 MiB video byte cap and 16 slots reserved for AAC audio.
   - Emit `videodatarate` and `audiodatarate` in FLV `onMetaData`, and compute `/rtmp/status` `kbps` over a rolling 2-second window.

## Consequences

- Low-bandwidth users can drop encoder output down to 1.0–2.5 Mbps directly from Broadcast settings, Quick Menu, or Web Studio without touching `SceRemotePlay` teardown.
- PS4 avoids risking `OpenVideoEx` quarantine from unverified resolution profiles while still giving a unified Resolution + Bitrate UI across PS4 and PS5.
- Adding 360p/540p or verified PS4 Pro 1080p later only requires extending the PS4 request builder and `profile_mask`.
