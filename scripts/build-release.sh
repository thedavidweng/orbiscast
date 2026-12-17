#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
PBS_SRC=${PBS_PAYLOAD_DIR:-"$ROOT/../fork/PBS-Payload"}
DOCKER_HOST_SSH=${PS4_DOCKER_HOST:-docker}
OUT_DIR="$ROOT/build/ps4"
VERSION=${ORBISCAST_VERSION:-0.1.0}
APP_VER=${ORBISCAST_APP_VER:-01.00}
CONTENT_ID="IV0000-ORBC00001_00-ORBISCAST0000000"

: "${ORBISCAST_GOOGLE_CLIENT_ID:?Set ORBISCAST_GOOGLE_CLIENT_ID and ORBISCAST_GOOGLE_CLIENT_SECRET to a Google TV and Limited Input OAuth client (see README)}"
: "${ORBISCAST_GOOGLE_CLIENT_SECRET:?Set ORBISCAST_GOOGLE_CLIENT_SECRET (see README)}"
export ORBISCAST_GOOGLE_CLIENT_ID ORBISCAST_GOOGLE_CLIENT_SECRET

if [[ ! -d "$PBS_SRC/payload" ]]; then
  echo "Missing PBS-Payload checkout at $PBS_SRC" >&2
  exit 1
fi

mkdir -p "$OUT_DIR"
TMP_STAGE=$(mktemp -d)
trap 'rm -rf "$TMP_STAGE"' EXIT

cp -R "$PBS_SRC/payload" "$TMP_STAGE/payload"
cp -R "$PBS_SRC/tools" "$TMP_STAGE/tools"
printf '%s\n' "$VERSION" > "$TMP_STAGE/VERSION"
mkdir -p "$TMP_STAGE/payload/src/ps4_stream" "$TMP_STAGE/plugin" "$TMP_STAGE/launcher" "$TMP_STAGE/assets"
cp "$ROOT"/src/rtmp/*.h "$ROOT"/src/rtmp/*.c "$TMP_STAGE/payload/src/ps4_stream/"
cp "$ROOT"/src/audio/*.h "$ROOT"/src/audio/*.c "$TMP_STAGE/payload/src/ps4_stream/"
sed -i.bak 's|\.\./rtmp/rtmp_bridge\.h|rtmp_bridge.h|g' "$TMP_STAGE/payload/src/ps4_stream/aac_udp.c" && rm -f "$TMP_STAGE/payload/src/ps4_stream/aac_udp.c.bak"
cp "$ROOT/plugin/orbiscast_audio_tap.c" "$TMP_STAGE/plugin/"
cp "$ROOT/launcher/main.c" "$TMP_STAGE/launcher/"
cp "$ROOT/assets/icon0.png" "$ROOT/assets/pic1.png" "$TMP_STAGE/assets/"

python3 - "$TMP_STAGE/payload/src/common/http/server.c" \
          "$TMP_STAGE/payload/build.sh" \
          "$TMP_STAGE/payload/src/platform/ps4/system/kernel_write.c" \
          "$TMP_STAGE/payload/web/h264.html" \
          "$ROOT/web/orbiscast_panel.html" \
          "$TMP_STAGE/payload/src/platform/ps4/main.c" \
          "$ROOT/assets/brand/favicon.svg" \
          "$ROOT/web/overlay.html" \
          "$ROOT/web/app.html" \
          "$ROOT/web/oauth.js" \
          "$TMP_STAGE/payload/src/ps4_stream/orbiscast_pages.h" << 'PY'
import os
import re
import sys
import urllib.parse

srv_path, bld_path, kw_path, html_path, panel_path, main_path, favicon_path, overlay_path, app_path, oauth_path, pages_path = sys.argv[1:12]

# 1. Inject OrbisCast RTMP panel into embedded Web UI
html = open(html_path, "r", encoding="utf-8").read()
panel = open(panel_path, "r", encoding="utf-8").read()
assert "<title>" in html and "</title>" in html
html = re.sub(r"<title>.*?</title>", "<title>OrbisCast Web Studio</title>", html, count=1)
icon_anchor = '<link rel="icon" href="'
assert icon_anchor in html
href_start = html.index(icon_anchor) + len(icon_anchor)
assert html.startswith("data:image/png;base64,", href_start)
href_end = html.index('"', href_start)
favicon = "data:image/svg+xml," + urllib.parse.quote(open(favicon_path, "r", encoding="utf-8").read())
html = html[:href_start] + favicon + html[href_end:]
if "<body>" in html:
    html = html.replace("<body>", "<body>\n" + panel, 1)
elif "<body " in html:
    idx = html.index(">", html.index("<body ")) + 1
    html = html[:idx] + "\n" + panel + html[idx:]
else:
    html = panel + html
open(html_path, "w", encoding="utf-8").write(html)

def oc_c_escape(text):
    return text.replace("\\", "\\\\").replace('"', '\\"').replace("\r", "").replace("\n", "\\n").replace("?", r"\?")

overlay = oc_c_escape(open(overlay_path, "r", encoding="utf-8").read())
app = oc_c_escape(open(app_path, "r", encoding="utf-8").read())
oauth = open(oauth_path, "r", encoding="utf-8").read()
for name in ("ORBISCAST_GOOGLE_CLIENT_ID", "ORBISCAST_GOOGLE_CLIENT_SECRET"):
    assert oauth.count("@" + name + "@") == 1
    oauth = oauth.replace("@" + name + "@", os.environ[name])
oauth = oc_c_escape(oauth)
open(pages_path, "w", encoding="utf-8").write(
    "#pragma once\n"
    'static const char OC_OVERLAY_HTML[] = "' + overlay + '";\n'
    'static const char OC_APP_HTML[] = "' + app + '";\n'
    'static const char OC_OAUTH_JS[] = "' + oauth + '";\n'
)

# 2. Ensure FW 9.00 verified SDK copyin fallback in kernel_write.c
kw = open(kw_path, "r", encoding="utf-8").read()
if "has_rep_movsq" not in kw:
    kw_anchor = """  if (find_copyin(&real, &seen, log)) {
    if (log)
      fprintf(log, "kwrite: copyin discovery failed near copyout=%p (%u prologues)\\n",
              (void *)KERNEL_ADDRESS_COPYOUT, seen);
    return -1;
  }"""
    assert kw_anchor in kw
    kw_fix = """  if (find_copyin(&real, &seen, log)) {
    unsigned char sdk_buf[0x100];
    int has_movsq = 0;
    if (seen == 0 && KERNEL_ADDRESS_COPYIN && kernel_copyout(KERNEL_ADDRESS_COPYIN, sdk_buf, sizeof sdk_buf) == 0) {
      for (size_t j = 0; j + sizeof rep_movsq <= sizeof sdk_buf; ++j) {
        if (!memcmp(sdk_buf + j, rep_movsq, sizeof rep_movsq)) { has_movsq = 1; break; }
      }
    }
    if (has_movsq) {
      if (log) fprintf(log, "kwrite: verified SDK copyin (+%lx)\\n", (long)(KERNEL_ADDRESS_COPYIN - KERNEL_ADDRESS_IMAGE_BASE));
      ready = 1;
      return 0;
    }
    if (log)
      fprintf(log, "kwrite: copyin discovery failed near copyout=%p (%u prologues)\\n",
              (void *)KERNEL_ADDRESS_COPYOUT, seen);
    return -1;
  }"""
    kw = kw.replace(kw_anchor, kw_fix, 1)
    open(kw_path, "w", encoding="utf-8").write(kw)

# 3. Wire RTMP bridge + AAC UDP listener + URL decode + /rtmp/* routes in server.c
srv = open(srv_path, "r", encoding="utf-8").read()
inc_anchor = '#include "common/http/recording_storage.h"'
assert inc_anchor in srv
url_dec_helper = """
#include "ps4_stream/rtmp_bridge.h"
#include "ps4_stream/aac_udp.h"
#include "ps4_stream/orbiscast_pages.h"
#include <fcntl.h>
static size_t oc_urldecode(const char *src, char *dst, size_t cap) {
  size_t di = 0;
  for (size_t si = 0; src[si] && di + 1 < cap; si++) {
    if (src[si] == '%' && src[si + 1] && src[si + 2]) {
      char hx[3] = {src[si + 1], src[si + 2], 0};
      dst[di++] = (char)strtol(hx, NULL, 16);
      si += 2;
    } else if (src[si] == '+') {
      dst[di++] = ' ';
    } else {
      dst[di++] = src[si];
    }
  }
  dst[di] = '\\0';
  return di;
}
static int oc_write_settings(const char *data, size_t len) {
  mkdir("/data/orbiscast", 0755);
  const char *tmp_path = "/data/orbiscast/settings.json.tmp";
  int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return -1;
  if (fchmod(fd, 0600) != 0) {
    close(fd);
    unlink(tmp_path);
    return -1;
  }
  size_t off = 0;
  while (off < len) {
    ssize_t written = write(fd, data + off, len - off);
    if (written <= 0) {
      close(fd);
      unlink(tmp_path);
      return -1;
    }
    off += (size_t)written;
  }
  if (close(fd) != 0 || rename(tmp_path, "/data/orbiscast/settings.json") != 0) {
    unlink(tmp_path);
    return -1;
  }
  return 0;
}"""
srv = srv.replace(inc_anchor, inc_anchor + url_dec_helper, 1)

request_anchor = "  char request[4096], method[12], path[1024]; size_t used = 0;"
assert request_anchor in srv
srv = srv.replace(request_anchor, "  char request[8192], method[12], path[6163]; size_t used = 0;", 1)
scan_anchor = '  if (sscanf(request, "%11s %1023s", method, path) != 2) goto done;'
assert scan_anchor in srv
srv = srv.replace(scan_anchor, '  if (sscanf(request, "%11s %6162s", method, path) != 2) goto done;', 1)

pub_anchor = "    } else { live.rec_frames++; live.rec_bytes += length; }\n  }\n  pthread_cond_broadcast(&live.changed);\n  pthread_mutex_unlock(&live.lock);"
assert pub_anchor in srv
feed_snippet = """    } else { live.rec_frames++; live.rec_bytes += length; }
  }
  ps4_rtmp_bridge_feed_video(data, length, pts, frame->key);
  pthread_cond_broadcast(&live.changed);
  pthread_mutex_unlock(&live.lock);"""
srv = srv.replace(pub_anchor, feed_snippet, 1)

audio_pub_anchor = "int pbs_audio_publish(const void *data, size_t length, uint32_t pts) {\n  if (!length || length > AUDIO_MAX) return -1;"
assert audio_pub_anchor in srv
srv = srv.replace(
    audio_pub_anchor,
    audio_pub_anchor + "\n  orbiscast_audio_feed_f32le(data, length);",
    1,
)

route_anchor = '  else if (!strcmp(method, "GET") && !strcmp(path, "/status.json")) status(fd);'
assert route_anchor in srv
rtmp_routes = route_anchor + """
  else if (!strcmp(method, "GET") && !strcmp(path, "/rtmp/status")) {
    char j[320];
    size_t jn = ps4_rtmp_bridge_status_json(j, sizeof(j));
    reply(fd, "application/json", j, jn);
  } else if (!strcmp(method, "GET") && !strcmp(path, "/overlay")) {
    reply(fd, "text/html; charset=utf-8", OC_OVERLAY_HTML, sizeof(OC_OVERLAY_HTML) - 1);
  } else if (!strcmp(method, "GET") && !strcmp(path, "/app")) {
    reply(fd, "text/html; charset=utf-8", OC_APP_HTML, sizeof(OC_APP_HTML) - 1);
  } else if (!strcmp(method, "GET") && !strcmp(path, "/oc/oauth.js")) {
    reply(fd, "text/javascript; charset=utf-8", OC_OAUTH_JS, sizeof(OC_OAUTH_JS) - 1);
  } else if (!strcmp(method, "GET") && !strcmp(path, "/oc/settings")) {
    FILE *settings_file = fopen("/data/orbiscast/settings.json", "rb");
    if (!settings_file) {
      reply(fd, "application/json", "{}", 2);
    } else {
      char settings[2048];
      size_t settings_len = fread(settings, 1, sizeof(settings), settings_file);
      fclose(settings_file);
      reply(fd, "application/json", settings, settings_len);
    }
  } else if (!strcmp(method, "POST") && !strncmp(path, "/oc/settings?data=", 18)) {
    char decoded[2050];
    size_t decoded_len = oc_urldecode(path + 18, decoded, sizeof(decoded));
    if (decoded_len <= 2048 && decoded[0] == '{' && oc_write_settings(decoded, decoded_len) == 0) {
      reply(fd, "application/json", "{\\"ok\\":true}", 11);
    } else {
      reply(fd, "application/json", "{\\"ok\\":false}", 12);
    }
  } else if (!strcmp(method, "POST") && !strncmp(path, "/rtmp/config?url=", 17)) {
    char decoded[512];
    oc_urldecode(path + 17, decoded, sizeof(decoded));
    int rc = ps4_rtmp_bridge_set_config(decoded);
    if (rc == 0) reply(fd, "application/json", "{\\"ok\\":true}", 11);
    else reply(fd, "application/json", "{\\"ok\\":false}", 12);
  } else if (!strcmp(method, "POST") && (!strcmp(path, "/rtmp/start") || !strncmp(path, "/rtmp/start?url=", 16))) {
    if (ps4_rtmp_bridge_is_standby()) {
      reply(fd, "application/json", "{\\"ok\\":false}", 12);
    } else {
    int w = 1280, h = 720, f = 60;
    unsigned char sps[128], pps[128];
    size_t sps_len = 0, pps_len = 0;
    char decoded[512] = {0};
    if (!strncmp(path, "/rtmp/start?url=", 16)) oc_urldecode(path + 16, decoded, sizeof(decoded));
    pthread_mutex_lock(&live.lock);
    if (live.width > 0) w = live.width;
    if (live.height > 0) h = live.height;
    if (live.fps > 0) f = live.fps;
    if (live.sps_len > 0 && live.sps_len <= sizeof sps) { memcpy(sps, live.sps, live.sps_len); sps_len = live.sps_len; }
    if (live.pps_len > 0 && live.pps_len <= sizeof pps) { memcpy(pps, live.pps, live.pps_len); pps_len = live.pps_len; }
    live.key_request = 1;
    pthread_mutex_unlock(&live.lock);
    if (sps_len > 0 && pps_len > 0) ps4_rtmp_bridge_set_sps_pps(sps, sps_len, pps, pps_len);
    orbiscast_audio_udp_start(ORBISCAST_AUDIO_UDP_PORT);
    int rc = ps4_rtmp_bridge_start(decoded[0] ? decoded : NULL, w, h, f, ORBISCAST_AUDIO_RATE, ORBISCAST_AUDIO_CHANNELS);
    if (rc == 0) reply(fd, "application/json", "{\\"ok\\":true}", 11);
    else reply(fd, "application/json", "{\\"ok\\":false}", 12);
    }
  } else if (!strcmp(method, "POST") && !strcmp(path, "/rtmp/stop")) {
    ps4_rtmp_bridge_stop();
    reply(fd, "application/json", "{\\"ok\\":true}", 11);
  }"""
srv = srv.replace(route_anchor, rtmp_routes, 1)

stop_anchor = "void pbs_h264_server_stop(void) {"
assert stop_anchor in srv
srv = srv.replace(stop_anchor, stop_anchor + "\n  ps4_rtmp_bridge_stop();\n  orbiscast_audio_udp_stop();", 1)
# Exiting the daemon runs the capture teardown inside SceRemotePlay, which left
# Remote Play crashing until the console rebooted. Remove the HTTP route that
# exits the daemon; it keeps running until the console powers off.
stop_route = """  } else if (!strcmp(method, "POST") && !strcmp(path, "/stop")) {
    reply(fd, "application/json", "{}", 2);
    pbs_h264_server_stop();
"""
assert stop_route in srv
srv = srv.replace(stop_route, "", 1)
open(srv_path, "w", encoding="utf-8").write(srv)

# 4. Add OrbisCast sources + vo-aacenc flags to payload/build.sh (both PS4 & PS5)
bld = open(bld_path, "r", encoding="utf-8").read()
src_anchor = '"$root/src/common/http/server.c"'
assert src_anchor in bld
bld = bld.replace(
    src_anchor,
    src_anchor + ' "$root/src/ps4_stream/amf0.c" "$root/src/ps4_stream/h264_flv.c" "$root/src/ps4_stream/rtmp_client.c" "$root/src/ps4_stream/rtmp_bridge.c" "$root/src/ps4_stream/aac_udp.c" "${VO_AACENC_LIB:-/opt/vo-aacenc/lib/libvo-aacenc.a}"',
)
bld = bld.replace(
    'includes=(-I"$root/src" -I"$root/build/generated")',
    'includes=(-I"$root/src" -I"$root/build/generated" -I/opt/vo-aacenc/include -DORBISCAST_HAS_VO_AACENC=1 -DORBISCAST_PS4_NOTIFY=1)',
    1,
)
open(bld_path, "w", encoding="utf-8").write(bld)

# 5. Remote Play auto-standby & auto-resume in PS4 main.c
m = open(main_path, "r", encoding="utf-8").read()
m_inc = '#include "common/http/server.h"'
assert m_inc in m
m = m.replace(m_inc, m_inc + '\n#include "ps4_stream/rtmp_bridge.h"', 1)

m_var = "  unsigned retries = 0;"
assert m_var in m
m = m.replace(m_var, "  unsigned retries = 0;\n  int rp_standby = 0;", 1)

m_open = """  if (rc < 0 || !handle) {
    /* libSceAvcap may reserve its capture-ID bitmap before the IPC open"""
assert m_open in m
m_open_fix = """  if (((uint32_t)rc == 0x80a70008u || (rp_standby && (uint32_t)rc == 0x80a7000au)) && !handle && server_ready && pbs_h264_server_running()) {
    if (!rp_standby) {
      fprintf(log, "Avcap busy (%08x); entering Remote Play standby\\n", (unsigned)rc);
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
    }
    for (int w = 0; w < 10 && pbs_h264_server_running(); w++) usleep(200000);
    if (pbs_h264_server_running()) goto capture_open;
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
""" + m_open
m = m.replace(m_open, m_open_fix, 1)

m_ready = "  server_ready = 1;"
assert m_ready in m
m = m.replace(
    m_ready,
    """  if (!server_ready) {
    ps4_rtmp_bridge_notify("OrbisCast is ready. Hold L1+R1+Touchpad in a game for the quick menu.");
  }
  server_ready = 1;
  if (rp_standby) {
    fprintf(log, "Remote Play ended; Avcap capture resumed\\n");
    rp_standby = 0;
    retries = 0;
    ps4_rtmp_bridge_set_standby(0);
  }""",
    1,
)

m_read = """    if (rc < 0) {
      fprintf(log, "Remote ReadVideo failed rc=%08x; ending capture before further target calls\\n","""
assert m_read in m
m_read_fix = """    if ((uint32_t)rc == 0x80a70008u) {
      fprintf(log, "Avcap preempted by Remote Play (0x80a70008); entering standby\\n");
      ps4_rtmp_bridge_stop();
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
      needs_restart = 1;
      break;
    }
""" + m_read
m = m.replace(m_read, m_read_fix, 1)

m_retry = """  if ((server_ready && !pbs_h264_server_running()) || retries >= 3 ||
      (deadline && milliseconds() >= deadline)) {"""
assert m_retry in m
m_retry_fix = """  if (rp_standby) {
    pbs_h264_discontinuity();
    while (pbs_h264_server_running() && (!deadline || milliseconds() < deadline)) {
      unsigned char native_rp = 1;
      int rp_rc = pbs_ps4_remoteplay_status(&native_rp);
      if (rp_rc >= 0 && native_rp == 0) {
        for (int w = 0; w < 5 && pbs_h264_server_running(); w++) usleep(200000);
        if (!pbs_h264_server_running()) break;
        if (initialized) {
          int trc = pbs_ps4_term();
          fprintf(log, "Standby Term -> %08x\\n", trc);
          initialized = 0;
        }
        int irc = pbs_ps4_init();
        fprintf(log, "Standby Re-Init -> %08x\\n", irc);
        if (irc == 0) {
          initialized = 1;
          goto capture_open;
        }
      }
      for (int w = 0; w < 5 && pbs_h264_server_running(); w++) usleep(200000);
    }
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
""" + m_retry
m = m.replace(m_retry, m_retry_fix, 1)
open(main_path, "w", encoding="utf-8").write(m)
PY

tar -C "$TMP_STAGE" -czf - VERSION payload tools plugin launcher assets | ssh -o BatchMode=yes "$DOCKER_HOST_SSH" "
  set -euo pipefail
  docker run --rm -v /tmp/orbiscast-rel:/work ps4-stream-builder:latest bash -c 'rm -rf /work/* && chmod 777 /work' 2>/dev/null || mkdir -p /tmp/orbiscast-rel
  tar -xzf - -C /tmp/orbiscast-rel
  docker run --rm -v /tmp/orbiscast-rel:/work \
    -e PS4_PAYLOAD_SDK=/opt/ps4-payload-sdk/ps4-payload-sdk \
    -e PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk/ps5-payload-sdk \
    -e OO_PS4_TOOLCHAIN=/opt/OpenOrbis-PS4-Toolchain/OpenOrbis/PS4Toolchain \
    -e GOLDHEN_SDK=/opt/GoldHEN_Plugins_SDK \
    -e DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 \
    ps4-stream-builder:latest bash -c '
      set -euo pipefail
      mkdir -p /work/out /work/stage/sce_sys/about /work/stage/sce_module

      echo \"=== [1/4] Building orbiscast-daemon.elf (PS4) ===\"
      VO_AACENC_LIB=/opt/vo-aacenc/lib/libvo-aacenc.a bash payload/build.sh ps4 stream
      cp payload/build/ps4/pbs-remote-stream.elf /work/out/orbiscast-daemon.elf

      echo \"=== [2/4] Building orbiscast_audio_tap.prx (PS4) ===\"
      TC=\$OO_PS4_TOOLCHAIN
      GH=\$GOLDHEN_SDK
      clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall -Wextra \
        -D__FINAL__=1 -D__USE_PRINTF__ -D_BSD_SOURCE=1 -D__BSD_VISIBLE=1 -D__PS4__=1 -DOO=1 -D__OPENORBIS__=1 \
        -isysroot \$TC -isystem \$TC/include -I\$GH/include \
        -c /work/plugin/orbiscast_audio_tap.c -o /work/out/audio_tap.o
      ld.lld -m elf_x86_64 -pie -e _init --script \$TC/link.x --eh-frame-hdr \
        -L\$TC/lib -L\$GH \
        /work/out/audio_tap.o \$GH/build/crtprx.o \$GH/libGoldHEN_Hook.a \
        -lSceLibcInternal -lkernel -lSceSysmodule \
        -o /work/out/audio_tap.elf
      \$TC/bin/linux/create-fself -in /work/out/audio_tap.elf --out /work/out/audio_tap.oelf --lib /work/out/orbiscast_audio_tap.prx --paid 0x3800000000000011

      echo \"=== [3/4] Building OrbisCast .pkg (PS4) ===\"
      clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall -Wextra \
        -isysroot \$TC -isystem \$TC/include \
        -c /work/launcher/main.c -o /work/out/launcher.o
      ld.lld -m elf_x86_64 -pie --script \$TC/link.x --eh-frame-hdr \
        -L\$TC/lib /work/out/launcher.o \$TC/lib/crt1.o \
        -lc -lkernel -lSceNet -lSceUserService -lSceSystemService -lSceSysmodule -lSceCommonDialog -lSceWebBrowserDialog -lSceMsgDialog -lSceVideoOut \
        -o /work/out/launcher.elf
      \$TC/bin/linux/create-fself -in /work/out/launcher.elf --out /work/out/launcher.oelf --eboot /work/stage/eboot.bin --paid 0x3800000000000011

      PKGT=\$TC/bin/linux/PkgTool.Core
      \$PKGT sfo_new /work/stage/sce_sys/param.sfo
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo APP_TYPE --type Integer --maxsize 4 --value 1
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo APP_VER --type Utf8 --maxsize 8 --value $APP_VER
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo ATTRIBUTE --type Integer --maxsize 4 --value 0
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo CATEGORY --type Utf8 --maxsize 4 --value gd
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo CONTENT_ID --type Utf8 --maxsize 48 --value $CONTENT_ID
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo SYSTEM_VER --type Integer --maxsize 4 --value 0
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo TITLE --type Utf8 --maxsize 128 --value OrbisCast
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo TITLE_ID --type Utf8 --maxsize 12 --value ORBC00001
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo VERSION --type Utf8 --maxsize 8 --value 01.00

      cp /work/assets/icon0.png /work/stage/sce_sys/icon0.png
      cp /work/assets/pic1.png /work/stage/sce_sys/pic1.png
      cp \$TC/src/modules/libc.prx /work/stage/sce_module/libc.prx
      cp \$TC/src/modules/libSceFios2.prx /work/stage/sce_module/libSceFios2.prx
      cp \$TC/samples/dialogs/sce_sys/about/right.sprx /work/stage/sce_sys/about/right.sprx
      cp /work/out/orbiscast-daemon.elf /work/stage/orbiscast-daemon.elf
      cp /work/out/orbiscast_audio_tap.prx /work/stage/orbiscast_audio_tap.prx

      \$TC/bin/linux/create-gp4 -out /work/stage/pkg.gp4 --content-id=$CONTENT_ID \
        --files \"eboot.bin sce_sys/param.sfo sce_sys/icon0.png sce_sys/pic1.png sce_sys/about/right.sprx sce_module/libc.prx sce_module/libSceFios2.prx orbiscast-daemon.elf orbiscast_audio_tap.prx\"
      (cd /work/stage && \$PKGT pkg_build /work/stage/pkg.gp4 /work/out)
      mv /work/out/$CONTENT_ID.pkg /work/out/OrbisCast-v$VERSION.pkg
      \$PKGT pkg_validate /work/out/OrbisCast-v$VERSION.pkg

      echo \"=== [4/4] Building orbiscast-ps5.elf (PS5 Experimental) ===\"
      VO_AACENC_LIB=/opt/vo-aacenc/lib/libvo-aacenc-ps5.a bash payload/build.sh ps5 stream
      cp payload/build/ps5/pbs.elf /work/out/orbiscast-ps5.elf
      readelf -h /work/out/orbiscast-ps5.elf | grep -E \"Class:|Data:|OS/ABI:|Type:|Machine:|Entry point\"
      \$PS5_PAYLOAD_SDK/bin/llvm-nm /work/out/orbiscast-ps5.elf | grep -E \"ps4_rtmp_bridge_start|orbiscast_audio_feed_f32le|voGetAACEncAPI\" | head -n 10

      ls -lh /work/out/orbiscast-daemon.elf /work/out/orbiscast_audio_tap.prx /work/out/OrbisCast-v$VERSION.pkg /work/out/orbiscast-ps5.elf
    '
"

scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/orbiscast-daemon.elf" "$OUT_DIR/"
scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/orbiscast_audio_tap.prx" "$OUT_DIR/"
scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/OrbisCast-v$VERSION.pkg" "$OUT_DIR/"
scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/orbiscast-ps5.elf" "$OUT_DIR/"
(cd "$OUT_DIR" && shasum -a 256 orbiscast-daemon.elf orbiscast_audio_tap.prx "OrbisCast-v$VERSION.pkg" orbiscast-ps5.elf > SHA256SUMS.txt)
cat "$OUT_DIR/SHA256SUMS.txt"
