# 0002: Capture quality presets, bitrate defaults, and persistence

## Status

Accepted

## Context

OrbisCast previously inherited upstream `PBS-Payload` defaults of 10 Mbps on PS4 and 60 Mbps on PS5, paired with a 32-slot shared A/V ring buffer (~300 ms at 60 fps video plus ~47 fps AAC audio). On typical home or Wi-Fi uplinks below 10 Mbps, a brief network stall filled the ring, forced `wait_keyframe`, and dropped video for up to 2 seconds until the next IDR frame, producing choppy streams. Users also had no bitrate, frame rate, or lower-resolution controls on PS4.

On PS4, `libSceAvcap` (`sceVshAvcapOpenVideoEx`) selects capture resolution and frame rate through RemotePlay profile IDs (`13`–`16` for 360p/540p/720p/1080p at 30 fps; `17`–`20` for 360p/540p/720p/1080p at 60 fps) and gates 1080p behind `sceKernelHasNeoMode()` (PS4 Pro 54 MiB video pool vs base/Slim 24 MiB pool). Live bitrate updates are supported without closing the capture handle via `sceVshAvcapSetInfo(handle, 5, payload_0x2c, 0x2c)`.

## Decision

1. **Expose console-capability-aware resolution, frame rate, and bitrate presets**:
   - Default to 720p60 at 4.5 Mbps (`4500` kbps) on PS4 and 6.0 Mbps (`6000` kbps) on PS5.
   - Probe `sceKernelHasNeoMode()` at PS4 daemon startup: expose `360p / 540p / 720p` on base/Slim PS4 and `360p / 540p / 720p / 1080p` on PS4 Pro, plus `30 fps / 60 fps` (`POST /capture/fps?fps=30|60`), alongside PS5's `720p–2160p` profiles.
   - Offer discrete upload-friendly bitrate presets from 1.0 to 10.0 Mbps (`1000`, `1500`, `2500`, `3500`, `4500`, `6000`, `8000`, `10000` kbps) via `POST /capture/bitrate?kbps=<N>` and `/config.json` (`bitrate_kbps`, `bitrate_max_kbps`, `bitrate_presets`, `fps_options`).
   - On PS4, apply bitrate updates in place via `sceVshAvcapSetInfo(type=5)` with clean stop/close/reopen fallback; apply resolution and frame rate switches via clean stop/close/reopen without tearing down `SceRemotePlay`, preserving monotonic 90 kHz PTS increments across 30/60 fps switches.
2. **Persist capture quality separately from `/oc/settings`**:
   - Store `{height, fps, bitrate_kbps}` in `/data/orbiscast/capture.cfg` (`0600`, atomic rename) instead of `/data/orbiscast/settings.json` so destination changes or OAuth sign-out never overwrite capture settings.
   - Validate persisted height against the console's active capability mask on load, and write `capture.cfg` only after a change succeeds so a failed switch cannot poison the next boot.
3. **Harden the RTMP bridge for slow/jittery uplinks**:
   - Expand the ring from 32 to 128 slots (~1.2 s) with a 4 MiB video byte cap and 16 slots reserved for AAC audio.
   - Emit `videodatarate` and `audiodatarate` in FLV `onMetaData`, and compute `/rtmp/status` `kbps` over a rolling 2-second window.

## Consequences

- Base/Slim PS4 users can drop to `360p30` / `540p30` / `720p30` and 1.0–2.5 Mbps for slow uploads without risking an unpermitted 1080p open; PS4 Pro users automatically unlock `1080p` (`30/60 fps`).
- Bitrate adjustments on PS4 take effect immediately via `SetInfo(5)` without reopening `libSceAvcap` or interrupting capture.
- Resolution, frame rate, and bitrate controls stay uniform across Web Studio, App Home (native XMB and web), and the in-game Quick Menu.

## Amendment: no 30 fps on PS4

On a non-Pro PS4 with firmware 9.00, `OpenVideoEx` refused the 30 fps profiles `13`, `14` and `15` with `0x80a7000a`, and OrbisCast stopped. Setting the source-mode field (`+0x58 = 0xff`) did not help. Profile `19` with the frame-rate fields set to 30 opened, but still produced 60 frames per second.

PS4 therefore captures at 60 fps only and does not offer `/capture/fps`. PS5 keeps the option because it uses a different encoder API. Bring it back on PS4 only with a request that really captures at 30 fps.
