<div align="center">

<img src="assets/banner.png" alt="OrbisCast" width="100%" />

**Live-stream a jailbroken PS4 straight to Twitch, YouTube, Bilibili or any RTMP server.**<br>
Hardware H.264 and AAC encoded on the console. No capture card, no PC, no PSN.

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

- 1280×720 at 60 fps from the console's hardware encoder (`libSceAvcap`), no game-thread stalls.
- 48 kHz stereo game audio from a GoldHEN plugin that hooks `sceAudioOutOutput`, encoded to 128 kbps AAC-LC on the console (`vo-aacenc`).
- FLV over RTMP on its own non-blocking thread, with exponential-backoff reconnect.
- Stream keys and the Twitch sign-in are stored on the console with mode `0600`. YouTube sign-in only reads the stream key and keeps no token.
- Native PS4 notifications for ready, live, reconnecting, ended and Remote Play standby.

---

## Firmware Support

| Console / Firmware | Status | Verified Notes |
| --- | --- | --- |
| **PS4 FW 9.00** (`0x09008031`) | **Hardware Verified** | 1280×720 @ 59.9 fps sustained (8h 50m / 1.9M frames), live RTMP push verified with `ffmpeg`/`ffprobe` & Twitch ingest, Remote Play auto-standby |
| **PS4 FW 6.72 / 11.00 / 14.00 / 14.02** | Supported (upstream `PBS-Payload` backend) | Runtime kernel layout discovery + exported `libSceAvcap` read path |
| **PS5** (`orbiscast-ps5.elf`) | **Experimental (Not hardware-tested)** | Built with `ps5-payload-sdk` (`prospero-clang`) + `Avcap2` native video & `pcm_f32le` audio -> on-console `vo-aacenc` AAC-LC + RTMP + Web Studio; ELF headers, symbols, and unit tests verified, awaiting community PS5 hardware reports |

---

## Installation

### Option 1: PS4 `.pkg` App (Recommended)

1. Download `OrbisCast-v<VERSION>.pkg` from [GitHub Releases](https://github.com/thedavidweng/orbiscast/releases) and verify `SHA256SUMS.txt`.
2. Ensure **GoldHEN** is active with **Plugin Loader** and **BinLoader Server (`9090`)** enabled.
3. Install `OrbisCast-v<VERSION>.pkg` via **GoldHEN → Package Installer** (USB or `/data/pkg`) or Remote Package Installer.
4. Launch **OrbisCast** from the PS4 home screen:
   - Installs `orbiscast_audio_tap.prx` into `/data/GoldHEN/plugins/` and registers it in `/data/GoldHEN/plugins.ini`.
   - Starts `orbiscast-daemon.elf` in the background on port `7520`.
   - Opens the OrbisCast app home on the TV.

### Option 2: PS4 Direct Payload (BinLoader `9090`)

Push `orbiscast-daemon.elf` directly to `<PS4_IP>:9090` with `socat`/`nc`, then open `http://<PS4_IP>:7520/` from any browser on your LAN.

### Option 3: PS5 Direct Payload (Experimental — ELF Loader `9021`)

> **Experimental**: `orbiscast-ps5.elf` is cross-compiled with `ps5-payload-sdk` (`prospero-clang`) and verified via ELF/symbol checks and host unit tests, but has **not yet been tested on physical PS5 hardware**. Feedback and logs are welcome in Issues.

1. Download `orbiscast-ps5.elf` from [GitHub Releases](https://github.com/thedavidweng/orbiscast/releases).
2. Send it to your PS5 ELF loader on port `9021`:
   ```sh
   socat -t 99999999 - TCP:<PS5_IP>:9021 < orbiscast-ps5.elf
   ```
3. Open `http://<PS5_IP>:7520/` on your phone, PC, or PS5 browser to sign in to Twitch or YouTube or save your RTMP key and click **Go Live**. PS5 captures both video and `pcm_f32le` system/game audio natively via `Avcap2` (no separate audio plugin required).

---

## Streaming to Twitch / YouTube / Custom RTMP

Open `http://<PS4_IP>:7520/` on a phone or laptop, or use the app home on the TV:

1. Pick **Twitch**, **YouTube**, **Bilibili** or **Custom**.
2. For Twitch or YouTube, choose **Sign in**, then enter the code shown at `twitch.tv/activate` or `google.com/device` on any phone or computer. OrbisCast fetches the channel's stream key, the same one YouTube Studio shows. You can also paste a stream key, and for Bilibili and Custom RTMP that is the only way. The key is saved on the console in `/data/orbiscast/rtmp.cfg` with mode `0600`.
3. Press **Go live**.

The same controls are available over HTTP:

```sh
curl -X POST "http://<PS4_IP>:7520/rtmp/config?url=rtmp://live.twitch.tv/app/<STREAM_KEY>"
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

### PS4 Release Artifacts (`.elf`, `.prx`, `.pkg`)

Requires a Linux/Docker builder with:
- [`ps4-payload-dev/sdk`](https://github.com/ps4-payload-dev/sdk) (`PS4_PAYLOAD_SDK`)
- [`OpenOrbis-PS4-Toolchain`](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) (`OO_PS4_TOOLCHAIN`)
- [`GoldHEN_Plugins_SDK`](https://github.com/GoldHEN/GoldHEN_Plugins_SDK) (`GOLDHEN_SDK`)
- [`vo-aacenc`](https://github.com/mstorsjo/vo-aacenc) cross-compiled with `orbis-clang`

YouTube sign-in needs a Google OAuth client of type **TV and Limited Input** with the YouTube Data API enabled. Pass its ID and secret to the build:

```sh
ORBISCAST_GOOGLE_CLIENT_ID=<CLIENT_ID> ORBISCAST_GOOGLE_CLIENT_SECRET=<CLIENT_SECRET> bash scripts/build-release.sh
```

Outputs `build/ps4/orbiscast-daemon.elf`, `build/ps4/orbiscast_audio_tap.prx`, `build/ps4/OrbisCast-v<VERSION>.pkg`, and `build/ps4/SHA256SUMS.txt`.

---

## Known Limitations

- **Remote Play (Chiaki-ng)**: OrbisCast captures through the same hardware encoder as `SceRemotePlay`, and drives it from inside that process. When a Remote Play client connects (`0x80a70008`), OrbisCast pauses the broadcast and waits in **Standby** with Web Studio still up, then resumes once Remote Play disconnects. OrbisCast does not start while a Remote Play session is already connected; disconnect it first.
- **The daemon runs until the console powers off.** Stopping it tears down the capture inside `SceRemotePlay` and has left Remote Play crashing until a reboot, so OrbisCast offers no way to stop it. Don't kill the payload by other means.
- **GoldHEN BinLoader (`9090`)**: Avoid empty TCP port-scans against port `9090` — GoldHEN's BinLoader exits on a 0-byte connection until toggled in GoldHEN Server Settings.
- **Game Audio Tap (`orbiscast_audio_tap.prx`)**: Only activates inside retail game titles (`CUSA`/`PCAS`/`PCJS`/`PLJS`/`PLJM`/`PLAS`/`PCKS`/`PLKS`), skipping `NPXS*` system apps and homebrew; supports 2ch/8ch `s16` and `float` PCM via both `sceAudioOutOutput` and `sceAudioOutOutputs`, and resolves `libSceNet` dynamically at runtime. Requires GoldHEN **Plugin Loader** enabled.

---

## License & Acknowledgments

Licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)). See [NOTICE](NOTICE) for third-party licenses and upstream acknowledgments. Twitch and YouTube device sign-in follows [BoneCast](https://github.com/Necrosiak/BoneCast). Upstream projects: `seregonwar/PBS-Payload`, `X-F1REBALL-X/HearBridge-PS4`, `X-F1REBALL-X/HearBridge-PS5`, `mstorsjo/vo-aacenc`, `ps4-payload-dev/sdk`, `ps5-payload-dev/sdk`, `OpenOrbis`, and `GoldHEN`.
