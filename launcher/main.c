#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <orbis/CommonDialog.h>
#include <orbis/Http.h>
#include <orbis/ImeDialog.h>
#include <orbis/MsgDialog.h>
#include <orbis/Net.h>
#include <orbis/Pad.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>

#include "xmb_ui.h"

#define OC_TWITCH_CLIENT_ID "npgqf9b5ajt2lm98fa1a1oan8a11ba"
#ifndef ORBISCAST_GOOGLE_CLIENT_ID
#define ORBISCAST_GOOGLE_CLIENT_ID ""
#endif
#ifndef ORBISCAST_GOOGLE_CLIENT_SECRET
#define ORBISCAST_GOOGLE_CLIENT_SECRET ""
#endif

#define OC_VIDEO_WIDTH 1920
#define OC_VIDEO_HEIGHT 1080
#define OC_VIDEO_BYTES (OC_VIDEO_WIDTH * OC_VIDEO_HEIGHT * 4)
#define OC_VIDEO_ALIGN 0x200000
#define OC_HTTP_PORT_BASE 7520
#define OC_HTTP_PORT_SCAN 10
#define OC_ENTER_PATH "/data/GoldHEN/orbiscast_enter"

#ifndef ORBISCAST_VERSION
#define ORBISCAST_VERSION "dev"
#endif

typedef struct {
  int handle;
  int64_t frame;
  OrbisKernelEqueue flip_queue;
  int has_flip_queue;
  void *memory;
  off_t memory_off;
  size_t memory_size;
} oc_video_t;

static oc_video_t g_video = {.handle = -1};

static uint64_t oc_now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

static int video_init(void) {
  g_video.handle = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
  if (g_video.handle < 0) return -1;
  g_video.memory_size = (OC_VIDEO_BYTES * 2 + OC_VIDEO_ALIGN - 1) / OC_VIDEO_ALIGN * OC_VIDEO_ALIGN;
  if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), g_video.memory_size, OC_VIDEO_ALIGN, 3, &g_video.memory_off) < 0) return -1;
  if (sceKernelMapDirectMemory(&g_video.memory, g_video.memory_size, 0x33, 0, g_video.memory_off, OC_VIDEO_ALIGN) < 0) return -1;
  uint32_t *px = (uint32_t *)g_video.memory;
  for (size_t i = 0; i < OC_VIDEO_BYTES * 2 / 4; i++) px[i] = 0xFF08090Au;
  OrbisVideoOutBufferAttribute attr;
  sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, OC_VIDEO_WIDTH, OC_VIDEO_HEIGHT, OC_VIDEO_WIDTH);
  void *buffers[] = {g_video.memory, (char *)g_video.memory + OC_VIDEO_BYTES};
  if (sceVideoOutRegisterBuffers(g_video.handle, 0, buffers, 2, &attr) < 0) return -1;
  if (sceKernelCreateEqueue(&g_video.flip_queue, "orbiscast flip queue") == 0) {
    sceVideoOutAddFlipEvent(g_video.flip_queue, g_video.handle, 0);
    g_video.has_flip_queue = 1;
  }
  sceVideoOutSetFlipRate(g_video.handle, ORBIS_VIDEO_OUT_FLIP_60HZ);
  return 0;
}

static uint32_t *video_backbuffer(void) {
  return (uint32_t *)((char *)g_video.memory + (g_video.frame % 2) * OC_VIDEO_BYTES);
}

typedef struct {
  int32_t event_num;
  uint8_t is_system_ui_overlaid;
  uint8_t is_in_background_execution;
  uint8_t is_cpu_mode_7cpu_normal;
  uint8_t is_game_live_streaming_on_air;
  uint8_t is_out_of_vr_play_area;
  uint8_t pad[119];
} oc_sys_status_t;

typedef int32_t (*oc_sys_get_status_fn)(oc_sys_status_t *);

static void video_present_ram(const uint32_t *ram_fb) {
  int64_t fid = g_video.frame;
  if (ram_fb) {
    memcpy(video_backbuffer(), ram_fb, OC_VIDEO_BYTES);
  }
  if (sceVideoOutSubmitFlip(g_video.handle, (int)(fid % 2), ORBIS_VIDEO_OUT_FLIP_VSYNC, fid) == 0 &&
      g_video.has_flip_queue) {
    /* Official OpenOrbis flip-event wait (with 100ms timeout so backgrounding never blocks). */
    for (int tries = 0; tries < 4; tries++) {
      OrbisVideoOutFlipStatus fs;
      memset(&fs, 0, sizeof(fs));
      if (sceVideoOutGetFlipStatus(g_video.handle, &fs) != 0 || fs.flipArg == fid) break;
      OrbisKernelEvent evt;
      int cnt = 0;
      OrbisKernelUseconds to = 50000;
      if (sceKernelWaitEqueue(g_video.flip_queue, &evt, 1, &cnt, &to) != 0) break;
    }
  }
  g_video.frame++;
}

static void video_present(void) {
  video_present_ram(NULL);
}

static int copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY);
  if (in < 0) return -1;
  char tmp[512];
  if (snprintf(tmp, sizeof(tmp), "%s.tmp", dst) >= (int)sizeof(tmp)) {
    close(in);
    return -1;
  }
  int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
  if (out < 0) {
    close(in);
    return -1;
  }
  char buf[32768];
  ssize_t n;
  while ((n = read(in, buf, sizeof(buf))) > 0) {
    ssize_t off = 0;
    while (off < n) {
      ssize_t w = write(out, buf + off, (size_t)(n - off));
      if (w <= 0) {
        close(in);
        close(out);
        unlink(tmp);
        return -1;
      }
      off += w;
    }
  }
  close(in);
  close(out);
  if (n < 0 || rename(tmp, dst) != 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

static void write_enter_assign_file(int enter_cross) {
  int fd = open(OC_ENTER_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd >= 0) {
    const char *v = enter_cross ? "cross" : "circle";
    (void)write(fd, v, strlen(v));
    close(fd);
    (void)chmod(OC_ENTER_PATH, 0644);
  }
}

static int register_goldhen_plugin(void) {
  const char *ini = "/data/GoldHEN/plugins.ini";
  const char *entry = "/data/GoldHEN/plugins/orbiscast_audio_tap.prx";
  FILE *f = fopen(ini, "r");
  if (f) {
    char line[512];
    int disabled = 0;
    while (fgets(line, sizeof(line), f)) {
      if (strstr(line, entry)) {
        char *path = line + strspn(line, " \t");
        if (*path == '#' || *path == ';') disabled = 1;
        size_t len = strlen(entry);
        int active = strncmp(path, entry, len) == 0 && !path[len + strspn(path + len, " \t\r\n")];
        if (active) return fclose(f);
      }
    }
    int failed = ferror(f);
    if (fclose(f) || failed) return -1;
    if (disabled) return 1;
  } else if (errno != ENOENT) {
    return -1;
  }
  f = fopen(ini, "a");
  if (!f) return -1;
  int written = fprintf(f, "\n[default]\n%s\n", entry);
  return fclose(f) || written < 0 ? -1 : 0;
}

static int http_request(uint16_t port, const char *method, const char *path, char *body, size_t body_cap) {
  if (body && body_cap > 0) body[0] = '\0';
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
    close(fd);
    return -1;
  }
  char req[256];
  int rn = snprintf(req, sizeof(req),
                    "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\n\r\n",
                    method, path);
  if (rn > 0) (void)send(fd, req, (size_t)rn, 0);
  char resp[4096];
  size_t got = 0;
  while (got + 1 < sizeof(resp)) {
    ssize_t n = recv(fd, resp + got, sizeof(resp) - 1 - got, 0);
    if (n <= 0) break;
    got += (size_t)n;
  }
  resp[got] = '\0';
  close(fd);
  if (got == 0) return -1;
  const char *sep = strstr(resp, "\r\n\r\n");
  if (body && body_cap > 0) {
    const char *src = sep ? sep + 4 : resp;
    snprintf(body, body_cap, "%s", src);
  }
  return strstr(resp, " 200 ") != NULL ? 0 : -1;
}

static int probe_daemon_port(uint16_t port, int *version_match) {
  if (version_match) *version_match = 1;
  char resp[1024];
  if (http_request(port, "GET", "/rtmp/status", resp, sizeof(resp)) != 0) return 0;
  if (strstr(resp, "\"active\":") == NULL) return 0;
  if (version_match) {
    char needle[64];
    snprintf(needle, sizeof(needle), "\"version\":\"%s\"", ORBISCAST_VERSION);
    *version_match = (strstr(resp, needle) != NULL);
  }
  return 1;
}

static uint16_t find_daemon_port(int *version_match) {
  for (uint16_t p = OC_HTTP_PORT_BASE; p < OC_HTTP_PORT_BASE + OC_HTTP_PORT_SCAN; p++) {
    if (probe_daemon_port(p, version_match)) return p;
  }
  return 0;
}

static int launch_daemon_via_binloader(const char *elf_path, int *binloader_ok, int *version_match) {
  *binloader_ok = 1;
  *version_match = 1;
  uint16_t existing = find_daemon_port(version_match);
  if (existing) return (int)existing;
  int in = open(elf_path, O_RDONLY);
  if (in < 0) return 0;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    close(in);
    return 0;
  }
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(9090);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
    char buf[32768];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
      ssize_t off = 0;
      while (off < n) {
        ssize_t w = send(fd, buf + off, (size_t)(n - off), 0);
        if (w <= 0) break;
        off += w;
      }
    }
  } else {
    *binloader_ok = 0;
  }
  close(fd);
  close(in);
  if (!*binloader_ok) return 0;
  for (int i = 0; i < 20; i++) {
    uint16_t port = find_daemon_port(version_match);
    if (port) return (int)port;
    usleep(250000);
  }
  return 0;
}

static int read_problem_summary(int had_before, time_t mtime_before, char *out, size_t cap) {
  if (!out || cap == 0) return 0;
  out[0] = '\0';
  struct stat st;
  if (stat("/data/pbs/ps4/problems.txt", &st) != 0) return 0;
  if (had_before && st.st_mtime == mtime_before) return 0;
  FILE *f = fopen("/data/pbs/ps4/problems.txt", "r");
  if (!f) return 0;
  char line[256], last[256];
  last[0] = '\0';
  while (fgets(line, sizeof(line), f)) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    if (strncmp(line, "FATAL ", 6) == 0 || strncmp(line, "SUMMARY ", 8) == 0) {
      snprintf(last, sizeof(last), "%s", line);
    }
  }
  fclose(f);
  if (!last[0]) return 0;
  snprintf(out, cap, "%s", last);
  return 1;
}

static void send_launcher_notify(const char *text) {
  OrbisNotificationRequest req;
  memset(&req, 0, sizeof(req));
  req.type = NotificationRequest;
  req.useIconImageUri = 1;
  req.targetId = -1;
  snprintf(req.message, sizeof(req.message), "%s", text);
  snprintf(req.iconUri, sizeof(req.iconUri), "cxml://psnotification/tex_icon_system");
  (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static void show_notice(int32_t user_id, const char *text) {
  sceSysmoduleLoadModule(ORBIS_SYSMODULE_MESSAGE_DIALOG);
  if (sceMsgDialogInitialize() < 0) return;
  OrbisMsgDialogUserMessageParam umsg;
  memset(&umsg, 0, sizeof(umsg));
  umsg.buttonType = ORBIS_MSG_DIALOG_BUTTON_TYPE_OK;
  umsg.msg = text;

  OrbisMsgDialogParam param;
  memset(&param, 0, sizeof(param));
  param.baseParam.size = (uint32_t)sizeof(param.baseParam);
  param.baseParam.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&param.baseParam);
  param.size = sizeof(param);
  param.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
  param.userMsgParam = &umsg;
  param.userId = user_id;

  if (sceMsgDialogOpen(&param) >= 0) {
    while (sceMsgDialogUpdateStatus() == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
      video_present();
      usleep(16667);
    }
    sceMsgDialogClose();
  }
  sceMsgDialogTerminate();
}

/* Minimal whitespace-tolerant JSON extractors (handles both compact and pretty-printed Google/Twitch JSON) */
static const char *json_find_val(const char *j, const char *key) {
  if (!j || !key) return NULL;
  char pat[64];
  int plen = snprintf(pat, sizeof(pat), "\"%s\"", key);
  if (plen <= 0) return NULL;
  const char *p = j;
  while ((p = strstr(p, pat)) != NULL) {
    p += plen;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p == ':') {
      p++;
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
      return p;
    }
  }
  return NULL;
}

static int json_get_bool(const char *j, const char *key, int def) {
  const char *p = json_find_val(j, key);
  if (!p) return def;
  if (strncmp(p, "true", 4) == 0) return 1;
  if (strncmp(p, "false", 5) == 0) return 0;
  return def;
}

static uint64_t json_get_u64(const char *j, const char *key, uint64_t def) {
  const char *p = json_find_val(j, key);
  if (!p || *p < '0' || *p > '9') return def;
  return strtoull(p, NULL, 10);
}

static void json_get_str(const char *j, const char *key, char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  const char *p = json_find_val(j, key);
  if (!p || *p != '"') return;
  p++;
  size_t i = 0;
  while (*p && *p != '"' && i + 1 < cap) {
    if (*p == '\\' && p[1]) p++;
    out[i++] = *p++;
  }
  out[i] = '\0';
}

static int http_post_body(uint16_t port, const char *path, const char *ctype,
                          const char *body, char *out, size_t cap) {
  if (out && cap) out[0] = '\0';
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  struct sockaddr_in dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_family = AF_INET;
  dst.sin_port = htons(port);
  dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) < 0) {
    close(fd);
    return -1;
  }
  size_t blen = body ? strlen(body) : 0;
  char hdr[512];
  int hn = snprintf(hdr, sizeof(hdr),
                    "POST %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: %s\r\n"
                    "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                    path, ctype ? ctype : "text/plain", blen);
  if (hn > 0) (void)send(fd, hdr, (size_t)hn, 0);
  if (blen > 0) (void)send(fd, body, blen, 0);
  size_t total = 0;
  if (out && cap > 1) {
    ssize_t r;
    while (total + 1 < cap && (r = recv(fd, out + total, cap - 1 - total, 0)) > 0) {
      total += (size_t)r;
    }
    out[total] = '\0';
  }
  close(fd);
  return 0;
}

/* Native PS4 HTTPS client using libSceHttp + libSceSsl */
static int g_net_pool = -1;
static int g_ssl_ctx = -1;
static int g_http_ctx = -1;
static int g_http_tpl = -1;

static int oc_ssl_cb(int libssl_id, unsigned int verify_err, void *const ssl_cert[], int cert_num, void *user_arg) {
  (void)libssl_id;
  (void)verify_err;
  (void)ssl_cert;
  (void)cert_num;
  (void)user_arg;
  return 0;
}

static int oc_https_init(void) {
  if (g_http_tpl >= 0) return 0;
  (void)sceNetInit();
  g_net_pool = sceNetPoolCreate("oc_https", 64 * 1024, 0);
  if (g_net_pool < 0) return -1;
  g_ssl_ctx = sceSslInit(128 * 1024);
  if (g_ssl_ctx < 0) return -1;
  g_http_ctx = sceHttpInit(g_net_pool, g_ssl_ctx, 128 * 1024);
  if (g_http_ctx < 0) return -1;
  g_http_tpl = sceHttpCreateTemplate(g_http_ctx, "OrbisCast/" ORBISCAST_VERSION, ORBIS_HTTP_VERSION_1_1, 1);
  if (g_http_tpl < 0) return -1;
  (void)sceHttpsSetSslCallback(g_http_tpl, (OrbisHttpsCallback)oc_ssl_cb, NULL);
  (void)sceHttpSetConnectTimeOut(g_http_tpl, 10 * 1000 * 1000);
  return 0;
}

static int oc_https_request(const char *method, const char *url, const char *ctype,
                            const char *bearer, const char *client_id,
                            const char *body, char *out, size_t cap, int *out_status) {
  if (out && cap) out[0] = '\0';
  if (out_status) *out_status = 0;
  if (oc_https_init() != 0) return -1;

  int conn = sceHttpCreateConnectionWithURL(g_http_tpl, url, false);
  if (conn < 0) return -1;
  size_t blen = body ? strlen(body) : 0;
  int req = sceHttpCreateRequestWithURL2(conn, method, url, (uint64_t)blen);
  if (req < 0) {
    sceHttpDeleteConnection(conn);
    return -1;
  }
  if (ctype) {
    (void)sceHttpAddRequestHeader(req, "Content-Type", ctype, 0);
  }
  if (bearer && bearer[0]) {
    char auth[256];
    snprintf(auth, sizeof(auth), "Bearer %s", bearer);
    (void)sceHttpAddRequestHeader(req, "Authorization", auth, 0);
  }
  if (client_id && client_id[0]) {
    (void)sceHttpAddRequestHeader(req, "Client-Id", client_id, 0);
  }
  int rc = sceHttpSendRequest(req, blen > 0 ? body : NULL, blen);
  if (rc < 0) {
    sceHttpDeleteRequest(req);
    sceHttpDeleteConnection(conn);
    return -1;
  }
  int32_t st = 0;
  (void)sceHttpGetStatusCode(req, &st);
  if (out_status) *out_status = (int)st;
  size_t total = 0;
  if (out && cap > 1) {
    int r;
    while (total + 1 < cap && (r = sceHttpReadData(req, out + total, (uint32_t)(cap - 1 - total))) > 0) {
      total += (size_t)r;
    }
    out[total] = '\0';
  }
  sceHttpDeleteRequest(req);
  sceHttpDeleteConnection(conn);
  return 0;
}

static void json_escape_str(const char *src, char *dst, size_t cap) {
  size_t o = 0;
  for (size_t i = 0; src && src[i] && o + 2 < cap; i++) {
    char c = src[i];
    if (c == '"' || c == '\\') {
      dst[o++] = '\\';
      dst[o++] = c;
    } else if ((unsigned char)c >= 0x20) {
      dst[o++] = c;
    }
  }
  dst[o] = '\0';
}

/* Extract nested JSON string inside an object key, e.g. "twitch":{...,"login":"foo"} */
static void json_get_nested_str(const char *j, const char *obj_key, const char *sub_key, char *out, size_t cap) {
  if (!out || cap == 0) return;
  out[0] = '\0';
  const char *p = json_find_val(j, obj_key);
  if (!p || *p != '{') return;
  const char *end = p;
  for (int quoted = 0; *end && (quoted || *end != '}'); end++) {
    if (*end == '\\' && end[1]) end++;
    else if (*end == '"') quoted = !quoted;
  }
  if (!*end) return;
  size_t len = (size_t)(end - p + 1);
  if (len >= 1024) len = 1023;
  char sub[1024];
  memcpy(sub, p, len);
  sub[len] = '\0';
  json_get_str(sub, sub_key, out, cap);
}

/* /oc/settings as the launcher needs it. Rewriting it from this struct keeps both sign-ins. */
typedef struct {
  char dest[64];
  char tw_token[256];
  char tw_refresh[256];
  char tw_id[64];
  char tw_login[64];
  char yt_name[512]; /* 100 characters, up to 4 bytes each */
} oc_accounts_t;

static int accounts_load(uint16_t port, oc_accounts_t *a) {
  char buf[4096];
  memset(a, 0, sizeof(*a));
  if (http_request(port, "GET", "/oc/settings", buf, sizeof(buf)) != 0 || !strchr(buf, '{')) return -1;
  json_get_str(buf, "dest", a->dest, sizeof(a->dest));
  json_get_nested_str(buf, "twitch", "token", a->tw_token, sizeof(a->tw_token));
  json_get_nested_str(buf, "twitch", "refresh", a->tw_refresh, sizeof(a->tw_refresh));
  json_get_nested_str(buf, "twitch", "id", a->tw_id, sizeof(a->tw_id));
  json_get_nested_str(buf, "twitch", "login", a->tw_login, sizeof(a->tw_login));
  json_get_nested_str(buf, "youtube", "name", a->yt_name, sizeof(a->yt_name));
  return 0;
}

static int accounts_store(uint16_t port, const oc_accounts_t *a) {
  char json[4096], resp[512];
  char dest[128], token[512], refresh[512], id[128], login[128], name[1024];
  json_escape_str(a->dest, dest, sizeof(dest));
  json_escape_str(a->tw_token, token, sizeof(token));
  json_escape_str(a->tw_refresh, refresh, sizeof(refresh));
  json_escape_str(a->tw_id, id, sizeof(id));
  json_escape_str(a->tw_login, login, sizeof(login));
  json_escape_str(a->yt_name, name, sizeof(name));
  size_t n = (size_t)snprintf(json, sizeof(json), "{\"dest\":\"%s\"", dest);
  if (a->tw_id[0])
    n += (size_t)snprintf(json + n, sizeof(json) - n,
                          ",\"twitch\":{\"token\":\"%s\",\"refresh\":\"%s\",\"id\":\"%s\",\"login\":\"%s\"}",
                          token, refresh, id, login);
  if (a->yt_name[0]) n += (size_t)snprintf(json + n, sizeof(json) - n, ",\"youtube\":{\"name\":\"%s\"}", name);
  snprintf(json + n, sizeof(json) - n, "}");
  return http_post_body(port, "/oc/settings", "application/json", json, resp, sizeof(resp)) == 0 &&
                 strstr(resp, "\"ok\":true")
             ? 0
             : -1;
}

/* op is save, select or forget; url is only used by save. Returns 1 when the daemon predates the
 * request: after an update the previous daemon runs until the console restarts. */
static int account_request(uint16_t port, const char *op, const char *service, const char *url) {
  char path[64], resp[512];
  snprintf(path, sizeof(path), "/rtmp/account?%s=%s", op, service);
  if (http_post_body(port, path, "text/plain", url ? url : "", resp, sizeof(resp)) != 0) return -1;
  if (strstr(resp, "\"ok\":true")) return 0;
  return strstr(resp, "Unavailable route") ? 1 : -1;
}

static int account_save(uint16_t port, const char *service, const char *url) {
  char resp[512];
  int rc = account_request(port, "save", service, url);
  if (rc != 1) return rc;
  return http_post_body(port, "/rtmp/config", "text/plain", url, resp, sizeof(resp)) == 0 &&
                 strstr(resp, "\"ok\":true")
             ? 0
             : -1;
}

/* Streams to the previous account again when the settings that name the new one weren't stored. */
static void account_restore(uint16_t port, const oc_accounts_t *a, const char *previous) {
  if ((strcmp(previous, "Twitch") == 0 && a->tw_id[0]) || (strcmp(previous, "YouTube") == 0 && a->yt_name[0]))
    (void)account_request(port, "select", previous, NULL);
}

static int account_select(uint16_t port, const char *service) {
  oc_accounts_t a;
  char previous[sizeof(a.dest)];
  if (accounts_load(port, &a) != 0 || account_request(port, "select", service, NULL) != 0) return -1;
  memcpy(previous, a.dest, sizeof(previous));
  snprintf(a.dest, sizeof(a.dest), "%s", service);
  if (accounts_store(port, &a) == 0) return 0;
  account_restore(port, &a, previous);
  return -1;
}

static int account_sign_out(uint16_t port, const char *service) {
  oc_accounts_t a;
  if (accounts_load(port, &a) != 0 || account_request(port, "forget", service, NULL) < 0) return -1;
  if (strcmp(service, "YouTube") == 0) a.yt_name[0] = '\0';
  else a.tw_id[0] = '\0';
  return accounts_store(port, &a);
}

/* Native PS4 On-Screen Keyboard (SceImeDialog) using UTF-16LE buffer */
static int oc_ime_prompt(int32_t user_id, const char *title_ascii, const char *ph_ascii,
                         int is_password, char *out, size_t out_cap, const uint32_t *ram_fb) {
  (void)sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
  uint16_t title16[64], ph16[64], buf16[512];
  memset(title16, 0, sizeof(title16));
  memset(ph16, 0, sizeof(ph16));
  memset(buf16, 0, sizeof(buf16));
  for (size_t i = 0; title_ascii && title_ascii[i] && i + 1 < 64; i++) title16[i] = (uint8_t)title_ascii[i];
  for (size_t i = 0; ph_ascii && ph_ascii[i] && i + 1 < 64; i++) ph16[i] = (uint8_t)ph_ascii[i];

  OrbisImeDialogSetting s;
  memset(&s, 0, sizeof(s));
  s.userId = (uint32_t)user_id;
  s.type = ORBIS_TYPE_BASIC_LATIN;
  s.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
  s.option = is_password ? 0x00000002u /* PASSWORD */ : 0u;
  s.maxTextLength = 500;
  s.inputTextBuffer = (wchar_t *)buf16;
  s.posx = 1920.0f * 0.5f;
  s.posy = 1080.0f * 0.5f;
  s.horizontalAlignment = ORBIS_H_CENTER;
  s.verticalAlignment = ORBIS_V_CENTER;
  s.placeholder = (const wchar_t *)ph16;
  s.title = (const wchar_t *)title16;

  if (sceImeDialogInit(&s, NULL) < 0) return -1;
  while (sceImeDialogGetStatus() == ORBIS_DIALOG_STATUS_RUNNING) {
    video_present_ram(ram_fb);
  }
  OrbisDialogResult res;
  memset(&res, 0, sizeof(res));
  (void)sceImeDialogGetResult(&res);
  (void)sceImeDialogTerm();

  if (res.endstatus != ORBIS_DIALOG_OK) return 0;
  size_t o = 0;
  for (size_t i = 0; i < 511 && buf16[i] && o + 1 < out_cap; i++) {
    if (buf16[i] < 0x80) out[o++] = (char)buf16[i];
  }
  out[o] = '\0';
  return o > 0 ? 1 : 0;
}

static void poll_daemon(uint16_t port, oc_state_t *st) {
  char buf[4096];
  if (http_request(port, "GET", "/rtmp/status", buf, sizeof(buf)) == 0) {
    st->active = json_get_bool(buf, "active", 0);
    st->connected = json_get_bool(buf, "connected", 0);
    st->configured = json_get_bool(buf, "configured", 0);
    st->standby = json_get_bool(buf, "standby", 0);
    st->mic = strstr(buf, "\"mic\":") ? (int)json_get_u64(buf, "mic", 0) : -1;
    st->uptime_s = json_get_u64(buf, "uptime_s", 0);
    st->kbps = json_get_u64(buf, "kbps", 0);
    st->frames_sent = json_get_u64(buf, "frames_sent", 0);
    st->audio_sent = json_get_u64(buf, "audio_sent", 0);
    st->frames_dropped = json_get_u64(buf, "frames_dropped", 0);
    st->reconnects = json_get_u64(buf, "reconnects", 0);
    json_get_str(buf, "lan_ip", st->lan_ip, sizeof(st->lan_ip));
    json_get_str(buf, "live_service", st->live_service, sizeof(st->live_service));
    json_get_str(buf, "live_host", st->live_host, sizeof(st->live_host));
  }
  if (http_request(port, "GET", "/status.json", buf, sizeof(buf)) == 0) {
    st->recording = json_get_bool(buf, "recording", 0);
    st->rec_seconds = json_get_u64(buf, "recording_seconds", 0);
  }
  if (http_request(port, "GET", "/config.json", buf, sizeof(buf)) == 0) {
    st->fps = (int)json_get_u64(buf, "fps", 60);
    st->profile_changing = json_get_bool(buf, "profile_changing", 0);
    st->bitrate_max_kbps = (int)json_get_u64(buf, "bitrate_max_kbps", 15000);
    st->bitrate_changing = json_get_bool(buf, "bitrate_changing", 0);
    /* Until a change lands, keep showing the value the user picked. */
    if (!st->profile_changing) st->height = (int)json_get_u64(buf, "height", 720);
    if (!st->bitrate_changing) st->bitrate_kbps = (int)json_get_u64(buf, "bitrate_kbps", 4500);
    st->res_count = 0;
    const char *rp = strstr(buf, "\"resolutions\":[");
    if (rp) {
      rp += 15;
      while (*rp && *rp != ']' && st->res_count < 6) {
        while (*rp == ' ' || *rp == ',') rp++;
        if (*rp >= '0' && *rp <= '9') {
          char *end = NULL;
          unsigned long v = strtoul(rp, &end, 10);
          if (v > 0) st->resolutions[st->res_count++] = (int)v;
          rp = end ? end : rp + 1;
        } else {
          break;
        }
      }
    }
  }
  if (http_request(port, "GET", "/oc/settings", buf, sizeof(buf)) == 0) {
    json_get_str(buf, "dest", st->dest, sizeof(st->dest));
    json_get_nested_str(buf, "twitch", "login", st->twitch_login, sizeof(st->twitch_login));
    json_get_nested_str(buf, "twitch", "id", st->twitch_id, sizeof(st->twitch_id));
    json_get_nested_str(buf, "youtube", "name", st->youtube_name, sizeof(st->youtube_name));
  }
  if (http_request(port, "GET", "/recordings", buf, sizeof(buf)) == 0) {
    int count = 0;
    uint64_t total_b = 0;
    const char *p = buf;
    while ((p = strstr(p, "\"bytes\":")) != NULL) {
      p += 8;
      while (*p == ' ') p++;
      if (*p >= '0' && *p <= '9') {
        total_b += strtoull(p, NULL, 10);
        count++;
      }
    }
    st->rec_count = count;
    st->rec_bytes = total_b;
  }
}

typedef struct {
  pthread_mutex_t mu;
  oc_state_t state;
  uint16_t port;
  volatile int stop;
  volatile int wake_now;
} oc_poller_t;

static void *poller_main(void *arg) {
  oc_poller_t *pl = (oc_poller_t *)arg;
  while (!pl->stop) {
    oc_state_t tmp;
    pthread_mutex_lock(&pl->mu);
    tmp = pl->state;
    pl->wake_now = 0;
    pthread_mutex_unlock(&pl->mu);

    poll_daemon(pl->port, &tmp);

    pthread_mutex_lock(&pl->mu);
    pl->state = tmp;
    pthread_mutex_unlock(&pl->mu);

    int naps = tmp.profile_changing || tmp.bitrate_changing ? 4 : 30;
    for (int i = 0; i < naps && !pl->stop && !pl->wake_now; i++) {
      usleep(50000);
    }
  }
  return NULL;
}

/* Native OAuth Device Code sign-in worker (YouTube & Twitch) */
typedef struct {
  pthread_mutex_t mu;
  int active;
  int is_youtube;
  volatile int cancel;
  uint16_t port;
  oc_poller_t *poller;
  char title[64];
  char url[128];
  char code[64];
  char wait_msg[128];
  int done;
  char done_toast[160];
} oc_signin_t;

static void strip_url_prefix(const char *raw, char *out, size_t cap) {
  const char *p = raw;
  if (strncmp(p, "https://", 8) == 0) p += 8;
  else if (strncmp(p, "http://", 7) == 0) p += 7;
  if (strncmp(p, "www.", 4) == 0) p += 4;
  size_t i = 0;
  while (p[i] && p[i] != '?' && i + 1 < cap) {
    out[i] = p[i];
    i++;
  }
  out[i] = '\0';
}

static void *signin_worker(void *arg) {
  oc_signin_t *si = (oc_signin_t *)arg;
  char body[512];
  char resp[16384];
  int st = 0;
  const char *dev_url = si->is_youtube ? "https://oauth2.googleapis.com/device/code"
                                       : "https://id.twitch.tv/oauth2/device";
  const char *tok_url = si->is_youtube ? "https://oauth2.googleapis.com/token"
                                       : "https://id.twitch.tv/oauth2/token";

  if (si->is_youtube) {
    snprintf(body, sizeof(body),
             "client_id=%s&scope=https%%3A%%2F%%2Fwww.googleapis.com%%2Fauth%%2Fyoutube.readonly",
             ORBISCAST_GOOGLE_CLIENT_ID);
  } else {
    snprintf(body, sizeof(body),
             "client_id=%s&scopes=channel%%3Aread%%3Astream_key%%20channel%%3Amanage%%3Abroadcast%%20clips%%3Aedit%%20user%%3Awrite%%3Achat",
             OC_TWITCH_CLIENT_ID);
  }

  if (oc_https_request("POST", dev_url, "application/x-www-form-urlencoded", NULL, NULL,
                       body, resp, sizeof(resp), &st) != 0) {
    pthread_mutex_lock(&si->mu);
    snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't reach %s. Check your PS4 internet connection.",
             si->is_youtube ? "Google" : "Twitch");
    si->done = 1;
    pthread_mutex_unlock(&si->mu);
    return NULL;
  }

  char dev_code[256], user_code[64], vurl[256];
  json_get_str(resp, "device_code", dev_code, sizeof(dev_code));
  json_get_str(resp, "user_code", user_code, sizeof(user_code));
  json_get_str(resp, "verification_url", vurl, sizeof(vurl));
  if (!vurl[0]) json_get_str(resp, "verification_uri", vurl, sizeof(vurl));
  uint64_t interval = json_get_u64(resp, "interval", 5);
  uint64_t expires = json_get_u64(resp, "expires_in", 600);
  if (interval < 2) interval = 5;
  if (!dev_code[0] || !user_code[0] || !vurl[0]) {
    pthread_mutex_lock(&si->mu);
    snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't get a sign-in code. Try again.");
    si->done = 1;
    pthread_mutex_unlock(&si->mu);
    return NULL;
  }

  char disp_url[128];
  strip_url_prefix(vurl, disp_url, sizeof(disp_url));
  pthread_mutex_lock(&si->mu);
  snprintf(si->url, sizeof(si->url), "%s", disp_url);
  snprintf(si->code, sizeof(si->code), "%s", user_code);
  snprintf(si->wait_msg, sizeof(si->wait_msg), "Waiting for you to approve\xe2\x80\xa6");
  pthread_mutex_unlock(&si->mu);

  uint64_t deadline = oc_now_ms() + expires * 1000ULL;
  char access_tok[512] = "";
  char refresh_tok[512] = "";

  while (!si->cancel && oc_now_ms() < deadline) {
    for (uint64_t w = 0; w < interval * 20ULL && !si->cancel; w++) usleep(50000);
    if (si->cancel) break;

    if (si->is_youtube) {
      snprintf(body, sizeof(body),
               "client_id=%s&client_secret=%s&device_code=%s&grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code",
               ORBISCAST_GOOGLE_CLIENT_ID, ORBISCAST_GOOGLE_CLIENT_SECRET, dev_code);
    } else {
      snprintf(body, sizeof(body),
               "client_id=%s&device_code=%s&grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code",
               OC_TWITCH_CLIENT_ID, dev_code);
    }
    if (oc_https_request("POST", tok_url, "application/x-www-form-urlencoded", NULL, NULL,
                         body, resp, sizeof(resp), &st) != 0) {
      continue;
    }
    json_get_str(resp, "access_token", access_tok, sizeof(access_tok));
    if (access_tok[0]) {
      json_get_str(resp, "refresh_token", refresh_tok, sizeof(refresh_tok));
      break;
    }
    char err[64];
    json_get_str(resp, "error", err, sizeof(err));
    if (!err[0]) json_get_str(resp, "message", err, sizeof(err));
    if (strcmp(err, "slow_down") == 0) {
      interval += 5;
      continue;
    }
    if (strcmp(err, "authorization_pending") == 0) {
      continue;
    }
    pthread_mutex_lock(&si->mu);
    snprintf(si->done_toast, sizeof(si->done_toast), "%s",
             (strcmp(err, "access_denied") == 0 || strcmp(err, "authorization_denied") == 0)
                 ? "Sign-in was declined."
                 : "The code expired. Sign in again to get a new one.");
    si->done = 1;
    pthread_mutex_unlock(&si->mu);
    return NULL;
  }

  if (si->cancel) {
    pthread_mutex_lock(&si->mu);
    si->done_toast[0] = '\0';
    si->done = 1;
    pthread_mutex_unlock(&si->mu);
    return NULL;
  }
  if (!access_tok[0]) {
    pthread_mutex_lock(&si->mu);
    snprintf(si->done_toast, sizeof(si->done_toast), "The code expired. Sign in again to get a new one.");
    si->done = 1;
    pthread_mutex_unlock(&si->mu);
    return NULL;
  }

  char rtmp_url[512] = "";
  oc_accounts_t account;
  memset(&account, 0, sizeof(account));
  char acct_name[96] = "";

  if (si->is_youtube) {
    if (oc_https_request("GET", "https://www.googleapis.com/youtube/v3/channels?part=snippet&mine=true",
                         NULL, access_tok, NULL, NULL, resp, sizeof(resp), &st) != 0 ||
        st < 200 || st >= 300) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't read your YouTube channel.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    json_get_str(resp, "title", account.yt_name, sizeof(account.yt_name));
    snprintf(acct_name, sizeof(acct_name), "%s", account.yt_name);
    if (!acct_name[0]) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast), "This Google account has no YouTube channel.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    if (oc_https_request("GET", "https://www.googleapis.com/youtube/v3/liveStreams?part=snippet,cdn&mine=true&maxResults=50",
                         NULL, access_tok, NULL, NULL, resp, sizeof(resp), &st) != 0 ||
        st < 200 || st >= 300) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast),
               strstr(resp, "liveStreamingNotEnabled")
                   ? "Live streaming isn't enabled on this YouTube channel."
                   : "Couldn't read your YouTube stream key.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    char ing_addr[256] = "", stream_name[256] = "";
    const char *pick = strstr(resp, "\"Default stream key\"");
    if (!pick) pick = resp;
    json_get_str(pick, "ingestionAddress", ing_addr, sizeof(ing_addr));
    json_get_str(pick, "streamName", stream_name, sizeof(stream_name));
    if (!ing_addr[0] || !stream_name[0]) {
      json_get_str(resp, "ingestionAddress", ing_addr, sizeof(ing_addr));
      json_get_str(resp, "streamName", stream_name, sizeof(stream_name));
    }
    if (!ing_addr[0] || !stream_name[0]) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast),
               "No stream key yet. Open YouTube Studio Go live once, then sign in again.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    snprintf(rtmp_url, sizeof(rtmp_url), "%s/%s", ing_addr, stream_name);
  } else {
    if (oc_https_request("GET", "https://api.twitch.tv/helix/users",
                         NULL, access_tok, OC_TWITCH_CLIENT_ID, NULL, resp, sizeof(resp), &st) != 0 ||
        st < 200 || st >= 300) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't read your Twitch account.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    char tw_id[64] = "", tw_login[64] = "";
    json_get_str(resp, "id", tw_id, sizeof(tw_id));
    json_get_str(resp, "login", tw_login, sizeof(tw_login));
    if (!tw_id[0] || !tw_login[0]) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't read your Twitch account.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    char key_url[160];
    snprintf(key_url, sizeof(key_url), "https://api.twitch.tv/helix/streams/key?broadcaster_id=%s", tw_id);
    if (oc_https_request("GET", key_url, NULL, access_tok, OC_TWITCH_CLIENT_ID, NULL, resp, sizeof(resp), &st) != 0 ||
        st < 200 || st >= 300) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't read your Twitch stream key.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    char skey[256] = "";
    json_get_str(resp, "stream_key", skey, sizeof(skey));
    if (!skey[0]) {
      pthread_mutex_lock(&si->mu);
      snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't read your Twitch stream key.");
      si->done = 1;
      pthread_mutex_unlock(&si->mu);
      return NULL;
    }
    snprintf(rtmp_url, sizeof(rtmp_url), "rtmp://ingest.global-contribute.live-video.net/app/%s", skey);
    snprintf(acct_name, sizeof(acct_name), "@%s", tw_login);
    snprintf(account.tw_token, sizeof(account.tw_token), "%s", access_tok);
    snprintf(account.tw_refresh, sizeof(account.tw_refresh), "%s", refresh_tok);
    snprintf(account.tw_id, sizeof(account.tw_id), "%s", tw_id);
    snprintf(account.tw_login, sizeof(account.tw_login), "%s", tw_login);
  }

  if (si->cancel) {
    pthread_mutex_lock(&si->mu);
    si->done_toast[0] = '\0';
    si->done = 1;
    pthread_mutex_unlock(&si->mu);
    return NULL;
  }

  const char *service = si->is_youtube ? "YouTube" : "Twitch";
  oc_accounts_t saved;
  int ok2 = accounts_load(si->port, &saved) == 0 && account_save(si->port, service, rtmp_url) == 0;
  if (ok2) {
    const oc_accounts_t before = saved;
    if (si->is_youtube) {
      snprintf(saved.yt_name, sizeof(saved.yt_name), "%s", account.yt_name);
    } else {
      memcpy(saved.tw_token, account.tw_token, sizeof(saved.tw_token));
      memcpy(saved.tw_refresh, account.tw_refresh, sizeof(saved.tw_refresh));
      memcpy(saved.tw_id, account.tw_id, sizeof(saved.tw_id));
      memcpy(saved.tw_login, account.tw_login, sizeof(saved.tw_login));
    }
    snprintf(saved.dest, sizeof(saved.dest), "%s", service);
    ok2 = accounts_store(si->port, &saved) == 0;
    if (!ok2 && strcmp(before.dest, service) != 0) account_restore(si->port, &before, before.dest);
  }
  if (si->poller) si->poller->wake_now = 1;

  pthread_mutex_lock(&si->mu);
  if (ok2) {
    snprintf(si->done_toast, sizeof(si->done_toast), "Signed in as %s. Stream key saved on the console.", acct_name);
  } else {
    snprintf(si->done_toast, sizeof(si->done_toast), "Couldn't save stream key on the console.");
  }
  si->done = 1;
  pthread_mutex_unlock(&si->mu);
  return NULL;
}

static void save_manual_dest(uint16_t port, oc_poller_t *poller, const char *dest_name,
                             const char *rtmp_url, char *toast, size_t toast_cap) {
  char resp[512];
  if (http_post_body(port, "/rtmp/config", "text/plain", rtmp_url, resp, sizeof(resp)) != 0 ||
      !strstr(resp, "\"ok\":true")) {
    snprintf(toast, toast_cap, "That stream address or key wasn't accepted.");
    return;
  }
  /* A pasted Twitch or YouTube key replaces that service's sign-in; the other one stays. */
  oc_accounts_t a;
  int ok = accounts_load(port, &a) == 0;
  if (ok && strcmp(dest_name, "Twitch") == 0 && a.tw_id[0]) {
    ok = account_request(port, "forget", dest_name, NULL) >= 0;
    a.tw_id[0] = '\0';
  } else if (ok && strcmp(dest_name, "YouTube") == 0 && a.yt_name[0]) {
    ok = account_request(port, "forget", dest_name, NULL) >= 0;
    a.yt_name[0] = '\0';
  }
  snprintf(a.dest, sizeof(a.dest), "%s", dest_name);
  if (ok && accounts_store(port, &a) == 0) {
    snprintf(toast, toast_cap, "%s saved on the console.", dest_name);
  } else {
    snprintf(toast, toast_cap, "Couldn't save settings on the console.");
  }
  if (poller) poller->wake_now = 1;
}

int main(void) {
  (void)sceCommonDialogInitialize();
  sceUserServiceInitialize(NULL);

  int32_t enter_assign = 0;
  (void)sceSystemServiceParamGetInt(1000, &enter_assign);
  int enter_cross = (enter_assign == 1);

  mkdir("/data/orbiscast", 0755);
  mkdir("/data/orbiscast/web", 0755);
  mkdir("/data/GoldHEN", 0755);
  mkdir("/data/GoldHEN/plugins", 0755);

  write_enter_assign_file(enter_cross);
  copy_file("/app0/oc_index.html", "/data/orbiscast/web/index.html");
  copy_file("/app0/oc_app.html", "/data/orbiscast/web/app.html");
  copy_file("/app0/oc_overlay.html", "/data/orbiscast/web/overlay.html");
  copy_file("/app0/oc_oauth.js", "/data/orbiscast/web/oauth.js");
  int audio_install = copy_file("/app0/orbiscast_audio_tap.prx", "/data/GoldHEN/plugins/orbiscast_audio_tap.prx");
  if (!audio_install) audio_install = register_goldhen_plugin();
  if (audio_install > 0) {
    send_launcher_notify("Game audio is disabled in GoldHEN plugins.ini.");
  } else if (audio_install < 0) {
    send_launcher_notify("Game audio plugin installation failed. Check GoldHEN storage and reopen OrbisCast.");
  }
  copy_file("/app0/orbiscast-daemon.elf", "/data/orbiscast/orbiscast-daemon.elf");

  struct stat prob_before;
  int had_prob_before = (stat("/data/pbs/ps4/problems.txt", &prob_before) == 0);
  int binloader_ok = 0;
  int version_match = 1;
  int daemon_port = launch_daemon_via_binloader("/data/orbiscast/orbiscast-daemon.elf", &binloader_ok, &version_match);
  if (daemon_port && !version_match) {
    send_launcher_notify("OrbisCast v" ORBISCAST_VERSION " installed. Reboot once to load the updated daemon.");
  }

  int32_t user_id = 0;
  sceUserServiceGetInitialUser(&user_id);
  if (video_init() < 0) {
    send_launcher_notify("OrbisCast couldn't open the TV display. Open Web Studio on port 7520 or reopen OrbisCast.");
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }

  /* Pre-render static background and bake Inter glyph cache in cached system RAM */
  uint32_t *bg_buf = (uint32_t *)malloc(OC_VIDEO_BYTES);
  uint32_t *ram_fb = (uint32_t *)malloc(OC_VIDEO_BYTES);
  xmb_fonts_t fonts;
  if (!bg_buf || !ram_fb || xmb_fonts_init(&fonts, "/app0/oc_font_reg.ttf", "/app0/oc_font_sb.ttf") != 0) {
    send_launcher_notify("OrbisCast couldn't initialize display resources.");
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }
  xmb_render_static_bg(bg_buf);
  video_present_ram(bg_buf);
  sceSystemServiceHideSplashScreen();

  if (!daemon_port) {
    if (!binloader_ok) {
      show_notice(user_id,
                  "OrbisCast couldn't connect to BinLoader on port 9090.\nTurn on BinLoader Server (or Payload Loader) in GoldHEN Settings, then open OrbisCast again.");
    } else {
      char summary[256], msg[512];
      if (read_problem_summary(had_prob_before, had_prob_before ? prob_before.st_mtime : 0, summary, sizeof(summary))) {
        snprintf(msg, sizeof(msg),
                 "OrbisCast couldn't start.\n%s\nDisconnect Remote Play if active, or check /data/pbs/ps4/problems.txt.",
                 summary);
      } else {
        snprintf(msg, sizeof(msg),
                 "OrbisCast daemon exited before starting (no new log written).\nDisconnect Remote Play if active, or check /data/pbs/ps4/problems.txt.");
      }
      show_notice(user_id, msg);
    }
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }

  (void)scePadInit();
  int32_t pad_handle = scePadOpen(user_id, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL);

  uint32_t enter_mask = enter_cross ? ORBIS_PAD_BUTTON_CROSS : ORBIS_PAD_BUTTON_CIRCLE;
  uint32_t cancel_mask = enter_cross ? ORBIS_PAD_BUTTON_CIRCLE : ORBIS_PAD_BUTTON_CROSS;

  oc_poller_t poller;
  memset(&poller, 0, sizeof(poller));
  pthread_mutex_init(&poller.mu, NULL);
  poller.port = (uint16_t)daemon_port;
  poll_daemon((uint16_t)daemon_port, &poller.state);

  pthread_t poll_th;
  int poll_th_ok = (pthread_create(&poll_th, NULL, poller_main, &poller) == 0);

  oc_signin_t signin;
  memset(&signin, 0, sizeof(signin));
  pthread_mutex_init(&signin.mu, NULL);
  pthread_t signin_th;
  int signin_th_running = 0;

  int cat = (!poller.state.configured && !poller.state.dest[0]) ? 1 : 0;
  int item = 0;
  float cat_anim = (float)cat;
  float item_anim = 0.0f;
  float scroll_anim = 0.0f;
  float list_shift_x = 0.0f;
  float list_alpha = 1.0f;
  float toast_alpha = 0.0f;
  int menu_shown = 0, menu_action = ACT_NONE, menu_item = 0;
  float menu_item_anim = 0.0f, menu_open = 0.0f;

  char toast[160] = "";
  uint64_t toast_until = 0;
  uint32_t prev_btn = 0;
  int prev_dir = 0;
  uint64_t next_dir_ms = 0;
  uint64_t prev_frame_ms = oc_now_ms();

  xmb_qr_t qr;
  memset(&qr, 0, sizeof(qr));
  char qr_url[96] = "";
  xmb_qr_t star_qr;
  xmb_qr_encode(OC_REPO_URL, &star_qr);
  oc_state_t prev_st;
  memset(&prev_st, 0, sizeof(prev_st));
  int force_redraw = 2;
  int prev_si_active = 0;
  char prev_si_code[64] = "";
  char prev_si_wait[128] = "";

  for (;;) {
    oc_sys_status_t sys_st;
    memset(&sys_st, 0, sizeof(sys_st));
    if (((oc_sys_get_status_fn)(void *)sceSystemServiceGetStatus)(&sys_st) == 0 && sys_st.is_in_background_execution) {
      /* Suspended in background (user pressed PS button): sleep cleanly with 0% GPU/bus load */
      usleep(100000);
      prev_frame_ms = oc_now_ms();
      force_redraw = 2;
      continue;
    }

    uint64_t now = oc_now_ms();
    float dt = (float)(now - prev_frame_ms) / 1000.0f;
    prev_frame_ms = now;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.050f) dt = 0.050f;

    /* Check if background OAuth sign-in finished */
    if (signin_th_running) {
      int done = 0;
      char dmsg[160] = "";
      pthread_mutex_lock(&signin.mu);
      if (signin.done) {
        done = 1;
        snprintf(dmsg, sizeof(dmsg), "%s", signin.done_toast);
        signin.active = 0;
        signin.done = 0;
      }
      pthread_mutex_unlock(&signin.mu);
      if (done) {
        pthread_join(signin_th, NULL);
        signin_th_running = 0;
        if (dmsg[0]) {
          snprintf(toast, sizeof(toast), "%s", dmsg);
          toast_until = now + 5000;
        }
        poller.wake_now = 1;
      }
    }

    oc_state_t st;
    pthread_mutex_lock(&poller.mu);
    st = poller.state;
    pthread_mutex_unlock(&poller.mu);

    if (st.lan_ip[0]) {
      char want_url[96];
      snprintf(want_url, sizeof(want_url), "http://%s:%u", st.lan_ip, (unsigned)daemon_port);
      if (strcmp(want_url, qr_url) != 0) {
        if (xmb_qr_encode(want_url, &qr) == 0) {
          snprintf(qr_url, sizeof(qr_url), "%s", want_url);
        }
      }
    }

    OrbisPadData pad;
    memset(&pad, 0, sizeof(pad));
    if (pad_handle >= 0 && scePadReadState(pad_handle, &pad) == 0) {
      uint32_t btn = pad.buttons;
      uint32_t pressed = btn & ~prev_btn;
      prev_btn = btn;

      if (signin_th_running) {
        if (pressed & cancel_mask) {
          signin.cancel = 1;
        }
      } else {
        int dir = 0;
        if ((btn & ORBIS_PAD_BUTTON_LEFT) || pad.leftStick.x < 72) dir = 1;
        else if ((btn & ORBIS_PAD_BUTTON_RIGHT) || pad.leftStick.x > 184) dir = 2;
        else if ((btn & ORBIS_PAD_BUTTON_UP) || pad.leftStick.y < 72) dir = 3;
        else if ((btn & ORBIS_PAD_BUTTON_DOWN) || pad.leftStick.y > 184) dir = 4;

        int fire_dir = 0;
        if (dir != 0) {
          if (dir != prev_dir) {
            fire_dir = dir;
            next_dir_ms = now + 240;
          } else if (now >= next_dir_ms) {
            fire_dir = dir;
            next_dir_ms = now + 115;
          }
        }
        prev_dir = dir;

        oc_row_t rows[OC_MAX_ROWS];
        int nrows = oc_build_rows(cat, (uint16_t)daemon_port, &st, rows);
        if (item >= nrows) item = nrows - 1;
        if (item < 0) item = 0;

        if (fire_dir != 0 || (pressed & enter_mask)) {
          force_redraw = 2;
        }
        if (menu_shown) {
          int values[OC_MAX_OPTIONS], current;
          int n = oc_options(&st, menu_action, values, &current);
          if (fire_dir == 3 && menu_item > 0) menu_item--;
          if (fire_dir == 4 && menu_item + 1 < n) menu_item++;
          if ((pressed & (cancel_mask | enter_mask)) || fire_dir == 1) menu_shown = 0;
          if ((pressed & enter_mask) && menu_item < n && menu_item != current) {
            int bitrate = menu_action == ACT_SWITCH_BITRATE, mic = menu_action == ACT_SWITCH_MIC;
            char path[64], resp[512];
            snprintf(path, sizeof(path),
                     mic ? "/mic?volume=%d" : bitrate ? "/capture/bitrate?kbps=%d" : "/capture/profile?height=%d",
                     values[menu_item]);
            if (http_request((uint16_t)daemon_port, "POST", path, resp, sizeof(resp)) == 0 &&
                (!mic || strstr(resp, "\"ok\":true"))) {
              pthread_mutex_lock(&poller.mu);
              if (mic) {
                poller.state.mic = values[menu_item];
              } else if (bitrate) {
                poller.state.bitrate_kbps = values[menu_item];
                poller.state.bitrate_changing = 1;
              } else {
                poller.state.height = values[menu_item];
                poller.state.profile_changing = 1;
              }
              poller.wake_now = 1;
              pthread_mutex_unlock(&poller.mu);
            } else {
              snprintf(toast, sizeof(toast), mic ? "Couldn't change the microphone." : bitrate ? "Couldn't change bitrate." : "Couldn't change resolution.");
              toast_until = now + 4500;
            }
          }
          fire_dir = 0;
          pressed = 0;
        }
        if (fire_dir == 1 && cat > 0) {
          cat--;
          item = 0;
          item_anim = 0.0f;
          scroll_anim = 0.0f;
          list_shift_x = -36.0f;
          list_alpha = 0.0f;
        } else if (fire_dir == 2 && cat + 1 < OC_CAT_COUNT) {
          cat++;
          item = 0;
          item_anim = 0.0f;
          scroll_anim = 0.0f;
          list_shift_x = 36.0f;
          list_alpha = 0.0f;
        } else if (fire_dir == 3 && item > 0) {
          item--;
        } else if (fire_dir == 4 && item + 1 < nrows) {
          item++;
        }

        if (pressed & cancel_mask) {
          break;
        }
        if (pressed & enter_mask) {
          oc_row_t *cur = &rows[item];
          if (!cur->disabled && cur->action_id != ACT_NONE) {
            char resp[512];
            if (cur->action_id == ACT_TOGGLE_LIVE) {
              int rc = http_request((uint16_t)daemon_port, "POST", st.active ? "/rtmp/stop" : "/rtmp/start", resp, sizeof(resp));
              if (rc == 0 && strstr(resp, "\"ok\":true")) {
                snprintf(toast, sizeof(toast), "%s", st.active ? "Broadcast ended." : "Starting broadcast\xe2\x80\xa6");
              } else {
                snprintf(toast, sizeof(toast), "Couldn't start the broadcast. Check your network and stream key.");
              }
              toast_until = now + 4500;
              poller.wake_now = 1;
            } else if (cur->action_id == ACT_TOGGLE_REC) {
              (void)http_request((uint16_t)daemon_port, "POST", st.recording ? "/record/stop" : "/record/start", resp, sizeof(resp));
              snprintf(toast, sizeof(toast), "%s", st.recording ? "Recording stopped." : "Recording started.");
              toast_until = now + 4500;
              poller.wake_now = 1;
            } else if (cur->action_id == ACT_SWITCH_RES || cur->action_id == ACT_SWITCH_BITRATE ||
                       cur->action_id == ACT_SWITCH_MIC) {
              int values[OC_MAX_OPTIONS];
              menu_action = cur->action_id;
              (void)oc_options(&st, menu_action, values, &menu_item);
              menu_item_anim = (float)menu_item;
              menu_shown = 1;
            } else if (cur->action_id == ACT_SIGNIN_TWITCH || cur->action_id == ACT_SIGNIN_YOUTUBE) {
              int is_yt = (cur->action_id == ACT_SIGNIN_YOUTUBE);
              const char *service = is_yt ? "YouTube" : "Twitch";
              int signed_in = is_yt ? st.youtube_name[0] != '\0' : st.twitch_login[0] != '\0';
              if (signed_in && strcmp(st.dest, service) != 0 && account_select((uint16_t)daemon_port, service) == 0) {
                snprintf(toast, sizeof(toast), "Destination set to %s.", service);
                toast_until = now + 4500;
                poller.wake_now = 1;
                continue;
              }
              pthread_mutex_lock(&signin.mu);
              signin.active = 1;
              signin.is_youtube = is_yt;
              signin.cancel = 0;
              signin.done = 0;
              signin.port = (uint16_t)daemon_port;
              signin.poller = &poller;
              snprintf(signin.title, sizeof(signin.title), "Sign in to %s", is_yt ? "YouTube" : "Twitch");
              signin.url[0] = '\0';
              signin.code[0] = '\0';
              snprintf(signin.wait_msg, sizeof(signin.wait_msg), "Getting a code\xe2\x80\xa6");
              signin.done_toast[0] = '\0';
              pthread_mutex_unlock(&signin.mu);
              if (pthread_create(&signin_th, NULL, signin_worker, &signin) == 0) {
                signin_th_running = 1;
              } else {
                signin.active = 0;
                snprintf(toast, sizeof(toast), "Couldn't start sign-in.");
                toast_until = now + 4500;
              }
            } else if (cur->action_id == ACT_SIGNOUT_TWITCH || cur->action_id == ACT_SIGNOUT_YOUTUBE) {
              const char *service = cur->action_id == ACT_SIGNOUT_YOUTUBE ? "YouTube" : "Twitch";
              int ok = account_sign_out((uint16_t)daemon_port, service) == 0;
              snprintf(toast, sizeof(toast), ok ? "Signed out of %s." : "Couldn't sign out of %s. Try again.", service);
              toast_until = now + 4500;
              poller.wake_now = 1;
            } else if (cur->action_id == ACT_KEY_FACEBOOK || cur->action_id == ACT_KEY_RESTREAM ||
                       cur->action_id == ACT_KEY_BILIBILI || cur->action_id == ACT_KEY_CUSTOM ||
                       cur->action_id == ACT_KEY_TWITCH || cur->action_id == ACT_KEY_YOUTUBE) {
              char val[512] = "";
              const char *t = "Stream key";
              const char *ph = "Enter stream key";
              int is_pw = 1;
              if (cur->action_id == ACT_KEY_FACEBOOK) { t = "Facebook Live stream key"; ph = "Facebook Live stream key"; }
              else if (cur->action_id == ACT_KEY_RESTREAM) { t = "Restream stream key"; ph = "Restream stream key"; }
              else if (cur->action_id == ACT_KEY_BILIBILI) { t = "Bilibili stream key"; ph = "Bilibili stream key"; }
              else if (cur->action_id == ACT_KEY_CUSTOM) { t = "Custom RTMP"; ph = "rtmps://server/app/key"; is_pw = 0; }
              else if (cur->action_id == ACT_KEY_TWITCH) { t = "Twitch stream key"; ph = "Twitch stream key"; }
              else { t = "YouTube stream key"; ph = "YouTube stream key"; }
              if (oc_ime_prompt(user_id, t, ph, is_pw, val, sizeof(val), ram_fb) == 1 && val[0]) {
                char full[1024];
                int has_scheme = (strncmp(val, "rtmp://", 7) == 0 || strncmp(val, "rtmps://", 8) == 0);
                if (cur->action_id == ACT_KEY_FACEBOOK) {
                  if (has_scheme) snprintf(full, sizeof(full), "%s", val);
                  else snprintf(full, sizeof(full), "rtmps://live-api-s.facebook.com:443/rtmp/%s", val);
                  save_manual_dest((uint16_t)daemon_port, &poller, "Facebook Live", full, toast, sizeof(toast));
                } else if (cur->action_id == ACT_KEY_RESTREAM) {
                  if (has_scheme) snprintf(full, sizeof(full), "%s", val);
                  else snprintf(full, sizeof(full), "rtmp://live.restream.io/live/%s", val);
                  save_manual_dest((uint16_t)daemon_port, &poller, "Restream", full, toast, sizeof(toast));
                } else if (cur->action_id == ACT_KEY_BILIBILI) {
                  if (has_scheme) snprintf(full, sizeof(full), "%s", val);
                  else snprintf(full, sizeof(full), "rtmp://live-push.bilivideo.com/live-bvc/%s", val);
                  save_manual_dest((uint16_t)daemon_port, &poller, "Bilibili", full, toast, sizeof(toast));
                } else if (cur->action_id == ACT_KEY_TWITCH) {
                  if (has_scheme) snprintf(full, sizeof(full), "%s", val);
                  else snprintf(full, sizeof(full), "rtmp://ingest.global-contribute.live-video.net/app/%s", val);
                  save_manual_dest((uint16_t)daemon_port, &poller, "Twitch", full, toast, sizeof(toast));
                } else if (cur->action_id == ACT_KEY_YOUTUBE) {
                  if (has_scheme) snprintf(full, sizeof(full), "%s", val);
                  else snprintf(full, sizeof(full), "rtmp://a.rtmp.youtube.com/live2/%s", val);
                  save_manual_dest((uint16_t)daemon_port, &poller, "YouTube", full, toast, sizeof(toast));
                } else {
                  save_manual_dest((uint16_t)daemon_port, &poller, "Custom RTMP", val, toast, sizeof(toast));
                }
                toast_until = now + 4500;
              }
            }
          }
        }
      }
    }

    /* Frame-rate-independent exponential ease-out (~200ms cubic-bezier feel) */
    float k_cat = 1.0f - expf(-16.0f * dt);
    float k_item = 1.0f - expf(-20.0f * dt);
    cat_anim += ((float)cat - cat_anim) * k_cat;
    if (fabsf((float)cat - cat_anim) < 0.002f) cat_anim = (float)cat;
    item_anim += ((float)item - item_anim) * k_item;
    if (fabsf((float)item - item_anim) < 0.002f) item_anim = (float)item;

    menu_item_anim += ((float)menu_item - menu_item_anim) * k_item;
    if (fabsf((float)menu_item - menu_item_anim) < 0.002f) menu_item_anim = (float)menu_item;
    menu_open += ((float)menu_shown - menu_open) * k_item;
    if (fabsf((float)menu_shown - menu_open) < 0.002f) menu_open = (float)menu_shown;

    float scroll_target = item > 3 ? (float)(item - 3) : 0.0f;
    scroll_anim += (scroll_target - scroll_anim) * k_item;
    if (fabsf(scroll_target - scroll_anim) < 0.002f) scroll_anim = scroll_target;

    list_shift_x *= expf(-18.0f * dt);
    if (fabsf(list_shift_x) < 0.3f) list_shift_x = 0.0f;
    list_alpha += (1.0f - list_alpha) * k_cat;
    if (list_alpha > 0.992f) list_alpha = 1.0f;
    float toast_target = (toast[0] && now < toast_until) ? 1.0f : 0.0f;
    toast_alpha += (toast_target - toast_alpha) * k_cat;
    if (toast_target == 0.0f && toast_alpha < 0.02f) {
      toast_alpha = 0.0f;
      toast[0] = '\0';
    }

    char si_title[64] = "", si_url[128] = "", si_code[64] = "", si_wait[128] = "";
    int si_active = 0;
    pthread_mutex_lock(&signin.mu);
    si_active = signin.active;
    if (si_active) {
      snprintf(si_title, sizeof(si_title), "%s", signin.title);
      snprintf(si_url, sizeof(si_url), "%s", signin.url);
      snprintf(si_code, sizeof(si_code), "%s", signin.code);
      snprintf(si_wait, sizeof(si_wait), "%s", signin.wait_msg);
    }
    pthread_mutex_unlock(&signin.mu);

    oc_render_params_t rp;
    memset(&rp, 0, sizeof(rp));
    rp.cat = cat;
    rp.item = item;
    rp.cat_anim = cat_anim;
    rp.item_anim = item_anim;
    rp.scroll_anim = scroll_anim;
    rp.list_alpha = list_alpha;
    rp.list_shift_x = list_shift_x;
    rp.toast_alpha = toast_alpha;
    rp.enter_cross = enter_cross;
    rp.port = (uint16_t)daemon_port;
    rp.toast = toast;
    oc_row_t shown[OC_MAX_ROWS];
    int nshown = oc_build_rows(cat, (uint16_t)daemon_port, &st, shown);
    int star = item < nshown && shown[item].action_id == ACT_STAR;
    const xmb_qr_t *card = star ? &star_qr : &qr;
    rp.qr = card->size > 0 ? card : NULL;
    rp.qr_url = star ? &OC_REPO_URL[sizeof("https://") - 1] : qr_url;
    rp.qr_label = star ? "Scan to star on GitHub" : "Scan for Web Studio";
    rp.signing = si_active;
    rp.signin_title = si_title;
    rp.signin_url = si_url;
    rp.signin_code = si_code;
    rp.signin_wait = si_wait;
    rp.menu_action = menu_action;
    rp.menu_item_anim = menu_item_anim;
    rp.menu_open = menu_open;

    int animating = (fabsf((float)cat - cat_anim) > 0.001f ||
                     fabsf((float)item - item_anim) > 0.001f ||
                     fabsf(scroll_target - scroll_anim) > 0.001f ||
                     fabsf((float)menu_item - menu_item_anim) > 0.001f ||
                     fabsf((float)menu_shown - menu_open) > 0.001f ||
                     fabsf(list_shift_x) > 0.1f ||
                     list_alpha < 0.995f ||
                     fabsf(toast_target - toast_alpha) > 0.005f);
    int state_changed = (memcmp(&st, &prev_st, sizeof(st)) != 0 ||
                         si_active != prev_si_active ||
                         strcmp(si_code, prev_si_code) != 0 ||
                         strcmp(si_wait, prev_si_wait) != 0);
    if (animating || state_changed || force_redraw > 0) {
      oc_render_frame(ram_fb, bg_buf, &fonts, &st, &rp);
      video_present_ram(ram_fb);
      prev_st = st;
      prev_si_active = si_active;
      snprintf(prev_si_code, sizeof(prev_si_code), "%s", si_code);
      snprintf(prev_si_wait, sizeof(prev_si_wait), "%s", si_wait);
      if (force_redraw > 0) force_redraw--;
    }

    /* Hard-cap main loop to <= 60 Hz so SceShellUI and system IPC are never starved */
    uint64_t elapsed = oc_now_ms() - now;
    if (elapsed < 16ULL) {
      usleep((useconds_t)((16ULL - elapsed) * 1000ULL));
    }
  }

  if (signin_th_running) {
    signin.cancel = 1;
    pthread_join(signin_th, NULL);
  }
  poller.stop = 1;
  if (poll_th_ok) pthread_join(poll_th, NULL);
  if (pad_handle >= 0) scePadClose(pad_handle);
  sceSystemServiceLoadExec("exit", NULL);
  return 0;
}
