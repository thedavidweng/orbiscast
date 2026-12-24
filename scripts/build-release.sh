#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
PBS_SRC=${PBS_PAYLOAD_DIR:-"$ROOT/../fork/PBS-Payload"}
DOCKER_HOST_SSH=${PS4_DOCKER_HOST:-docker}
OUT_DIR="$ROOT/build/ps4"
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
APP_VER=$VERSION
CONTENT_ID="IV0000-ORBC00001_00-ORBISCAST0000000"

if [[ ! "$VERSION" =~ ^[0-9]{2}\.[0-9]{2}$ ]]; then
  echo "VERSION must be numeric XX.YY; got '$VERSION'" >&2
  exit 1
fi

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
mkdir -p "$TMP_STAGE/payload/src/ps4_stream" "$TMP_STAGE/plugin" "$TMP_STAGE/launcher" "$TMP_STAGE/assets" "$TMP_STAGE/web" "$TMP_STAGE/third_party" "$TMP_STAGE/scripts"
cp "$ROOT"/src/stream_target.h "$ROOT"/src/stream_target.c "$ROOT"/src/capture_quality.h "$ROOT"/src/capture_quality.c "$TMP_STAGE/payload/src/ps4_stream/"
cp "$ROOT"/src/rtmp/*.h "$ROOT"/src/rtmp/*.c "$TMP_STAGE/payload/src/ps4_stream/"
cp "$ROOT"/src/audio/*.h "$ROOT"/src/audio/*.c "$TMP_STAGE/payload/src/ps4_stream/"
cp -R "$ROOT/third_party/bearssl" "$TMP_STAGE/third_party/"
cp "$ROOT/scripts/build-bearssl.sh" "$TMP_STAGE/scripts/"
sed -i.bak 's|\.\./rtmp/rtmp_bridge\.h|rtmp_bridge.h|g' "$TMP_STAGE/payload/src/ps4_stream/aac_udp.c" && rm -f "$TMP_STAGE/payload/src/ps4_stream/aac_udp.c.bak"
cp "$ROOT/src/audio/tap_ports.h" "$ROOT/plugin/orbiscast_audio_tap.c" "$TMP_STAGE/plugin/"
cp "$ROOT/launcher/main.c" "$ROOT/launcher/xmb_gfx.h" "$ROOT/launcher/xmb_ui.h" "$ROOT/launcher/stb_truetype.h" "$TMP_STAGE/launcher/"
cp "$ROOT/assets/icon0.png" "$ROOT/assets/pic1.png" "$ROOT/assets/fonts/inter-regular.ttf" "$ROOT/assets/fonts/inter-semibold.ttf" "$TMP_STAGE/assets/"

python3 - "$TMP_STAGE/payload/src/common/http/server.c" \
          "$TMP_STAGE/payload/src/common/http/server.h" \
          "$TMP_STAGE/payload/src/common/media/profiles.h" \
          "$TMP_STAGE/payload/build.sh" \
          "$TMP_STAGE/payload/src/platform/ps4/system/kernel_write.c" \
          "$TMP_STAGE/payload/src/platform/ps4/system/layout.c" \
          "$TMP_STAGE/payload/src/platform/ps4/capture/remote.h" \
          "$TMP_STAGE/payload/src/platform/ps4/capture/remote.c" \
          "$TMP_STAGE/payload/web/h264.html" \
          "$ROOT/web/orbiscast_panel.html" \
          "$TMP_STAGE/payload/src/platform/ps4/main.c" \
          "$TMP_STAGE/payload/src/platform/ps5/main.c" \
          "$ROOT/assets/brand/favicon.svg" \
          "$ROOT/web/overlay.html" \
          "$ROOT/web/app.html" \
          "$ROOT/web/oauth.js" \
          "$TMP_STAGE/payload/src/ps4_stream/orbiscast_pages.h" \
          "$VERSION" \
          "$TMP_STAGE/web" << 'PY'
import os
import re
import sys
import urllib.parse

srv_path, srv_h_path, profiles_path, bld_path, kw_path, layout_path, rem_h_path, rem_c_path, html_path, panel_path, main_path, main5_path, favicon_path, overlay_path, app_path, oauth_path, pages_path, app_version, web_stage_dir = sys.argv[1:20]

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

overlay_raw = open(overlay_path, "r", encoding="utf-8").read()
app_raw = open(app_path, "r", encoding="utf-8").read()
oauth_raw = open(oauth_path, "r", encoding="utf-8").read()
for name in ("ORBISCAST_GOOGLE_CLIENT_ID", "ORBISCAST_GOOGLE_CLIENT_SECRET"):
    assert oauth_raw.count("@" + name + "@") == 1
    oauth_raw = oauth_raw.replace("@" + name + "@", os.environ[name])
open(os.path.join(web_stage_dir, "index.html"), "w", encoding="utf-8").write(html)
open(os.path.join(web_stage_dir, "overlay.html"), "w", encoding="utf-8").write(overlay_raw)
open(os.path.join(web_stage_dir, "app.html"), "w", encoding="utf-8").write(app_raw)
open(os.path.join(web_stage_dir, "oauth.js"), "w", encoding="utf-8").write(oauth_raw)
overlay = oc_c_escape(overlay_raw)
app = oc_c_escape(app_raw)
oauth = oc_c_escape(oauth_raw)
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

# 2b. Harden PS4 runtime layout discovery in layout.c:
# - Accept 6-byte "mov eax, 1; ret" ACMGR stubs alongside 3-byte and 8-byte forms.
# - Accept the exact 6-NOP credential branch variant written by ps4-payload-dev/elfldr
#   on 7.00-14.04 (mirrors allow_672_nop for 6.72).
lay = open(layout_path, "r", encoding="utf-8").read()
if "\\xb8\\x01\\x00\\x00\\x00\\xc3" not in lay:
    acmgr_anchor = '  if (!memcmp(stub,"\\xb0\\x01\\xc3",3)) return 3;\n'
    assert acmgr_anchor in lay
    lay = lay.replace(
        acmgr_anchor,
        acmgr_anchor + '  if (!memcmp(stub,"\\xb8\\x01\\x00\\x00\\x00\\xc3",6)) return 6;\n',
        1,
    )
if "allow_nop[]" not in lay:
    allow_anchor = '_Static_assert(sizeof allow_mask == sizeof allow_pattern, "allow signature mask");\n'
    assert allow_anchor in lay
    allow_nop_def = """static const unsigned char allow_nop[] =
  "\\x83\\xf8\\x2a\\x77\\x1c\\x48\\xb8\\x36\\x10\\x00\\x00\\x7e\\x02\\x00\\x00"
  "\\x4c\\x0f\\xa3\\xe0\\x0f\\x83\\x02\\x02\\x00\\x00\\x85\\xdb\\x90\\x90\\x90\\x90\\x90\\x90"
  "\\x4c\\x8b\\xb5\\xb8\\xfe\\xff\\xff\\x49\\x8b\\x46\\x08\\x48\\x8b\\x78\\x40\\xe8\\x49\\xc4\\x04\\x00";
static const char allow_nop_mask[] =
  "xxx??xxxxxxxxxxxxxxxx????xxxxxxxxxxx????xxxxxxxxx????";
_Static_assert(sizeof allow_nop == sizeof allow_pattern, "allow NOP signature");
_Static_assert(sizeof allow_nop_mask == sizeof allow_nop, "allow NOP mask");
"""
    lay = lay.replace(allow_anchor, allow_anchor + allow_nop_def, 1)
    sig_anchor = '  {allow_pattern, allow_mask, sizeof allow_pattern-1, PBS_PS4_LAYOUT_GENERIC},\n'
    assert sig_anchor in lay
    lay = lay.replace(
        sig_anchor,
        sig_anchor + '  {allow_nop, allow_nop_mask, sizeof allow_nop-1, PBS_PS4_LAYOUT_GENERIC},\n',
        1,
    )
# Bound worker code-cave search strictly to executable PT_LOAD and allow mmap->RX fallback
# so a second worker boot can never wander past .text into non-executable .data memory.
caps_anchor = "  out->worker_caps=PBS_PS4_WORKER_CAVE_LEGACY;\n"
assert caps_anchor in lay
lay = lay.replace(
    caps_anchor,
    "  out->worker_caps=PBS_PS4_WORKER_CAVE_EXEC | PBS_PS4_WORKER_MMAP;\n",
    1,
)
open(layout_path, "w", encoding="utf-8").write(lay)

# 2c. Add in-place Avcap request re-acquisition over the existing worker thread
# so Remote Play standby recovery never tears down or re-injects into SceRemotePlay.
rem_h = open(rem_h_path, "r", encoding="utf-8").read()
rem_h_anchor = "int pbs_ps4_remote_status(unsigned char *status);"
assert rem_h_anchor in rem_h
rem_h = rem_h.replace(
    rem_h_anchor,
    rem_h_anchor + "\nint pbs_ps4_remote_reacquire(void);\nint pbs_ps4_remote_set_bitrate(void *handle, int bitrate_kbps, int fps);",
    1,
)
open(rem_h_path, "w", encoding="utf-8").write(rem_h)

rem_c = open(rem_c_path, "r", encoding="utf-8").read()
rem_c_inc_anchor = '#include "platform/ps4/capture/request.h"'
assert rem_c_inc_anchor in rem_c
rem_c = rem_c.replace(rem_c_inc_anchor, rem_c_inc_anchor + '\n#include "ps4_stream/capture_quality.h"', 1)
rem_ready_anchor = """  int full_hd = profile == 2 || profile == 20 || profile == 24;
  uint16_t width = full_hd ? 1920 : 1280;
  uint16_t height = full_hd ? 1080 : 720;"""
assert rem_ready_anchor in rem_c
rem_c = rem_c.replace(
    rem_ready_anchor,
    """  uint16_t width = 1280;
  uint16_t height = 720;
  switch (profile) {
    case 13: case 17: width = 640; height = 360; break;
    case 14: case 18: width = 960; height = 540; break;
    case 15: case 19: width = 1280; height = 720; break;
    case 2: case 16: case 20: case 24: width = 1920; height = 1080; break;
    default: break;
  }""",
    1,
)
rem_info_anchor = "int pbs_ps4_remote_info(void *handle, unsigned type, void *out, size_t size) {"
assert rem_info_anchor in rem_c
rem_set_bitrate = """int pbs_ps4_remote_set_bitrate(void *handle, int bitrate_kbps, int fps) {
  if (!remote_ready() || !handle || !fn_set_info) return -1;
  uint32_t payload[PS4_CAPTURE_BITRATE_SETINFO_WORDS];
  if (ps4_capture_build_bitrate_setinfo(payload, bitrate_kbps, fps)) return -1;
  if (pbs_inject_write_at(&ctx, ctx.scratch + PBS_PS4R_INFO_OFF, payload, sizeof payload))
    return -1;
  return remote_rc(pbs_inject_call_fast(&ctx, fn_set_info, (uint64_t[6]){
      (uint64_t)handle, 5, (uint64_t)(ctx.scratch + PBS_PS4R_INFO_OFF), 0x2cu, 0, 0}));
}

"""
rem_c = rem_c.replace(rem_info_anchor, rem_set_bitrate + rem_info_anchor, 1)
rem_c_anchor = "int pbs_ps4_remote_status(unsigned char *status) {"
assert rem_c_anchor in rem_c
rem_reacquire = """int pbs_ps4_remote_reacquire(void) {
  if (!remote_ready() || !fn_init) return -1;
  intptr_t fn_set = pbs_resolve_in(ctx.pid, "libSceAvcap.sprx", "sceVshAvcapSetStaticInfo");
  if (!fn_set) return -1;
  long init_rc = pbs_inject_call_fast(&ctx, fn_init, (uint64_t[6]){0});
  fprintf(report, "Standby reacquire Init -> %08lx\\n", (unsigned long)init_rc);
  if (init_rc == PBS_CALL_TIMEOUT) return -1;
  uint32_t flags = 3;
  if (pbs_inject_write_at(&ctx, ctx.scratch + PBS_PS4R_STATIC_OFF, &flags, sizeof flags)) return -1;
  long set_rc = pbs_inject_call_fast(
      &ctx, fn_set,
      (uint64_t[6]){0x15, (uint64_t)(ctx.scratch + PBS_PS4R_STATIC_OFF), sizeof flags, 0, 0, 0});
  fprintf(report, "Standby reacquire SetStaticInfo(3) -> %08lx\\n", (unsigned long)set_rc);
  if (set_rc == PBS_CALL_TIMEOUT || (int32_t)set_rc < 0) return -1;
  return 0;
}

"""
rem_c = rem_c.replace(rem_c_anchor, rem_reacquire + rem_c_anchor, 1)
open(rem_c_path, "w", encoding="utf-8").write(rem_c)

# 2d. Add PS4 RemotePlay's low-resolution profiles while preserving the
# PS5 default mask (15u) and its existing 720p..2160p feature mapping.
prof = open(profiles_path, "r", encoding="utf-8").read()
prof_bit_anchor = """static inline unsigned pbs_capture_profile_bit(int height) {
  switch (height) { case 720:return 1; case 1080:return 2; case 1440:return 4; case 2160:return 8; default:return 0; }
}"""
assert prof_bit_anchor in prof
prof = prof.replace(
    prof_bit_anchor,
    """static inline unsigned pbs_capture_profile_bit(int height) {
  switch (height) { case 360:return 16; case 540:return 32; case 720:return 1; case 1080:return 2; case 1440:return 4; case 2160:return 8; default:return 0; }
}""",
    1,
)
prof_for_anchor = """  switch (height) {
    case 720: p = (pbs_capture_profile){1280, 720, 12}; break;"""
assert prof_for_anchor in prof
prof = prof.replace(
    prof_for_anchor,
    """  switch (height) {
    case 360: p = (pbs_capture_profile){640, 360, 12}; break;
    case 540: p = (pbs_capture_profile){960, 540, 12}; break;
    case 720: p = (pbs_capture_profile){1280, 720, 12}; break;""",
    1,
)
open(profiles_path, "w", encoding="utf-8").write(prof)

# 3. Wire RTMP bridge + AAC UDP listener + URL decode + /rtmp/* routes in server.c
srv = open(srv_path, "r", encoding="utf-8").read()
inc_anchor = '#include "common/http/recording_storage.h"'
assert inc_anchor in srv
url_dec_helper = """
#include "ps4_stream/stream_target.h"
#include "ps4_stream/capture_quality.h"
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
static int oc_read_post_body(int fd, const char *request, size_t used,
                             char *out, size_t cap, size_t *out_len) {
  const char *headers_end = strstr(request, "\\r\\n\\r\\n");
  if (!headers_end || cap == 0) return -1;
  size_t content_len = 0;
  int has_len = 0;
  const char *line = strstr(request, "\\r\\n");
  while (line && line + 2 < headers_end) {
    line += 2;
    const char *end = strstr(line, "\\r\\n");
    if (!end || end > headers_end) return -1;
    if (!strncasecmp(line, "Transfer-Encoding:", 18)) return -1;
    if (!strncasecmp(line, "Content-Length:", 15)) {
      if (has_len) return -1;
      const char *v = line + 15;
      while (v < end && (*v == ' ' || *v == '\\t')) v++;
      const char *ve = end;
      while (ve > v && (ve[-1] == ' ' || ve[-1] == '\\t')) ve--;
      if (v >= ve || *v < '0' || *v > '9') return -1;
      size_t val = 0;
      for (const char *p = v; p < ve; p++) {
        if (*p < '0' || *p > '9') return -1;
        if (val > (cap - 1) / 10) return -1;
        val = val * 10 + (size_t)(*p - '0');
        if (val >= cap) return -1;
      }
      content_len = val;
      has_len = 1;
    }
    line = end;
  }
  if (!has_len) {
    out[0] = '\\0';
    if (out_len) *out_len = 0;
    return 1;
  }
  const char *body_start = headers_end + 4;
  size_t hdr_bytes = (size_t)(body_start - request);
  size_t have = used > hdr_bytes ? used - hdr_bytes : 0;
  if (have > content_len) have = content_len;
  if (have > 0) memcpy(out, body_start, have);
  while (have < content_len) {
    ssize_t got = recv(fd, out + have, content_len - have, 0);
    if (got <= 0) return -1;
    have += (size_t)got;
  }
  out[content_len] = '\\0';
  if (out_len) *out_len = content_len;
  return 0;
}
static int oc_parse_url_payload(const char *raw, size_t len, char *out, size_t cap) {
  while (len > 0 && (raw[len - 1] == '\\r' || raw[len - 1] == '\\n' || raw[len - 1] == ' ' || raw[len - 1] == '\\t')) len--;
  while (len > 0 && (*raw == ' ' || *raw == '\\t')) { raw++; len--; }
  if (len == 0) { out[0] = '\\0'; return 0; }
  if (len >= 4 && !strncmp(raw, "url=", 4)) {
    char tmp[1024];
    if (len - 4 >= sizeof tmp) return -1;
    memcpy(tmp, raw + 4, len - 4);
    tmp[len - 4] = '\\0';
    oc_urldecode(tmp, out, cap);
    return 0;
  }
  if (len >= cap) return -1;
  memcpy(out, raw, len);
  out[len] = '\\0';
  return 0;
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
}
static int reply(int fd, const char *type, const void *data, size_t size);
static void oc_reply_web(int fd, const char *disk_path, const char *ctype,
                         const char *fallback, size_t fallback_len) {
  FILE *f = fopen(disk_path, "rb");
  if (f) {
    if (fseek(f, 0, SEEK_END) == 0) {
      long sz = ftell(f);
      if (sz > 0 && sz <= 262144L && fseek(f, 0, SEEK_SET) == 0) {
        char *buf = malloc((size_t)sz);
        if (buf) {
          size_t got = fread(buf, 1, (size_t)sz, f);
          fclose(f);
          if (got == (size_t)sz) {
            reply(fd, ctype, buf, got);
            free(buf);
            return;
          }
          free(buf);
          reply(fd, ctype, fallback, fallback_len);
          return;
        }
      }
    }
    fclose(f);
  }
  reply(fd, ctype, fallback, fallback_len);
}"""
srv = srv.replace(inc_anchor, inc_anchor + url_dec_helper, 1)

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

# 3a. Capture quality state and safe bitrate/profile switching.
mask_store_anchor = "live.profiles_enabled=1; live.profile_mask=mask&PBS_CAPTURE_PROFILES_ALL;"
assert mask_store_anchor in srv
srv = srv.replace(mask_store_anchor, "live.profiles_enabled=1; live.profile_mask=mask;", 1)

quality_state_anchor = "  int restart_request;\n  int profiles_enabled, profile_pending, profile_changing, profile_height, profile_error, profile_error_height;\n  unsigned profile_mask;"
assert quality_state_anchor in srv
srv = srv.replace(
    quality_state_anchor,
    quality_state_anchor + "\n  int bitrate_pending, bitrate_changing, bitrate_kbps, bitrate_target, bitrate_error, bitrate_max_kbps, bitrate_live_supported;\n  int fps_enabled, fps_pending, fps_changing, fps_target, fps_error;",
    1,
)

quality_helper_anchor = """void pbs_h264_profile_failed(void) {
  pthread_mutex_lock(&live.lock);
  live.profile_error = 1; live.profile_changing = live.profile_pending = 0;
  live.profile_error_height = live.profile_height;
  live.profile_height = live.height;
  pthread_mutex_unlock(&live.lock);
}"""
assert quality_helper_anchor in srv
quality_helpers = quality_helper_anchor + """
int pbs_h264_take_bitrate_request(int *kbps) {
  pthread_mutex_lock(&live.lock);
  int requested = live.bitrate_pending;
  if (requested) { *kbps = live.bitrate_target; live.bitrate_pending = 0; }
  pthread_mutex_unlock(&live.lock);
  return requested;
}
void pbs_h264_bitrate_failed(void) {
  pthread_mutex_lock(&live.lock);
  live.bitrate_error = 1; live.bitrate_changing = live.bitrate_pending = 0;
  live.bitrate_target = live.bitrate_kbps;
  pthread_mutex_unlock(&live.lock);
}
void pbs_h264_set_bitrate(int kbps, int max_kbps) {
  pthread_mutex_lock(&live.lock);
  if (max_kbps > 0) live.bitrate_max_kbps = max_kbps;
  if (kbps > 0) {
    live.bitrate_kbps = kbps;
    if (!live.bitrate_changing) live.bitrate_target = kbps;
  }
  pthread_mutex_unlock(&live.lock);
}
int pbs_h264_get_bitrate(void) {
  pthread_mutex_lock(&live.lock);
  int result = live.bitrate_kbps;
  pthread_mutex_unlock(&live.lock);
  return result;
}
int pbs_h264_get_bitrate_max(void) {
  pthread_mutex_lock(&live.lock);
  int result = live.bitrate_max_kbps;
  pthread_mutex_unlock(&live.lock);
  return result;
}
void pbs_h264_enable_live_bitrate(int enabled) {
  pthread_mutex_lock(&live.lock);
  live.bitrate_live_supported = enabled != 0;
  pthread_mutex_unlock(&live.lock);
}
void pbs_h264_bitrate_applied(int kbps) {
  pthread_mutex_lock(&live.lock);
  live.bitrate_kbps = kbps;
  live.bitrate_changing = 0;
  live.bitrate_error = 0;
  pthread_mutex_unlock(&live.lock);
}
void pbs_h264_enable_fps(int enabled) {
  pthread_mutex_lock(&live.lock);
  live.fps_enabled = enabled != 0;
  pthread_mutex_unlock(&live.lock);
}
int pbs_h264_take_fps_request(int *fps) {
  pthread_mutex_lock(&live.lock);
  int requested = live.fps_pending;
  if (requested) { *fps = live.fps_target; live.fps_pending = 0; }
  pthread_mutex_unlock(&live.lock);
  return requested;
}
void pbs_h264_fps_failed(void) {
  pthread_mutex_lock(&live.lock);
  live.fps_error = 1; live.fps_changing = live.fps_pending = 0;
  live.fps_target = live.fps;
  pthread_mutex_unlock(&live.lock);
}"""
srv = srv.replace(quality_helper_anchor, quality_helpers, 1)

profile_busy_anchor = '  else if (live.rec || live.rec_pending) { code = 409; message = "Stop recording before changing resolution"; }\n  else if (live.profile_changing) { code = 409; message = "A resolution change is already in progress"; }'
assert profile_busy_anchor in srv
srv = srv.replace(
    profile_busy_anchor,
    '  else if (ps4_rtmp_bridge_is_standby()) { code = 409; message = "Disconnect Remote Play before changing resolution"; }\n  else if (live.rec || live.rec_pending || ps4_rtmp_bridge_is_active()) { code = 409; message = "Stop recording or broadcasting before changing resolution"; }\n  else if (live.profile_changing || live.bitrate_changing || live.fps_changing) { code = 409; message = "A capture quality change is already in progress"; }',
    1,
)

keyframe_anchor = "static int keyframe(const unsigned char *p, size_t size) {"
assert keyframe_anchor in srv
bitrate_route_fn = r"""static void select_bitrate(int fd, const char *path) {
  int kbps = 0;
  const char *query = strchr(path, '?');
  if (!query || ps4_capture_parse_query_int(query + 1, "kbps", &kbps)) {
    profile_reply(fd, 400, "Invalid bitrate"); return;
  }
  int code = 200, changing = 0, accepted = 0;
  const char *message = "";
  pthread_mutex_lock(&live.lock);
  if (!live.bitrate_max_kbps) { code = 501; message = "This capture backend does not support bitrate changes"; }
  else if (!ps4_capture_bitrate_valid(kbps, live.bitrate_max_kbps)) { code = 400; message = "Unsupported bitrate"; }
  else if (ps4_rtmp_bridge_is_standby()) { code = 409; message = "Disconnect Remote Play before changing bitrate"; }
  else if (live.rec || live.rec_pending || ps4_rtmp_bridge_is_active()) { code = 409; message = "Stop recording or broadcasting before changing bitrate"; }
  else if (live.bitrate_changing || live.profile_changing || live.fps_changing) { code = 409; message = "A capture quality change is already in progress"; }
  else if (kbps == live.bitrate_kbps) { accepted = 1; }
  else {
    live.bitrate_target = kbps; live.bitrate_pending = live.bitrate_changing = 1;
    live.bitrate_error = 0;
    if (!live.bitrate_live_supported) live.restart_request = 1;
    accepted = 1; changing = 1;
  }
  pthread_mutex_unlock(&live.lock);
  if (!accepted) { profile_reply(fd, code, message); return; }
  char body[128];
  int n = snprintf(body, sizeof body, "{\"ok\":true,\"bitrate_kbps\":%d,\"bitrate_changing\":%s}",
      kbps, changing ? "true" : "false");
  if (n > 0 && (size_t)n < sizeof body) reply(fd, "application/json", body, (size_t)n);
}

static void select_fps(int fd, const char *path) {
  int fps = 0;
  const char *query = strchr(path, '?');
  int invalid = !query || ps4_capture_parse_query_int(query + 1, "fps", &fps) || !ps4_capture_fps_valid(fps);
  int code = 200, changing = 0, accepted = 0;
  const char *message = "";
  pthread_mutex_lock(&live.lock);
  if (!live.fps_enabled) { code = 501; message = "This capture backend does not support frame rate changes"; }
  else if (invalid) { code = 400; message = "Invalid frame rate"; }
  else if (ps4_rtmp_bridge_is_standby()) { code = 409; message = "Disconnect Remote Play before changing frame rate"; }
  else if (live.rec || live.rec_pending || ps4_rtmp_bridge_is_active()) { code = 409; message = "Stop recording or broadcasting before changing frame rate"; }
  else if (live.profile_changing || live.bitrate_changing || live.fps_changing) { code = 409; message = "A capture quality change is already in progress"; }
  else if (fps == live.fps) { accepted = 1; }
  else {
    live.fps_target = fps; live.fps_pending = live.fps_changing = 1;
    live.fps_error = 0; live.restart_request = 1;
    accepted = 1; changing = 1;
  }
  pthread_mutex_unlock(&live.lock);
  if (!accepted) { profile_reply(fd, code, message); return; }
  char body[128];
  int n = snprintf(body, sizeof body, "{\"ok\":true,\"fps\":%d,\"fps_changing\":%s}",
      fps, changing ? "true" : "false");
  if (n > 0 && (size_t)n < sizeof body) reply(fd, "application/json", body, (size_t)n);
}

"""
srv = srv.replace(keyframe_anchor, bitrate_route_fn + keyframe_anchor, 1)

config_array_anchor = "  char sps[257], pps[257], body[1536], audio[160], resolutions[64];"
assert config_array_anchor in srv
srv = srv.replace(
    config_array_anchor,
    "  char sps[257], pps[257], body[1536], audio[160], resolutions[64], bitrates[96];",
    1,
)
config_heights_anchor = """  const int heights[]={720,1080,1440,2160};
  for (unsigned i=0;i<4;i++) if (live.profiles_enabled && (live.profile_mask&pbs_capture_profile_bit(heights[i])))"""
assert config_heights_anchor in srv
srv = srv.replace(
    config_heights_anchor,
    """  const int heights[]={360,540,720,1080,1440,2160};
  for (unsigned i=0;i<6;i++) if (live.profiles_enabled && (live.profile_mask&pbs_capture_profile_bit(heights[i])))""",
    1,
)
config_preset_anchor = "  resolutions[used++]=']';resolutions[used]=0;"
assert config_preset_anchor in srv
srv = srv.replace(
    config_preset_anchor,
    config_preset_anchor + """
  size_t bused=1;bitrates[0]='[';
  size_t preset_count=0;
  const int *presets=ps4_capture_bitrate_presets(&preset_count);
  for (size_t i=0;i<preset_count;i++) if (!live.bitrate_max_kbps || presets[i] <= live.bitrate_max_kbps)
    bused+=(size_t)snprintf(bitrates+bused,sizeof bitrates-bused,"%s%d",bused>1?",":"",presets[i]);
  bitrates[bused++]=']';bitrates[bused]=0;""",
    1,
)
config_format_anchor = r'profile_error_height\":%d}", platform,'
assert config_format_anchor in srv
srv = srv.replace(
    config_format_anchor,
    r'profile_error_height\":%d,\"bitrate_kbps\":%d,\"bitrate_max_kbps\":%d,\"bitrate_changing\":%s,\"bitrate_error\":%s,\"bitrate_presets\":%s,\"fps_options\":%s,\"fps_changing\":%s,\"fps_error\":%s}", platform,',
    1,
)
config_args_anchor = '      live.profile_changing ? "true" : "false", live.profile_error ? "true" : "false", live.profile_error_height);'
assert config_args_anchor in srv
srv = srv.replace(
    config_args_anchor,
    '      live.profile_changing ? "true" : "false", live.profile_error ? "true" : "false", live.profile_error_height,\n      live.bitrate_kbps, live.bitrate_max_kbps, live.bitrate_changing ? "true" : "false",\n      live.bitrate_error ? "true" : "false", bitrates,\n      live.fps_enabled ? "[30,60]" : "[60]", live.fps_changing ? "true" : "false",\n      live.fps_error ? "true" : "false");',
    1,
)

bitrate_route_anchor = '  } else if (!strcmp(method, "POST") && !strncmp(path, "/capture/profile", 16)) {\n    select_profile(fd, path);'
assert bitrate_route_anchor in srv
srv = srv.replace(
    bitrate_route_anchor,
    '  } else if (!strcmp(method, "POST") && !strncmp(path, "/capture/fps", 12)) {\n    select_fps(fd, path);\n  } else if (!strcmp(method, "POST") && !strncmp(path, "/capture/bitrate", 16)) {\n    select_bitrate(fd, path);\n' + bitrate_route_anchor,
    1,
)

bitrate_clear_anchor = "    if (live.profile_changing && live.profile_height == height) live.profile_changing = 0;"
assert bitrate_clear_anchor in srv
srv = srv.replace(
    bitrate_clear_anchor,
    bitrate_clear_anchor + "\n    if (live.bitrate_changing && live.bitrate_target == live.bitrate_kbps) live.bitrate_changing = 0;\n    if (live.fps_changing && live.fps_target == fps) live.fps_changing = 0;",
    1,
)

record_quality_anchor = """    if (live.profile_changing) {
      pthread_mutex_unlock(&live.lock);
      profile_reply(fd, 409, \"Wait for the resolution change before recording\");"""
assert record_quality_anchor in srv
srv = srv.replace(
    record_quality_anchor,
    """    if (live.profile_changing || live.bitrate_changing || live.fps_changing) {
      pthread_mutex_unlock(&live.lock);
      profile_reply(fd, 409, \"Wait for the capture quality change before recording\");""",
    1,
)

root_anchor = '  if (!strcmp(method, "GET") && !strcmp(path, "/")) reply(fd, "text/html; charset=utf-8", PBS_H264_HTML, sizeof PBS_H264_HTML - 1);'
assert root_anchor in srv
srv = srv.replace(
    root_anchor,
    '  if (!strcmp(method, "GET") && !strcmp(path, "/")) oc_reply_web(fd, "/data/orbiscast/web/index.html", "text/html; charset=utf-8", PBS_H264_HTML, sizeof PBS_H264_HTML - 1);',
    1,
)

route_anchor = '  else if (!strcmp(method, "GET") && !strcmp(path, "/status.json")) status(fd);'
assert route_anchor in srv
rtmp_routes = route_anchor + """
  else if (!strcmp(method, "GET") && !strcmp(path, "/rtmp/status")) {
    char j[512];
    size_t jn = ps4_rtmp_bridge_status_json(j, sizeof(j));
    reply(fd, "application/json", j, jn);
  } else if (!strcmp(method, "GET") && (!strcmp(path, "/overlay") || !strncmp(path, "/overlay?", 9))) {
    int afd = open("/data/GoldHEN/orbiscast_overlay_alive", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (afd >= 0) {
      ssize_t ar = write(afd, "1", 1);
      (void)ar;
      close(afd);
      (void)chmod("/data/GoldHEN/orbiscast_overlay_alive", 0666);
    }
    oc_reply_web(fd, "/data/orbiscast/web/overlay.html", "text/html; charset=utf-8", OC_OVERLAY_HTML, sizeof(OC_OVERLAY_HTML) - 1);
  } else if (!strcmp(method, "POST") && !strcmp(path, "/overlay/close")) {
    int tfd = open("/data/GoldHEN/orbiscast_trigger_close", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (tfd >= 0) {
      ssize_t tr = write(tfd, "1", 1);
      (void)tr;
      close(tfd);
      (void)chmod("/data/GoldHEN/orbiscast_trigger_close", 0666);
    }
    reply(fd, "application/json", "{\\"ok\\":true}", 11);
  } else if (!strcmp(method, "GET") && (!strcmp(path, "/app") || !strncmp(path, "/app?", 5))) {
    oc_reply_web(fd, "/data/orbiscast/web/app.html", "text/html; charset=utf-8", OC_APP_HTML, sizeof(OC_APP_HTML) - 1);
  } else if (!strcmp(method, "GET") && !strcmp(path, "/oc/enter")) {
    char ev[16] = "circle";
    FILE *ef = fopen("/data/GoldHEN/orbiscast_enter", "rb");
    if (ef) {
      size_t en = fread(ev, 1, sizeof(ev) - 1, ef);
      fclose(ef);
      ev[en] = '\\0';
    }
    const char *resp = strstr(ev, "cross") ? "{\\"enter\\":\\"cross\\"}" : "{\\"enter\\":\\"circle\\"}";
    reply(fd, "application/json", resp, strlen(resp));
  } else if (!strcmp(method, "GET") && !strcmp(path, "/oc/oauth.js")) {
    oc_reply_web(fd, "/data/orbiscast/web/oauth.js", "text/javascript; charset=utf-8", OC_OAUTH_JS, sizeof(OC_OAUTH_JS) - 1);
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
  } else if (!strcmp(method, "POST") && !strcmp(path, "/oc/settings")) {
    char body[2049];
    size_t body_len = 0;
    if (oc_read_post_body(fd, request, used, body, sizeof(body), &body_len) == 0 &&
        body_len <= 2048 && ps4_json_validate_object(body, body_len) &&
        oc_write_settings(body, body_len) == 0) {
      reply(fd, "application/json", "{\\"ok\\":true}", 11);
    } else {
      reply(fd, "application/json", "{\\"ok\\":false}", 12);
    }
  } else if (!strcmp(method, "POST") && (!strcmp(path, "/rtmp/config") || !strncmp(path, "/rtmp/config?url=", 17))) {
    char decoded[1024] = {0};
    int valid_req = 0;
    if (!strncmp(path, "/rtmp/config?url=", 17)) {
      oc_urldecode(path + 17, decoded, sizeof(decoded));
      valid_req = decoded[0] != '\\0';
    } else {
      char raw[1024];
      size_t raw_len = 0;
      if (oc_read_post_body(fd, request, used, raw, sizeof(raw), &raw_len) == 0 &&
          oc_parse_url_payload(raw, raw_len, decoded, sizeof(decoded)) == 0 && decoded[0]) {
        valid_req = 1;
      }
    }
    int rc = valid_req ? ps4_rtmp_bridge_set_config(decoded) : -1;
    if (rc == 0) reply(fd, "application/json", "{\\"ok\\":true}", 11);
    else reply(fd, "application/json", "{\\"ok\\":false}", 12);
  } else if (!strcmp(method, "POST") && (!strcmp(path, "/rtmp/start") || !strncmp(path, "/rtmp/start?url=", 16))) {
    char decoded[1024] = {0};
    int body_err = 0;
    if (!strncmp(path, "/rtmp/start?url=", 16)) {
      oc_urldecode(path + 16, decoded, sizeof(decoded));
    } else {
      char raw[1024];
      size_t raw_len = 0;
      int brc = oc_read_post_body(fd, request, used, raw, sizeof(raw), &raw_len);
      if (brc < 0 || (brc == 0 && raw_len > 0 && oc_parse_url_payload(raw, raw_len, decoded, sizeof(decoded)) != 0)) {
        body_err = 1;
      }
    }
    if (body_err) {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"invalid_url\\"}", 34);
    } else if (ps4_rtmp_bridge_is_standby()) {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"standby\\"}", 30);
    } else if (ps4_rtmp_bridge_is_active()) {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"active\\"}", 29);
    } else {
    int w = 1280, h = 720, f = 60, changing = 0;
    unsigned char sps[128], pps[128];
    size_t sps_len = 0, pps_len = 0;
    pthread_mutex_lock(&live.lock);
    changing = live.profile_changing || live.bitrate_changing || live.fps_changing;
    if (!changing) {
      if (live.width > 0) w = live.width;
      if (live.height > 0) h = live.height;
      if (live.fps > 0) f = live.fps;
      if (live.sps_len > 0 && live.sps_len <= sizeof sps) { memcpy(sps, live.sps, live.sps_len); sps_len = live.sps_len; }
      if (live.pps_len > 0 && live.pps_len <= sizeof pps) { memcpy(pps, live.pps, live.pps_len); pps_len = live.pps_len; }
      live.key_request = 1;
    }
    pthread_mutex_unlock(&live.lock);
    if (changing) {
      reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"changing\\"}", 31);
    } else {
    if (sps_len > 0 && pps_len > 0) ps4_rtmp_bridge_set_sps_pps(sps, sps_len, pps, pps_len);
    orbiscast_audio_udp_start(ORBISCAST_AUDIO_UDP_PORT);
    ps4_rtmp_bridge_set_bitrate_kbps(pbs_h264_get_bitrate());
    int rc = ps4_rtmp_bridge_start(decoded[0] ? decoded : NULL, w, h, f, ORBISCAST_AUDIO_RATE, ORBISCAST_AUDIO_CHANNELS);
    if (rc == 0) reply(fd, "application/json", "{\\"ok\\":true}", 11);
    else reply(fd, "application/json", "{\\"ok\\":false,\\"error\\":\\"start_failed\\"}", 35);
    }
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

# 3b. Export the bitrate control surface used by both console backends.
srvh = open(srv_h_path, "r", encoding="utf-8").read()
srvh_anchor = """int pbs_h264_take_profile_request(int *height);
void pbs_h264_profile_failed(void);"""
assert srvh_anchor in srvh
srvh = srvh.replace(
    srvh_anchor,
    srvh_anchor + """
int pbs_h264_take_bitrate_request(int *kbps);
void pbs_h264_bitrate_failed(void);
void pbs_h264_bitrate_applied(int kbps);
void pbs_h264_enable_live_bitrate(int enabled);
void pbs_h264_set_bitrate(int kbps, int max_kbps);
int pbs_h264_get_bitrate(void);
int pbs_h264_get_bitrate_max(void);
void pbs_h264_enable_fps(int enabled);
int pbs_h264_take_fps_request(int *fps);
void pbs_h264_fps_failed(void);""",
    1,
)
open(srv_h_path, "w", encoding="utf-8").write(srvh)

# 4. Add OrbisCast sources + vo-aacenc flags to payload/build.sh (both PS4 & PS5)
bld = open(bld_path, "r", encoding="utf-8").read()
src_anchor = '"$root/src/common/http/server.c"'
assert src_anchor in bld
bld = bld.replace(
    src_anchor,
    src_anchor + ' "$root/src/ps4_stream/stream_target.c" "$root/src/ps4_stream/capture_quality.c" "$root/src/ps4_stream/amf0.c" "$root/src/ps4_stream/h264_flv.c" "$root/src/ps4_stream/rtmp_tls.c" "$root/src/ps4_stream/rtmp_client.c" "$root/src/ps4_stream/rtmp_bridge.c" "$root/src/ps4_stream/aac_udp.c" "${VO_AACENC_LIB:-/opt/vo-aacenc/lib/libvo-aacenc.a}" "${BEARSSL_LIB:-/work/out/libbearssl.a}"',
)
bld = bld.replace(
    'includes=(-I"$root/src" -I"$root/build/generated")',
    f'includes=(-I"$root/src" -I"$root/build/generated" -I/opt/vo-aacenc/include -I/work/third_party/bearssl/inc -I/work/third_party/bearssl -DORBISCAST_HAS_VO_AACENC=1 -DORBISCAST_PS4_NOTIFY=1 -DORBISCAST_VERSION=\\"{app_version}\\")',
    1,
)
open(bld_path, "w", encoding="utf-8").write(bld)

# 5. Startup error notifications, port-aware ready toast, and Remote Play standby in PS4 main.c
m = open(main_path, "r", encoding="utf-8").read()
m_inc = '#include "common/http/server.h"'
assert m_inc in m
m = m.replace(m_inc, m_inc + """
#include <signal.h>
#include <string.h>
#include "common/process/inject.h"
#include "platform/ps4/capture/remote.h"
#include "platform/ps4/system/credentials.h"
#include "ps4_stream/rtmp_bridge.h"
#include "ps4_stream/capture_quality.h"

static volatile sig_atomic_t oc_shutdown_requested = 0;
static int oc_saw_shellui = 0;
static int oc_shellui_missing = 0;

static void oc_handle_shutdown_signal(int sig) {
  (void)sig;
  oc_shutdown_requested = 1;
}

static void oc_install_shutdown_handlers(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = oc_handle_shutdown_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGHUP, &sa, NULL);
}

static int oc_check_console_shutdown(FILE *log) {
  if (oc_shutdown_requested) return 1;
  if (pbs_find_pid("SceRemotePlay") <= 0) {
    fprintf(log, "SceRemotePlay exited; shutting down OrbisCast cleanly\\n");
    oc_shutdown_requested = 1;
    return 1;
  }
  if (oc_saw_shellui) {
    if (pbs_find_pid("SceShellUI") <= 0) {
      if (++oc_shellui_missing >= 2) {
        fprintf(log, "SceShellUI exited (console reboot/shutdown); releasing Avcap cleanly\\n");
        oc_shutdown_requested = 1;
        return 1;
      }
    } else {
      oc_shellui_missing = 0;
    }
  }
  return 0;
}
""", 1)

# 5a. Load persisted capture quality before CLI overrides; compile-time
# capture-height experiments remain their own default.
m_mkdir_anchor = '  mkdir(PBS_PS4_DATA_ROOT, 0777); mkdir(PBS_PS4_CAPTURE_DIR, 0777);'
assert m_mkdir_anchor in m
m = m.replace(
    m_mkdir_anchor,
    m_mkdir_anchor + '\n  mkdir("/data/orbiscast", 0700);',
    1,
)

m_height_anchor = "  int height = PBS_PS4_CAPTURE_HEIGHT;\n  int width = height == 1080 ? 1920 : 1280;"
assert m_height_anchor in m
m = m.replace(
    m_height_anchor,
    """  int height = PBS_PS4_CAPTURE_HEIGHT;
  int bitrate_kbps = PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS;
  {
    int cfg_height = PBS_PS4_CAPTURE_HEIGHT;
    int cfg_bitrate_kbps = PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS;
    if (ps4_capture_cfg_load(\"/data/orbiscast/capture.cfg\", &cfg_height, &cfg_bitrate_kbps) == 0 &&
        cfg_height == 720 &&
        ps4_capture_bitrate_valid(cfg_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS)) {
      height = cfg_height;
      bitrate_kbps = cfg_bitrate_kbps;
    }
  }
  int width = height == 1080 ? 1920 : 1280;""",
    1,
)

m_quality_init_anchor = "  const pbs_ps4_firmware *firmware = pbs_ps4_firmware_find(kernel_get_fw_version());"
assert m_quality_init_anchor in m
m = m.replace(
    m_quality_init_anchor,
    "  pbs_h264_enable_profile_mask(1u);\n  pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);\n" + m_quality_init_anchor,
    1,
)

m_start = '  fprintf(log, "PBS PS4 startup argc=%d argv=%p\\n", argc, (void *)argv);'
assert m_start in m
m = m.replace(m_start, m_start + '\n  oc_install_shutdown_handlers();\n  oc_saw_shellui = (pbs_find_pid("SceShellUI") > 0);', 1)

m_fw_fail = """  if (!firmware) {
    fprintf(log, "PS4 kernel layout unavailable or unsupported; no capture or kernel patches attempted\\n");"""
assert m_fw_fail in m
m = m.replace(
    m_fw_fail,
    """  if (!firmware) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_LAYOUT, kernel_get_fw_version(), 0, 0, 0);
    fprintf(log, "PS4 kernel layout unavailable or unsupported; no capture or kernel patches attempted\\n");""",
    1,
)

m_var = "  unsigned retries = 0;"
assert m_var in m
m = m.replace(m_var, "  unsigned retries = 0;\n  int rp_standby = 0;\n  int startup_notified = 0;\n  int user_reconfig = 0, user_reconfig_height = 0, user_reconfig_bitrate = 0;\n  int prev_height = height, prev_bitrate_kbps = bitrate_kbps;\n  int user_switch = 0, requested_height = 0, requested_bitrate_kbps = 0;", 1)

m_begin_fail = """  if (pbs_ps4_capture_begin(log)) {
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "ownership", 0, 0,"""
assert m_begin_fail in m
m = m.replace(
    m_begin_fail,
    """  if (pbs_ps4_capture_begin(log)) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_OWNERSHIP, 0, 0, 0, 0);
    startup_notified = 1;
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "ownership", 0, 0,""",
    1,
)

m_init_fail = """  if (rc < 0) {
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "init", rc, 0, "Avcap Init failed before any Open");"""
assert m_init_fail in m
m = m.replace(
    m_init_fail,
    """  if (rc < 0) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_INIT, 0, rc, 0, 0);
    startup_notified = 1;
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "init", rc, 0, "Avcap Init failed before any Open");""",
    1,
)

m_init_ok = "  initialized = 1;"
assert m_init_ok in m
m = m.replace(
    m_init_ok,
    """  initialized = 1;
  {
    pbs_inject_t *wctx = pbs_ps4_control_ctx();
    if (wctx && wctx->worker && !wctx->attached) {
      int g_rc = pbs_ps4_control_gates_pending() ? pbs_ps4_control_restore_gates(log) : 0;
      int c_rc = pbs_ps4_cred_restore(log);
      fprintf(log, "Worker active; restored kernel gates rc=%d host ucred rc=%d\\n", g_rc, c_rc);
    }
  }""",
    1,
)

# 5b. Use the requested bitrate on the normal 60fps RemotePlay request;
# bounded 30fps/low-memory experiments keep their compile-time request path.
m_rate_anchor = """  if (pbs_ps4_make_video_request_at_rate(params, (unsigned)height, PBS_PS4_CAPTURE_USAGE,
                                 PBS_PS4_IMAGE_PASTE, PBS_PS4_CAPTURE_FPS)) {"""
assert m_rate_anchor in m
m_rate_fix = """#if PBS_PS4_CAPTURE_FPS == 60
  int video_request_rc = pbs_ps4_make_video_request_at_bitrate(params, (unsigned)height,
      PBS_PS4_CAPTURE_USAGE, PBS_PS4_IMAGE_PASTE, (unsigned)bitrate_kbps);
#else
  int video_request_rc = pbs_ps4_make_video_request_at_rate(params, (unsigned)height,
      PBS_PS4_CAPTURE_USAGE, PBS_PS4_IMAGE_PASTE, PBS_PS4_CAPTURE_FPS);
#endif
  if (video_request_rc) {"""
m = m.replace(m_rate_anchor, m_rate_fix, 1)

m_server_call = "  if (pbs_h264_server_start_at_rate(port, width, height, PBS_PS4_CAPTURE_FPS, sps, sps_len, pps, pps_len)) {"
assert m_server_call in m
m = m.replace(
    m_server_call,
    "  pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);\n" + m_server_call,
    1,
)


m_open = """  if (rc < 0 || !handle) {
    /* libSceAvcap may reserve its capture-ID bitmap before the IPC open"""
assert m_open in m
m_open_fix = """  if (((uint32_t)rc == 0x80a70008u || (rp_standby && (uint32_t)rc == 0x80a7000au)) && !handle && server_ready && pbs_h264_server_running()) {
    if (!rp_standby) {
      fprintf(log, "Avcap busy (%08x); entering Remote Play standby\\n", (unsigned)rc);
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
    }
    for (int w = 0; w < 10 && pbs_h264_server_running() && !oc_shutdown_requested; w++) {
      if (oc_check_console_shutdown(log)) break;
      usleep(200000);
    }
    if (pbs_h264_server_running() && !oc_shutdown_requested) goto capture_open;
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
  if (rc < 0 || !handle) {
    if (!server_ready && !startup_notified) {
      ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_OPEN, 0, rc, 0, 0);
      startup_notified = 1;
    }
    /* libSceAvcap may reserve its capture-ID bitmap before the IPC open"""
m = m.replace(m_open, m_open_fix, 1)

m_http_fail = """  if (pbs_h264_server_start_at_rate(port, width, height, PBS_PS4_CAPTURE_FPS, sps, sps_len, pps, pps_len)) {
    fprintf(log, "HTTP server failed on ports %d-%d errno=%d\\n","""
assert m_http_fail in m
m = m.replace(
    m_http_fail,
    """  if (pbs_h264_server_start_at_rate(port, width, height, PBS_PS4_CAPTURE_FPS, sps, sps_len, pps, pps_len)) {
    if (!server_ready && !startup_notified) {
      ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_HTTP, 0, 0, port, port + PBS_H264_PORT_SCAN - 1);
      startup_notified = 1;
    }
    fprintf(log, "HTTP server failed on ports %d-%d errno=%d\\n",""",
    1,
)

m_ready = "  server_ready = 1;"
assert m_ready in m
m = m.replace(
    m_ready,
    """  if (!server_ready) {
    ps4_rtmp_bridge_notify_ready(pbs_h264_server_port(), port);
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

m_quality_saved_anchor = "  server_ready = 1;\n  if (rp_standby) {"
assert m_quality_saved_anchor in m
m = m.replace(
    m_quality_saved_anchor,
    """  server_ready = 1;
  if (user_reconfig) {
    if (ps4_capture_cfg_save(\"/data/orbiscast/capture.cfg\", height, bitrate_kbps) == 0) {
      fprintf(log, \"Capture quality saved height=%d bitrate_kbps=%d\\n\", height, bitrate_kbps);
    } else {
      fprintf(log, \"Capture quality save failed errno=%d\\n\", errno);
    }
    user_reconfig = user_reconfig_height = user_reconfig_bitrate = 0;
  }
  if (rp_standby) {""",
    1,
)

m_cleanup = """cleanup:
  fprintf(log, "total packets=%llu bytes=%llu reopen=%u\\n","""
assert m_cleanup in m
m = m.replace(
    m_cleanup,
    """cleanup:
  if (!server_ready && !startup_notified && status != 0) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_GENERIC, 0, 0, 0, 0);
    startup_notified = 1;
  }
  fprintf(log, "total packets=%llu bytes=%llu reopen=%u\\n",""",
    1,
)

m_read = """    if (rc < 0) {
      fprintf(log, "Remote ReadVideo failed rc=%08x; ending capture before further target calls\\n","""
assert m_read in m
m_read_fix = """    if ((uint32_t)rc == 0x80a70008u) {
      fprintf(log, "Avcap preempted by Remote Play (0x80a70008); entering standby\\n");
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
m_loop = "  while (pbs_h264_server_running() && (!deadline || milliseconds() < deadline)) {"
assert m_loop in m
m = m.replace(
    m_loop,
    """  uint64_t next_shutdown_check = began + 500;
  while (pbs_h264_server_running() && !oc_shutdown_requested && (!deadline || milliseconds() < deadline)) {
    if (milliseconds() >= next_shutdown_check) {
      if (oc_check_console_shutdown(log)) break;
      next_shutdown_check = milliseconds() + 500;
    }""",
    1,
)

m_retry_fix = """  if (oc_shutdown_requested) {
    status = 0;
    goto cleanup;
  }
  if (rp_standby) {
    pbs_h264_discontinuity();
    while (pbs_h264_server_running() && !oc_shutdown_requested && (!deadline || milliseconds() < deadline)) {
      if (oc_check_console_shutdown(log)) break;
      unsigned char native_rp = 1;
      int rp_rc = pbs_ps4_remoteplay_status(&native_rp);
      if (rp_rc >= 0 && native_rp == 0) {
        for (int w = 0; w < 5 && pbs_h264_server_running() && !oc_shutdown_requested; w++) usleep(200000);
        if (!pbs_h264_server_running() || oc_shutdown_requested) break;
        int rrc = pbs_ps4_remote_reacquire();
        fprintf(log, "Standby Reacquire -> %08x\\n", rrc);
        if (rrc == 0) {
          goto capture_open;
        }
      }
      for (int w = 0; w < 5 && pbs_h264_server_running() && !oc_shutdown_requested; w++) usleep(200000);
    }
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
""" + m_retry
m = m.replace(m_retry, m_retry_fix, 1)

# 5c. Apply user-requested quality changes only after a clean Stop+Close.
# A failed reopened quality rolls back only on the same clean path; failed
# OpenVideoEx or failed Stop/Close keeps the existing quarantine behavior.
m_quality_retry = """  if ((server_ready && !pbs_h264_server_running()) || retries >= 3 ||
      (deadline && milliseconds() >= deadline)) {
    status = 1;
    fprintf(log, \"Avcap recovery incomplete after %u attempts\\n\", retries);
    pbs_problem_record(log, PBS_PROBLEM_FATAL, \"recovery\", 0, 0,
                       \"Avcap recovery incomplete after %u attempts\", retries);
    goto cleanup;
  }
  ++retries;
  fprintf(log, \"Avcap reopen attempt %u/3\\n\", retries);"""
assert m_quality_retry in m
m_quality_retry_fix = """  if (user_reconfig) {
    fprintf(log, \"Capture quality change failed; rolling back to %dp %d kbps\\n\",
            prev_height, prev_bitrate_kbps);
    height = prev_height;
    width = height == 1080 ? 1920 : 1280;
    bitrate_kbps = prev_bitrate_kbps;
    pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);
    if (user_reconfig_height) pbs_h264_profile_failed();
    if (user_reconfig_bitrate) pbs_h264_bitrate_failed();
    user_reconfig = user_reconfig_height = user_reconfig_bitrate = 0;
    user_switch = 1;
  } else {
    user_switch = 0;
  }
  requested_height = 0;
  if (pbs_h264_take_profile_request(&requested_height)) {
    if (requested_height == 720 || requested_height == 1080) {
      user_reconfig_height = 1;
      user_reconfig = 1;
      prev_height = height;
      prev_bitrate_kbps = bitrate_kbps;
      height = requested_height;
      width = height == 1080 ? 1920 : 1280;
      user_switch = 1;
    } else {
      pbs_h264_profile_failed();
    }
  }
  requested_bitrate_kbps = 0;
  if (pbs_h264_take_bitrate_request(&requested_bitrate_kbps)) {
    if (ps4_capture_bitrate_valid(requested_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS)) {
      if (!user_reconfig) {
        prev_height = height;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_bitrate = 1;
      user_reconfig = 1;
      bitrate_kbps = requested_bitrate_kbps;
      user_switch = 1;
    } else {
      pbs_h264_bitrate_failed();
    }
  }
  if ((server_ready && !pbs_h264_server_running()) || (!user_switch && retries >= 3) ||
      (deadline && milliseconds() >= deadline)) {
    status = 1;
    fprintf(log, \"Avcap recovery incomplete after %u attempts\\n\", retries);
    pbs_problem_record(log, PBS_PROBLEM_FATAL, \"recovery\", 0, 0,
                       \"Avcap recovery incomplete after %u attempts\", retries);
    goto cleanup;
  }
  if (!user_switch) {
    ++retries;
    fprintf(log, \"Avcap reopen attempt %u/3\\n\", retries);
  } else {
    fprintf(log, \"User-requested capture quality change: height=%d bitrate_kbps=%d\\n\",
            height, bitrate_kbps);
  }"""
m = m.replace(m_quality_retry, m_quality_retry_fix, 1)

# 6. Minimal PS5 bitrate wiring against the shared HTTP server.
m5 = open(main5_path, "r", encoding="utf-8").read()
m5_inc = '#include "common/http/server.h"'
assert m5_inc in m5
m5 = m5.replace(m5_inc, m5_inc + '\n#include "ps4_stream/capture_quality.h"', 1)

m5_default_bitrate = "    requested_video_bitrate = 60000000;"
assert m5_default_bitrate in m5
m5 = m5.replace(
    m5_default_bitrate,
    """    requested_video_bitrate = (uint32_t)PS4_CAPTURE_BITRATE_DEFAULT_PS5_KBPS * 1000u;
    {
      int cfg_height = 0, cfg_bitrate_kbps = 0;
      if (ps4_capture_cfg_load("/data/orbiscast/capture.cfg", &cfg_height, &cfg_bitrate_kbps) == 0 &&
          ps4_capture_bitrate_valid(cfg_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS5_KBPS)) {
        requested_video_bitrate = (uint32_t)cfg_bitrate_kbps * 1000u;
      }
    }""",
    1,
)

m5_bitrate_init = "    requested_video_budget = requested_video_bitrate;"
assert m5_bitrate_init in m5
m5 = m5.replace(
    m5_bitrate_init,
    m5_bitrate_init + "\n    pbs_h264_set_bitrate((int)(requested_video_bitrate / 1000u), PS4_CAPTURE_BITRATE_MAX_PS5_KBPS);",
    1,
)

m5_server_start = "            int server_rc = pbs_h264_server_start(port, width, height, metadata + 0x18, sps_len, metadata + 0xa0, pps_len);"
assert m5_server_start in m5
m5 = m5.replace(
    m5_server_start,
    "            pbs_h264_set_bitrate((int)(requested_video_bitrate / 1000u), PS4_CAPTURE_BITRATE_MAX_PS5_KBPS);\n" + m5_server_start,
    1,
)

m5_change_state = "    int changing_profile = 0;"
assert m5_change_state in m5
m5 = m5.replace(
    m5_change_state,
    "    int changing_profile = 0;\n    int changing_bitrate = 0;\n    uint32_t previous_video_bitrate = requested_video_bitrate;\n    uint32_t previous_video_budget = requested_video_budget;",
    1,
)

m5_profile_failed = """    if (changing_profile && !live_profile_ready) {
      pbs_h264_profile_failed();
      width = previous_profile.width; height = previous_profile.height;
      capture_feature = previous_profile.feature;
    }
    changing_profile = 0;"""
assert m5_profile_failed in m5
m5 = m5.replace(
    m5_profile_failed,
    """    if (changing_profile && !live_profile_ready) {
      pbs_h264_profile_failed();
      width = previous_profile.width; height = previous_profile.height;
      capture_feature = previous_profile.feature;
    }
    if (changing_bitrate && !live_profile_ready) {
      requested_video_bitrate = previous_video_bitrate;
      requested_video_budget = previous_video_budget;
      pbs_h264_set_bitrate((int)(requested_video_bitrate / 1000u), PS4_CAPTURE_BITRATE_MAX_PS5_KBPS);
      pbs_h264_bitrate_failed();
    }
    changing_profile = 0;
    changing_bitrate = 0;""",
    1,
)

m5_take_profile = """    if (live_request && clear_ok && !ctx.asserted && pbs_h264_take_profile_request(&requested_height)) {
      pbs_capture_profile next;
      if (!pbs_capture_profile_for_height(requested_height, &next)) {
        /* A web/Studio selection is explicit, just like a command-line
         * profile. Do not silently replace it with the automatic startup profile. */
        automatic_resolution = 0;
        previous_profile = (pbs_capture_profile){width, height, capture_feature};
        width = next.width; height = next.height; capture_feature = next.feature;
        changing_profile = 1;
      }
    }"""
assert m5_take_profile in m5
m5 = m5.replace(
    m5_take_profile,
    m5_take_profile + """
    if (live_request && clear_ok && !ctx.asserted && pbs_h264_take_bitrate_request(&requested_bitrate_kbps)) {
      previous_video_bitrate = requested_video_bitrate;
      previous_video_budget = requested_video_budget;
      requested_video_bitrate = (uint32_t)requested_bitrate_kbps * 1000u;
      requested_video_budget = requested_video_bitrate;
      changing_bitrate = 1;
    }""",
    1,
)

m5_requested_decl = "    int requested_height = 0;"
assert m5_requested_decl in m5
m5 = m5.replace(
    m5_requested_decl,
    "    int requested_height = 0;\n    int requested_bitrate_kbps = 0;",
    1,
)
open(main5_path, "w", encoding="utf-8").write(m5)

# 5d. Make PS4 capture resolution, frame rate, and bitrate fully runtime-
# configurable. This block intentionally rewrites the quality-specific text
# produced by the compatibility patches above, so the staged payload has one
# coherent runtime path rather than a compile-time FPS fork.
neo_inc_anchor = '#include "ps4_stream/capture_quality.h"'
assert neo_inc_anchor in m
m = m.replace(
    neo_inc_anchor,
    '#include <dlfcn.h>\n#include "common/media/profiles.h"\n' + neo_inc_anchor + """

static int oc_ps4_has_neo_mode(void) {
  const char *libs[] = {"/system/common/lib/libkernel_sys.sprx", "libkernel_sys.sprx",
                        "/system/common/lib/libkernel.sprx", "libkernel.sprx"};
  for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]); i++) {
    void *kernel = dlopen(libs[i], RTLD_LAZY);
    if (!kernel) continue;
    int (*has_neo_mode)(void) = (int (*)(void))dlsym(kernel, "sceKernelHasNeoMode");
    if (has_neo_mode) {
      int neo = has_neo_mode();
      dlclose(kernel);
      return neo == 1;
    }
    dlclose(kernel);
  }
  return 0;
}
""",
    1,
)

m_height_cfg = '''  int height = PBS_PS4_CAPTURE_HEIGHT;
  int bitrate_kbps = PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS;
  {
    int cfg_height = PBS_PS4_CAPTURE_HEIGHT;
    int cfg_bitrate_kbps = PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS;
    if (ps4_capture_cfg_load("/data/orbiscast/capture.cfg", &cfg_height, &cfg_bitrate_kbps) == 0 &&
        cfg_height == 720 &&
        ps4_capture_bitrate_valid(cfg_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS)) {
      height = cfg_height;
      bitrate_kbps = cfg_bitrate_kbps;
    }
  }
  int width = height == 1080 ? 1920 : 1280;'''
assert m_height_cfg in m
m = m.replace(
    m_height_cfg,
    '''  int has_neo = oc_ps4_has_neo_mode();
  unsigned ps4_res_mask = (16u | 32u | 1u) | (has_neo ? 2u : 0u);
  int height = 720;
  int fps = PS4_CAPTURE_FPS_DEFAULT;
  int bitrate_kbps = PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS;
  {
    int cfg_height = height;
    int cfg_fps = fps;
    int cfg_bitrate_kbps = bitrate_kbps;
    if (ps4_capture_cfg_load_ex("/data/orbiscast/capture.cfg",
                                &cfg_height, &cfg_fps, &cfg_bitrate_kbps) == 0) {
      if (pbs_capture_profile_bit(cfg_height) & ps4_res_mask) height = cfg_height;
      if (ps4_capture_fps_valid(cfg_fps)) fps = cfg_fps;
      if (ps4_capture_bitrate_valid(cfg_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS))
        bitrate_kbps = cfg_bitrate_kbps;
    }
  }
  int width = ps4_capture_width_for_height(height);''',
    1,
)

m_startup_fps = 'kernel_get_fw_version(), width, height, PBS_PS4_CAPTURE_FPS, port, seconds,'
assert m_startup_fps in m
m = m.replace(
    m_startup_fps,
    'kernel_get_fw_version(), width, height, fps, port, seconds,',
    1,
)

m_quality_init = '''  pbs_h264_enable_profile_mask(1u);
  pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);'''
assert m_quality_init in m
m = m.replace(
    m_quality_init,
    '''  pbs_h264_enable_profile_mask(ps4_res_mask);
  pbs_h264_enable_fps(1);
  pbs_h264_enable_live_bitrate(1);
  pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);''',
    1,
)

m_quality_vars = '''  int user_reconfig = 0, user_reconfig_height = 0, user_reconfig_bitrate = 0;
  int prev_height = height, prev_bitrate_kbps = bitrate_kbps;
  int user_switch = 0, requested_height = 0, requested_bitrate_kbps = 0;'''
assert m_quality_vars in m
m = m.replace(
    m_quality_vars,
    '''  int user_reconfig = 0, user_reconfig_height = 0, user_reconfig_fps = 0, user_reconfig_bitrate = 0;
  int user_reconfig_active = 0;
  int prev_height = height, prev_fps = fps, prev_bitrate_kbps = bitrate_kbps;
  int user_switch = 0, requested_height = 0, requested_fps = 0, requested_bitrate_kbps = 0;''',
    1,
)

m_packets_anchor = '  uint64_t overall_packets = 0, overall_bytes = 0, deadline = 0;'
assert m_packets_anchor in m
m = m.replace(
    m_packets_anchor,
    m_packets_anchor + '\n  uint64_t pts90k_accum = 0;',
    1,
)

m_open_state = '''capture_open:
  handle = NULL;
  started = 0;'''
assert m_open_state in m
m = m.replace(
    m_open_state,
    m_open_state + '\n  if (user_reconfig) user_reconfig_active = 1;',
    1,
)

request_start = m.index('  /* Native RemotePlay uses a 0x108-byte IPC request.')
request_end = m.index('  fprintf(log, "Avcap request usage', request_start)
m = m[:request_start] + '''  /* Native RemotePlay uses a 0x108-byte IPC request; profile,
   * rate-control, and optional image-paste fields are selected at runtime. */
  uint32_t params[PS4_CAPTURE_VIDEO_REQUEST_WORDS];
  if (ps4_capture_build_ps4_request(params, height, fps, bitrate_kbps,
                                    PBS_PS4_CAPTURE_USAGE, PBS_PS4_IMAGE_PASTE)) {
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "request", 0, 0,
        "video request rejected by ABI guard for %dp%d", height, fps);
    goto cleanup;
  }
''' + m[request_end:]

m_server_fps = '  if (pbs_h264_server_start_at_rate(port, width, height, PBS_PS4_CAPTURE_FPS, sps, sps_len, pps, pps_len)) {'
assert m_server_fps in m
m = m.replace(
    m_server_fps,
    '  if (pbs_h264_server_start_at_rate(port, width, height, fps, sps, sps_len, pps, pps_len)) {',
    1,
)

m_ready_log = '    fprintf(log, "PBS streaming ready: %dx%d%d HTTP port=%d\\n", width, height, PBS_PS4_CAPTURE_FPS, port);'
assert m_ready_log in m
m = m.replace(
    m_ready_log,
    '    fprintf(log, "PBS streaming ready: %dx%d%d HTTP port=%d\\n", width, height, fps, port);',
    1,
)
m_ready_err = '    fprintf(stderr, "PBS: PS4 streaming active %dx%d%d on HTTP port %d\\n", width, height, PBS_PS4_CAPTURE_FPS, port);'
assert m_ready_err in m
m = m.replace(
    m_ready_err,
    '    fprintf(stderr, "PBS: PS4 streaming active %dx%d%d on HTTP port %d\\n", width, height, fps, port);',
    1,
)

m_save_old = '''  if (user_reconfig) {
    if (ps4_capture_cfg_save("/data/orbiscast/capture.cfg", height, bitrate_kbps) == 0) {
      fprintf(log, "Capture quality saved height=%d bitrate_kbps=%d\\n", height, bitrate_kbps);
    } else {
      fprintf(log, "Capture quality save failed errno=%d\\n", errno);
    }
    user_reconfig = user_reconfig_height = user_reconfig_bitrate = 0;
  }'''
assert m_save_old in m
m = m.replace(
    m_save_old,
    '''  if (user_reconfig) {
    if (ps4_capture_cfg_save_ex("/data/orbiscast/capture.cfg", height, fps, bitrate_kbps) == 0) {
      fprintf(log, "Capture quality saved height=%d fps=%d bitrate_kbps=%d\\n", height, fps, bitrate_kbps);
    } else {
      fprintf(log, "Capture quality save failed errno=%d\\n", errno);
    }
    user_reconfig = user_reconfig_height = user_reconfig_fps = user_reconfig_bitrate = user_reconfig_active = 0;
  }''',
    1,
)

info_anchor = '    unsigned char info[0x40] = {0};'
assert info_anchor in m
m = m.replace(
    info_anchor,
    '''    if (pbs_h264_take_bitrate_request(&requested_bitrate_kbps)) {
      int live_bitrate_rc = pbs_ps4_remote_set_bitrate(handle, requested_bitrate_kbps, fps);
      if (live_bitrate_rc == 0) {
        bitrate_kbps = requested_bitrate_kbps;
        pbs_h264_bitrate_applied(bitrate_kbps);
        if (ps4_capture_cfg_save_ex("/data/orbiscast/capture.cfg", height, fps, bitrate_kbps) == 0) {
          fprintf(log, "Capture quality saved height=%d fps=%d bitrate_kbps=%d\\n", height, fps, bitrate_kbps);
        } else {
          fprintf(log, "Capture quality save failed errno=%d\\n", errno);
        }
        fprintf(log, "Live bitrate updated via SetInfo(5) -> %d kbps\\n", bitrate_kbps);
      } else {
        fprintf(log, "Live bitrate SetInfo(5) failed rc=%d; reopening Avcap for %d kbps\\n",
                live_bitrate_rc, requested_bitrate_kbps);
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
        bitrate_kbps = requested_bitrate_kbps;
        user_reconfig = user_reconfig_bitrate = 1;
        user_switch = 1;
        needs_restart = 1;
        break;
      }
    }
''' + info_anchor,
    1,
)

publish_anchor = '      if (pbs_h264_publish(frame, rc, pbs_ps4_pts90k_at_rate(overall_packets, PBS_PS4_CAPTURE_FPS))) {'
assert publish_anchor in m
m = m.replace(publish_anchor, '      if (pbs_h264_publish(frame, rc, pts90k_accum)) {', 1)
count_anchor = '      ++count; total += rc; last_frame = milliseconds();'
assert count_anchor in m
m = m.replace(
    count_anchor,
    '      pts90k_accum += (uint64_t)(fps == 30 ? 3000u : 1500u);\n' + count_anchor,
    1,
)

measured_decl = '  double fps = elapsed_ms ? (double)count * 1000.0 / (double)elapsed_ms : 0;'
assert measured_decl in m
m = m.replace(
    measured_decl,
    '  double measured_fps = elapsed_ms ? (double)count * 1000.0 / (double)elapsed_ms : 0;',
    1,
)
measured_use = '    max_packet, (unsigned long long)elapsed_ms, fps, mbps);'
assert measured_use in m
m = m.replace(
    measured_use,
    '    max_packet, (unsigned long long)elapsed_ms, measured_fps, mbps);',
    1,
)

capture_retry_pos = m.index('capture_retry:')
quality_start = m.index('  if (user_reconfig) {', capture_retry_pos)
quality_end = m.index('  if ((server_ready && !pbs_h264_server_running())', quality_start)
m = m[:quality_start] + '''  if (user_reconfig && user_reconfig_active) {
    fprintf(log, "Capture quality change failed; rolling back to %dp %dfps %d kbps\\n",
            prev_height, prev_fps, prev_bitrate_kbps);
    height = prev_height;
    width = ps4_capture_width_for_height(height);
    fps = prev_fps;
    bitrate_kbps = prev_bitrate_kbps;
    pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);
    if (user_reconfig_height) pbs_h264_profile_failed();
    if (user_reconfig_fps) pbs_h264_fps_failed();
    if (user_reconfig_bitrate) pbs_h264_bitrate_failed();
    user_reconfig = user_reconfig_height = user_reconfig_fps = user_reconfig_bitrate = user_reconfig_active = 0;
    user_switch = 1;
  } else if (user_reconfig) {
    user_switch = 1;
  } else {
    user_switch = 0;
  }
  requested_height = 0;
  if (pbs_h264_take_profile_request(&requested_height)) {
    if (pbs_capture_profile_bit(requested_height) & ps4_res_mask) {
      if (!user_reconfig) {
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_height = 1;
      user_reconfig = 1;
      height = requested_height;
      width = ps4_capture_width_for_height(height);
      user_switch = 1;
    } else {
      pbs_h264_profile_failed();
    }
  }
  requested_fps = 0;
  if (pbs_h264_take_fps_request(&requested_fps)) {
    if (ps4_capture_fps_valid(requested_fps)) {
      if (!user_reconfig) {
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_fps = 1;
      user_reconfig = 1;
      fps = requested_fps;
      user_switch = 1;
    } else {
      pbs_h264_fps_failed();
    }
  }
  requested_bitrate_kbps = 0;
  if (pbs_h264_take_bitrate_request(&requested_bitrate_kbps)) {
    if (ps4_capture_bitrate_valid(requested_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS)) {
      if (!user_reconfig) {
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_bitrate = 1;
      user_reconfig = 1;
      bitrate_kbps = requested_bitrate_kbps;
      user_switch = 1;
    } else {
      pbs_h264_bitrate_failed();
    }
  }
''' + m[quality_end:]

quality_log = '''    fprintf(log, "User-requested capture quality change: height=%d bitrate_kbps=%d\\n",
            height, bitrate_kbps);'''
assert quality_log in m
m = m.replace(
    quality_log,
    '''    fprintf(log, "User-requested capture quality change: height=%d fps=%d bitrate_kbps=%d\\n",
            height, fps, bitrate_kbps);''',
    1,
)

open(main_path, "w", encoding="utf-8").write(m)
PY

COPYFILE_DISABLE=1 tar -C "$TMP_STAGE" -czf - VERSION payload tools plugin launcher assets web third_party scripts | ssh -o BatchMode=yes "$DOCKER_HOST_SSH" "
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
      AR_BIN=\$(command -v llvm-ar || command -v ar)
      CC=\"\$PS4_PAYLOAD_SDK/bin/orbis-clang\" AR=\"\$AR_BIN\" BEARSSL_DIR=/work/third_party/bearssl \
        bash /work/scripts/build-bearssl.sh /work/out/libbearssl-ps4.a /work/out/bearssl-ps4-obj
      VO_AACENC_LIB=/opt/vo-aacenc/lib/libvo-aacenc.a BEARSSL_LIB=/work/out/libbearssl-ps4.a bash payload/build.sh ps4 stream
      cp payload/build/ps4/pbs-remote-stream.elf /work/out/orbiscast-daemon.elf
      OBJDUMP=\$(command -v llvm-objdump || command -v objdump || echo \$PS4_PAYLOAD_SDK/bin/llvm-objdump)
      \$OBJDUMP -d --disassemble-symbols=__kernel_init /work/out/orbiscast-daemon.elf > /tmp/kinit.dis
      for fw in 0x13520000 0x14000000 0x14020000 0x14040000; do
        grep -qi \"\$fw\" /tmp/kinit.dis || { echo \"ERROR: PS4_PAYLOAD_SDK missing \$fw in __kernel_init (update to ps4-payload-dev/sdk ec40489+)\" >&2; exit 1; }
      done
      rm -f /tmp/kinit.dis

      echo \"=== [2/4] Building orbiscast_audio_tap.prx (PS4) ===\"
      TC=\$OO_PS4_TOOLCHAIN
      GH=\$GOLDHEN_SDK
      clang -D__FINAL__=1 --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -Wall -Wextra \
        -D__USE_PRINTF__ -D_BSD_SOURCE=1 -D__BSD_VISIBLE=1 -D__PS4__=1 -DOO=1 -D__OPENORBIS__=1 \
        -isysroot \$TC -isystem \$TC/include -I\$GH/include \
        -c /work/plugin/orbiscast_audio_tap.c -o /work/out/audio_tap.o
      ld.lld -m elf_x86_64 -pie -e _init --script \$TC/link.x --eh-frame-hdr \
        -L\$TC/lib -L\$GH \
        \$GH/build/crtprx.o /work/out/audio_tap.o \
        -lSceLibcInternal -lGoldHEN_Hook -lkernel -lSceSysmodule \
        -o /work/out/audio_tap.elf
      \$TC/bin/linux/create-fself -in /work/out/audio_tap.elf --out /work/out/audio_tap.oelf --lib /work/out/orbiscast_audio_tap.prx --paid 0x3800000000000011

      echo \"=== [3/4] Building OrbisCast .pkg (PS4) ===\"
      clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall -Wextra \
        -DORBISCAST_VERSION=\\\"$VERSION\\\" \
        -DORBISCAST_GOOGLE_CLIENT_ID=\\\"$ORBISCAST_GOOGLE_CLIENT_ID\\\" \
        -DORBISCAST_GOOGLE_CLIENT_SECRET=\\\"$ORBISCAST_GOOGLE_CLIENT_SECRET\\\" \
        -isysroot \$TC -isystem \$TC/include \
        -c /work/launcher/main.c -o /work/out/launcher.o
      ld.lld -m elf_x86_64 -pie --script \$TC/link.x --eh-frame-hdr \
        -L\$TC/lib /work/out/launcher.o \$TC/lib/crt1.o \
        -lc -lm -lkernel -lSceNet -lSceHttp -lSceSsl -lSceImeDialog -lScePad -lSceUserService -lSceSystemService -lSceSysmodule -lSceCommonDialog -lSceWebBrowserDialog -lSceMsgDialog -lSceVideoOut \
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
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo VERSION --type Utf8 --maxsize 8 --value $APP_VER

      cp /work/assets/icon0.png /work/stage/sce_sys/icon0.png
      cp /work/assets/pic1.png /work/stage/sce_sys/pic1.png
      cp \$TC/src/modules/libc.prx /work/stage/sce_module/libc.prx
      cp \$TC/src/modules/libSceFios2.prx /work/stage/sce_module/libSceFios2.prx
      cp \$TC/samples/dialogs/sce_sys/about/right.sprx /work/stage/sce_sys/about/right.sprx
      cp /work/assets/inter-regular.ttf /work/stage/oc_font_reg.ttf
      cp /work/assets/inter-semibold.ttf /work/stage/oc_font_sb.ttf
      cp /work/web/index.html /work/stage/oc_index.html
      cp /work/web/app.html /work/stage/oc_app.html
      cp /work/web/overlay.html /work/stage/oc_overlay.html
      cp /work/web/oauth.js /work/stage/oc_oauth.js
      cp /work/out/orbiscast-daemon.elf /work/stage/orbiscast-daemon.elf
      cp /work/out/orbiscast_audio_tap.prx /work/stage/orbiscast_audio_tap.prx

      \$TC/bin/linux/create-gp4 -out /work/stage/pkg.gp4 --content-id=$CONTENT_ID \
        --files \"eboot.bin sce_sys/param.sfo sce_sys/icon0.png sce_sys/pic1.png sce_sys/about/right.sprx sce_module/libc.prx sce_module/libSceFios2.prx orbiscast-daemon.elf orbiscast_audio_tap.prx oc_font_reg.ttf oc_font_sb.ttf oc_index.html oc_app.html oc_overlay.html oc_oauth.js\"
      (cd /work/stage && \$PKGT pkg_build /work/stage/pkg.gp4 /work/out)
      mv /work/out/$CONTENT_ID.pkg /work/out/OrbisCast-v$VERSION.pkg
      \$PKGT pkg_validate /work/out/OrbisCast-v$VERSION.pkg

      echo \"=== [4/4] Building orbiscast-ps5.elf (PS5 Experimental) ===\"
      CC=\"\$PS5_PAYLOAD_SDK/bin/prospero-clang\" AR=\"\$AR_BIN\" BEARSSL_DIR=/work/third_party/bearssl \
        bash /work/scripts/build-bearssl.sh /work/out/libbearssl-ps5.a /work/out/bearssl-ps5-obj
      VO_AACENC_LIB=/opt/vo-aacenc/lib/libvo-aacenc-ps5.a BEARSSL_LIB=/work/out/libbearssl-ps5.a bash payload/build.sh ps5 stream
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
cp "$OUT_DIR/OrbisCast-v$VERSION.pkg" "$OUT_DIR/orbiscast-ps4.pkg"
(cd "$OUT_DIR" && shasum -a 256 orbiscast-daemon.elf orbiscast_audio_tap.prx "OrbisCast-v$VERSION.pkg" orbiscast-ps4.pkg orbiscast-ps5.elf > SHA256SUMS.txt)
cat "$OUT_DIR/SHA256SUMS.txt"
