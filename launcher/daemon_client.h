#pragma once
/* The app's requests to the daemon. Kept free of console headers so tests/e2e runs the same code. */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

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

/* Stores a finished sign-in and streams to it. account holds only the fields of service. */
static int account_sign_in(uint16_t port, const char *service, const oc_accounts_t *account, const char *url) {
  oc_accounts_t saved;
  if (accounts_load(port, &saved) != 0 || account_save(port, service, url) != 0) return -1;
  const oc_accounts_t before = saved;
  if (strcmp(service, "YouTube") == 0) {
    memcpy(saved.yt_name, account->yt_name, sizeof(saved.yt_name));
  } else {
    memcpy(saved.tw_token, account->tw_token, sizeof(saved.tw_token));
    memcpy(saved.tw_refresh, account->tw_refresh, sizeof(saved.tw_refresh));
    memcpy(saved.tw_id, account->tw_id, sizeof(saved.tw_id));
    memcpy(saved.tw_login, account->tw_login, sizeof(saved.tw_login));
  }
  snprintf(saved.dest, sizeof(saved.dest), "%s", service);
  if (accounts_store(port, &saved) == 0) return 0;
  if (strcmp(before.dest, service) != 0) account_restore(port, &before, before.dest);
  return -1;
}

static void save_manual_dest(uint16_t port, const char *dest_name, const char *rtmp_url, char *toast, size_t toast_cap) {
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
}
