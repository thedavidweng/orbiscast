<div align="center">

<img src="assets/banner.png" alt="OrbisCast" width="100%" />

**Stream from a jailbroken PS4 or PS5 straight to Twitch, YouTube, Facebook Live, Restream, Bilibili or any RTMP/RTMPS server.**<br>
PS5 support is experimental.

[![Release](https://img.shields.io/github/v/release/thedavidweng/orbiscast?style=flat-square&color=111214&labelColor=1F2023)](https://github.com/thedavidweng/orbiscast/releases)
[![PS4](https://img.shields.io/badge/PS4-GoldHEN-111214?style=flat-square&labelColor=1F2023)](#firmware-support)
[![PS5](https://img.shields.io/badge/PS5-experimental-111214?style=flat-square&labelColor=1F2023)](#firmware-support)
[![License](https://img.shields.io/badge/license-GPL--3.0-111214?style=flat-square&labelColor=1F2023)](LICENSE)

</div>

<p align="center"><img src="assets/screenshots/web-studio.png" alt="OrbisCast Web Studio while live: preview, upload rate, dropped frames, destination and controller shortcuts" width="100%" /></p>

## What you get

**Web Studio** at `http://<PS4_IP>:7520/` on any phone or laptop on your network. Pick a destination, sign in with Twitch or YouTube or paste a stream key, then go live. While live it shows the preview, uptime, upload rate, dropped frames and game audio, and lets you record on the console, take snapshots, clip and chat on Twitch.

**Quick menu in any game.** Hold `L1 + R1 + Touchpad` to open one compact panel over the game: go live or end, change the Twitch title and category, record, clip. Press `○` to return to the game. Hold `L1 + R1 + L3` to go live or end without opening anything.

<p align="center"><img src="assets/screenshots/quick-menu.png" alt="OrbisCast quick menu over the PS4 screen" width="100%" /></p>

**App home on the TV.** Launching the OrbisCast tile opens a controller-driven home with every setting: destinations, stream info, capture, recordings and shortcuts.

<p align="center"><img src="assets/screenshots/app-home.png" alt="OrbisCast app home on the PS4" width="100%" /></p>

**Under the hood**

- Hardware H.264 video capture (`libSceAvcap` 360p/540p/720p on base/Slim PS4, plus 1080p on PS4 Pro via `sceKernelHasNeoMode`, at 60 fps; `Avcap2` 720p/1080p on PS5) with selectable bitrate presets (1.0–10.0 Mbps, defaulting to 4.5 Mbps on PS4 and 6.0 Mbps on PS5) persisted in `/data/orbiscast/capture.cfg`.
- 48 kHz stereo game audio from a GoldHEN plugin that hooks `sceAudioOutOutput`, encoded to 128 kbps AAC-LC on the console (`vo-aacenc`).
- Headset microphone mixed into the broadcast on PS4, off until you turn it on.
- FLV over RTMP/RTMPS (TLS 1.2 via BearSSL) on its own thread with a 128-slot / 4 MiB A/V ring buffer, `onMetaData` bitrate reporting, and exponential-backoff reconnect.
- Stream keys and the Twitch sign-in are stored on the console with mode `0600`. YouTube sign-in only reads the stream key and keeps no token.
- Native PS4 notifications for ready, startup errors, live, reconnecting, ended and Remote Play standby.

---

## Firmware Support

| Console / Firmware | Status | Verified Notes |
| --- | --- | --- |
| **PS4 FW 9.00** (`0x09008031`) | **Hardware Verified** | 1280×720 @ 59.9 fps sustained (8h 50m / 1.9M frames), live RTMP push verified with `ffmpeg`/`ffprobe` & Twitch ingest, Remote Play auto-standby |
| **PS4 FW 13.52** | **Startup Verified (`v01.02+`)** | Daemon startup confirmed on hardware (`v01.02+` linked with `ps4-payload-dev/sdk` `ec40489`); full RTMP stream and game-audio soak test pending |
| **PS4 FW 6.72 / 11.00 / 14.00 / 14.02** | **Untested on OrbisCast** (upstream `PBS-Payload` verified) | Runtime kernel-layout discovery + exported `libSceAvcap` read path; 14.00/14.02 require `v01.01+` (`v01.00` shipped with SDK v0.9, which stops at 13.50) |
| **PS4 FW 7.00–13.50 / 14.04** | **Experimental (Untested)** | Same runtime `kern_ptrace` / `ACMGR` layout discovery as 9.00–14.02; 14.04 requires `v01.01+` (`ps4-payload-dev/sdk` `ec40489` or newer) |
| **PS5 FW 8.60–14.23** | **Experimental (not tested on a console by this project)** | Sends the same capture requests as ProsperoSunshine, whose users stream on 8.60, 9.60, 10.20, 10.40, 11.20–13.60, 14.10 and 14.23. OrbisCast's own code has run only against a simulated capture service. On 8.60–10.x the bitrate setting selects a quality level, not an exact bitrate |
| **PS5 FW 4.00–4.51** | **Experimental (not tested on a console by this project)** | Capture request reported working on 4.03 by a ProsperoSunshine contributor |
| **PS5 FW 3.x, 5.00–8.40** | **Unproven** | Capture request derived from firmware dumps; no project has a confirmed stream on these versions |

Running OrbisCast on a version that isn't marked verified? [Share your firmware version](https://github.com/thedavidweng/orbiscast/issues/new?template=firmware-report.yml) so others know it works.

---

## Installation

### Option 1: PS4 `.pkg` App (Recommended)

1. Download `OrbisCast-v<VERSION>.pkg` from [GitHub Releases](https://github.com/thedavidweng/orbiscast/releases).
2. Copy it to your PS4 and install it.
3. Open **OrbisCast** from the home screen.
4. For game audio, enable **Plugin Loader** in GoldHEN and launch the game after opening OrbisCast. If the game was already running, close and reopen the game.

If Web Studio shows **Not detected**, check the latest game session in `/data/GoldHEN/orbiscast_plugin.log`. Look for `load:`, `audio: open` (one line per port, with `tapped=`), `audio: streaming=1`, a successful UDP send and `pcm=signal`. `pcm=all-zero` means a port delivered only silence. If a game crashes on launch, close the game, comment out the OrbisCast plugin line in `/data/GoldHEN/plugins.ini` with `;`, then relaunch the game to isolate the plugin. This disables game audio and controller shortcuts. Remove the comment to restore them.

If OrbisCast says it couldn't start, turn on **BinLoader Server** (labeled **Payload Loader** in some GoldHEN versions) in GoldHEN Settings and open it again.

### Option 2: PS4 Direct Payload (for development)

Push `orbiscast-daemon.elf` directly to `<PS4_IP>:9090` with `socat`/`nc`, then open `http://<PS4_IP>:7520/` from any browser on your LAN.

**Troubleshooting direct payload startup:**

- Direct BinLoader pushes do not print output on your PC; watch the PS4 screen for an OrbisCast ready or error notification.
- If port `7520` is already in use, the daemon binds the first free port in `7521`–`7529`, shows the actual port in the ready notification, and logs `Port 7520 busy, serving on <PORT>`.
- Console logs are written to `/data/pbs/ps4/problems.txt` (read the trailing `SUMMARY` line first) and `/data/pbs/ps4/capture.txt`, both readable over GoldHEN FTP.
- If a sign-in, setting or stream key is lost after a restart, open `http://<PS4_IP>:7520/rtmp/status` and look for `store_error`. It names the file operation that failed and its error number.
- If no notification appears and `/data/pbs/ps4/` is never created, the payload exited during `ps4-payload-sdk` startup before `main()` (for example, `v01.00` was linked against SDK v0.9 which does not include offsets above 13.50) or BinLoader was not listening on port `9090`. Avoid port-scanning `9090` before sending (see [Known Limitations](#known-limitations)).

### Option 3: PS5 Direct Payload (Experimental — ELF Loader `9021`)

> **Experimental**: this project has no PS5. `orbiscast-ps5.elf` is tested on a computer against a simulated capture service, not on a console. Please [open an issue](https://github.com/thedavidweng/orbiscast/issues) if it doesn't work and attach `/data/orbiscast/ps5.log`.

The PKG is for PS4 only. On PS5, send the ELF:

1. Download `orbiscast-ps5.elf` from [GitHub Releases](https://github.com/thedavidweng/orbiscast/releases).
2. If OrbisCast `01.06-rc.1` or older has run since the console started, restart the console.
3. Send the file to your PS5 ELF loader on port `9021`:
   ```sh
   socat -t 99999999 - TCP:<PS5_IP>:9021 < orbiscast-ps5.elf
   ```
4. Open the address from the notification (`http://<PS5_IP>:7520/`) on a phone or computer, choose a destination and press **Go live**. Video and game audio need no plugin.

- Remote Play and OrbisCast can't capture at the same time. Disconnect Remote Play first.
- Starting or closing a game interrupts the picture for a moment. The broadcast stays connected.
- Rest mode ends OrbisCast. Send the ELF again after waking the console.
- Sending the ELF again replaces the running copy.
- There is no quick menu or controller shortcut on PS5. Use Web Studio.

---

## Streaming to Twitch / YouTube / Facebook Live / Restream / Custom RTMP

Open `http://<PS4_IP>:7520/` on a phone or laptop, or use the app home on the TV:

1. Pick **Twitch**, **YouTube**, **Facebook**, **Restream**, **Bilibili** or **Custom**.
2. For Twitch or YouTube, choose **Sign in**, then enter the code shown at `twitch.tv/activate` or `google.com/device` on any phone or computer. OrbisCast fetches the channel's stream key, the same one YouTube Studio shows. You can also paste a stream key, and for Facebook Live (from [Facebook Live Producer](https://www.facebook.com/live/producer)), Restream (from [Restream Streaming Setup](https://restream.io/settings/streaming-setup)), Bilibili and Custom RTMP/RTMPS that is the only way. The key is saved on the console in `/data/orbiscast/rtmp.cfg` with mode `0600`.
3. Press **Go live**.

The same controls are available over HTTP:

```sh
curl -X POST --data-raw "rtmp://live.twitch.tv/app/<STREAM_KEY>" "http://<PS4_IP>:7520/rtmp/config"
curl -X POST "http://<PS4_IP>:7520/capture/profile?height=540"
curl -X POST "http://<PS4_IP>:7520/capture/bitrate?kbps=2500"
curl -X POST "http://<PS4_IP>:7520/rtmp/start"
curl "http://<PS4_IP>:7520/rtmp/status"
curl -X POST "http://<PS4_IP>:7520/rtmp/stop"
```

---

## Architecture

```text
[PS4 Game] ──(hardware VCE)──▶ libSceAvcap (720p60 Annex B H.264) ──┐
     │                                                               ├──▶ [orbiscast-daemon.elf :7520]
     └──(sceAudioOutOutput hook)──▶ orbiscast_audio_tap.prx          │      ├── Non-blocking FLV/RTMP 1.0 thread ──▶ Twitch / YouTube / RTMP
                                    (UDP 127.0.0.1:7521 PCM) ──▶ vo-aacenc  └── HTTP Viewer + Recorder + Control API
```

---

## Building from Source

### Host Unit Tests & Gate

```sh
mise run gate
```

The gate needs a C compiler, Python 3 and Node.js 22 or later. It includes `mise run e2e`, which signs in to Twitch and YouTube, pastes stream keys and goes live through the real daemon server, `web/oauth.js` and the console app's requests. The services and the console's capture are faked. It also repeats sign-in on a console that can't store files. It doesn't run on console firmware, so sign in on a real console before a release.

### Release Artifacts (`.elf`, `.prx`, `.pkg`)

`scripts/build-release.sh` builds over SSH on a Docker host, in an image that `scripts/builder/Dockerfile` defines. Build the image on that host once, from `scripts/builder`:

```sh
docker build --platform linux/amd64 -t ps4-stream-builder:latest .
```

Set `PS4_DOCKER_HOST` if the host's SSH name is not `docker`. The image contains:
- [`ps4-payload-dev/sdk`](https://github.com/ps4-payload-dev/sdk) (`PS4_PAYLOAD_SDK`, built from `master` commit `ec40489` or newer for PS4 13.52–14.04 offsets; release `v0.9` stops at 13.50)
- [`OpenOrbis-PS4-Toolchain`](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) (`OO_PS4_TOOLCHAIN`)
- [`GoldHEN_Plugins_SDK`](https://github.com/GoldHEN/GoldHEN_Plugins_SDK) (`GOLDHEN_SDK`)
- [`ps5-payload-dev/sdk`](https://github.com/ps5-payload-dev/sdk) `v0.50` or newer (`PS5_PAYLOAD_SDK`)
- [`vo-aacenc`](https://github.com/mstorsjo/vo-aacenc) cross-compiled with `orbis-clang` and `prospero-clang`

YouTube sign-in needs a Google OAuth client of type **TV and Limited Input** with the YouTube Data API enabled. Pass its ID and secret to the build:

```sh
ORBISCAST_GOOGLE_CLIENT_ID=<CLIENT_ID> ORBISCAST_GOOGLE_CLIENT_SECRET=<CLIENT_SECRET> bash scripts/build-release.sh
```

Outputs `build/ps4/orbiscast-daemon.elf`, `build/ps4/orbiscast_audio_tap.prx`, `build/ps4/OrbisCast-v<VERSION>.pkg`, `build/ps4/orbiscast-ps5.elf`, the fixed-name `build/ps4/orbiscast-ps4.pkg` for package browsers, and `build/ps4/SHA256SUMS.txt`. Upload both PKG files to each GitHub release.

OrbisCast uses PS4-style `XX.YY` versions everywhere rather than semver: GitHub tags are `v01.00`, `v01.01`, …, store listings use `01.00`, `01.01`, …, and the same value is written to the PKG's `APP_VER` and `VERSION`. Homebrew update checkers read those PKG fields directly. Before every release, increment the root `VERSION` file (`01.00`, `01.01`, …, `01.99`, `02.00`); do not maintain a separate display version.

---

## Known Limitations

- **Remote Play (Chiaki-ng) on PS4**: OrbisCast captures through the same hardware encoder as `SceRemotePlay`, and drives it from inside that process. It holds the encoder only while someone is watching, recording or broadcasting. When a Remote Play client connects (`0x80a70008`), OrbisCast ends the broadcast and waits in **Standby** with Web Studio still up. Capture works again once Remote Play disconnects, but you have to go live again yourself. OrbisCast does not start while a Remote Play session is already connected; disconnect it first.
- **The PS4 daemon runs until the console powers off or a newer one replaces it.** To update, install the new PKG and open OrbisCast. Stop any broadcast or recording and disconnect Remote Play first. Don't kill the payload by other means: it shares a system process with BinLoader.
- **GoldHEN BinLoader (`9090`)**: Avoid empty TCP port-scans against port `9090` — GoldHEN's BinLoader exits on a 0-byte connection until toggled in GoldHEN Server Settings.
- **Game Audio Tap (`orbiscast_audio_tap.prx`)**: Accepts title IDs with four uppercase letters and five digits, excluding system apps (`NPXS*`) and OrbisCast itself; mixes the main, BGM and 3D audio ports (voice chat, headset and controller speaker ports are left out); supports mono, stereo and 8ch `s16` and `float` PCM via both `sceAudioOutOutput` and `sceAudioOutOutputs`, and resolves `libSceNet` dynamically at runtime. Requires GoldHEN **Plugin Loader** enabled.

---

## License & Acknowledgments

Licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), except the PS5 capture code derived from ProsperoSunshine, which is GPL-3.0-only. See [NOTICE](NOTICE) for third-party licenses and upstream acknowledgments. Twitch and YouTube device sign-in follows [BoneCast](https://github.com/Necrosiak/BoneCast). Upstream projects: `seregonwar/PBS-Payload`, `Darkatek7/ProsperoSunshine`, `X-F1REBALL-X/HearBridge-PS4`, `X-F1REBALL-X/HearBridge-PS5`, `mstorsjo/vo-aacenc`, `ps4-payload-dev/sdk`, `ps5-payload-dev/sdk`, `OpenOrbis`, and `GoldHEN`.
