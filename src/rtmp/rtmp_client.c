#define _POSIX_C_SOURCE 200809L

#include "rtmp_client.h"
#include "amf0.h"
#include "rtmp_tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int send_all_raw(int fd, const uint8_t *buf, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = send(fd, buf + off, len - off, 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

static int recv_all_raw(int fd, uint8_t *buf, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = recv(fd, buf + off, len - off, 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

static int rtmp_write_all(ps4_rtmp_t *ctx, const uint8_t *buf, size_t len) {
  if (ctx->tls) {
    return ps4_tls_write_all((ps4_tls_t *)ctx->tls, buf, len);
  }
  return send_all_raw(ctx->fd, buf, len);
}

static int rtmp_flush(ps4_rtmp_t *ctx) {
  if (ctx->tls) {
    return ps4_tls_flush((ps4_tls_t *)ctx->tls);
  }
  return 0;
}

static int rtmp_recv_all(ps4_rtmp_t *ctx, uint8_t *buf, size_t len) {
  if (ctx->tls) {
    return ps4_tls_recv_all((ps4_tls_t *)ctx->tls, buf, len);
  }
  return recv_all_raw(ctx->fd, buf, len);
}

int ps4_rtmp_parse_url(const char *url, ps4_rtmp_url_t *out) {
  if (!url || !out) {
    return -1;
  }
  int use_tls = 0;
  const char *p = NULL;
  if (strncmp(url, "rtmp://", 7) == 0) {
    p = url + 7;
  } else if (strncmp(url, "rtmps://", 8) == 0) {
    use_tls = 1;
    p = url + 8;
  } else {
    return -1;
  }

  memset(out, 0, sizeof(*out));
  out->use_tls = use_tls;

  const char *slash1 = strchr(p, '/');
  if (!slash1 || slash1 == p) {
    return -1;
  }

  const char *colon = memchr(p, ':', (size_t)(slash1 - p));
  size_t host_len = colon ? (size_t)(colon - p) : (size_t)(slash1 - p);
  if (host_len == 0 || host_len >= sizeof(out->host)) {
    return -1;
  }
  memcpy(out->host, p, host_len);
  out->host[host_len] = '\0';

  if (colon) {
    if (colon + 1 >= slash1) {
      return -1;
    }
    for (const char *digit = colon + 1; digit < slash1; digit++) {
      if (*digit < '0' || *digit > '9') {
        return -1;
      }
    }
    unsigned long port = strtoul(colon + 1, NULL, 10);
    if (port == 0 || port > 65535) {
      return -1;
    }
    out->port = (uint16_t)port;
  } else {
    out->port = use_tls ? 443 : 1935;
  }

  const char *app_start = slash1 + 1;
  const char *slash2 = strchr(app_start, '/');
  if (!slash2 || slash2 == app_start) {
    return -1;
  }
  size_t app_len = (size_t)(slash2 - app_start);
  if (app_len >= sizeof(out->app)) {
    return -1;
  }
  memcpy(out->app, app_start, app_len);
  out->app[app_len] = '\0';

  const char *key_start = slash2 + 1;
  size_t key_len = strlen(key_start);
  if (key_len == 0 || key_len >= sizeof(out->stream_key)) {
    return -1;
  }
  memcpy(out->stream_key, key_start, key_len + 1);
  return 0;
}

static int rtmp_send_chunked(ps4_rtmp_t *ctx,
                             uint8_t csid,
                             uint8_t msg_type,
                             uint32_t msg_stream_id,
                             uint32_t ts_ms,
                             const uint8_t *payload,
                             size_t len) {
  uint8_t hdr[16];
  size_t hdr_len = 12;
  uint32_t ts_hdr = ts_ms >= 0xffffff ? 0xffffff : ts_ms;

  hdr[0] = (uint8_t)(csid & 0x3f);
  hdr[1] = (uint8_t)((ts_hdr >> 16) & 0xff);
  hdr[2] = (uint8_t)((ts_hdr >> 8) & 0xff);
  hdr[3] = (uint8_t)(ts_hdr & 0xff);
  hdr[4] = (uint8_t)((len >> 16) & 0xff);
  hdr[5] = (uint8_t)((len >> 8) & 0xff);
  hdr[6] = (uint8_t)(len & 0xff);
  hdr[7] = msg_type;
  hdr[8] = (uint8_t)(msg_stream_id & 0xff);
  hdr[9] = (uint8_t)((msg_stream_id >> 8) & 0xff);
  hdr[10] = (uint8_t)((msg_stream_id >> 16) & 0xff);
  hdr[11] = (uint8_t)((msg_stream_id >> 24) & 0xff);

  if (ts_ms >= 0xffffff) {
    hdr[12] = (uint8_t)((ts_ms >> 24) & 0xff);
    hdr[13] = (uint8_t)((ts_ms >> 16) & 0xff);
    hdr[14] = (uint8_t)((ts_ms >> 8) & 0xff);
    hdr[15] = (uint8_t)(ts_ms & 0xff);
    hdr_len = 16;
  }

  size_t off = 0;
  size_t chunk = len > PS4_RTMP_CHUNK_SIZE ? PS4_RTMP_CHUNK_SIZE : len;
  if (rtmp_write_all(ctx, hdr, hdr_len) != 0) {
    return -1;
  }
  if (chunk > 0 && rtmp_write_all(ctx, payload, chunk) != 0) {
    return -1;
  }
  off += chunk;

  while (off < len) {
    uint8_t cont = (uint8_t)(0xc0 | (csid & 0x3f));
    if (rtmp_write_all(ctx, &cont, 1) != 0) {
      return -1;
    }
    if (ts_ms >= 0xffffff && rtmp_write_all(ctx, hdr + 12, 4) != 0) {
      return -1;
    }
    size_t rem = len - off;
    size_t n = rem > PS4_RTMP_CHUNK_SIZE ? PS4_RTMP_CHUNK_SIZE : rem;
    if (rtmp_write_all(ctx, payload + off, n) != 0) {
      return -1;
    }
    off += n;
  }
  return rtmp_flush(ctx);
}

static int rtmp_handshake(ps4_rtmp_t *ctx) {
  uint8_t c0c1[1 + 1536];
  uint8_t s0s1s2[1 + 1536 + 1536];
  memset(c0c1, 0, sizeof(c0c1));
  c0c1[0] = 0x03;
  for (size_t i = 9; i < sizeof(c0c1); i++) {
    c0c1[i] = (uint8_t)((i * 73 + 19) & 0xff);
  }
  if (rtmp_write_all(ctx, c0c1, sizeof(c0c1)) != 0 || rtmp_flush(ctx) != 0) {
    return -1;
  }
  if (rtmp_recv_all(ctx, s0s1s2, sizeof(s0s1s2)) != 0) {
    return -1;
  }
  if (s0s1s2[0] != 0x03) {
    return -1;
  }
  if (rtmp_write_all(ctx, s0s1s2 + 1, 1536) != 0 || rtmp_flush(ctx) != 0) {
    return -1;
  }
  return 0;
}

static int tcp_connect_host(const char *host, uint16_t port) {
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
  struct addrinfo hints;
  struct addrinfo *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
    return -1;
  }
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (fd < 0) {
    freeaddrinfo(res);
    return -1;
  }
  struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
    close(fd);
    freeaddrinfo(res);
    return -1;
  }
  freeaddrinfo(res);
  return fd;
}

static void drain_server_responses(ps4_rtmp_t *ctx) {
  if (ctx->tls) {
    ps4_tls_drain((ps4_tls_t *)ctx->tls, 150);
    return;
  }
  uint8_t tmp[512];
  struct timeval short_tv = {.tv_sec = 0, .tv_usec = 150000};
  setsockopt(ctx->fd, SOL_SOCKET, SO_RCVTIMEO, &short_tv, sizeof(short_tv));
  while (recv(ctx->fd, tmp, sizeof(tmp), 0) > 0) {
  }
  struct timeval normal_tv = {.tv_sec = 5, .tv_usec = 0};
  setsockopt(ctx->fd, SOL_SOCKET, SO_RCVTIMEO, &normal_tv, sizeof(normal_tv));
}

int ps4_rtmp_connect_with_trust(ps4_rtmp_t *ctx,
                                const char *rtmp_url,
                                int width,
                                int height,
                                int fps,
                                int audio_rate,
                                int audio_channels,
                                int video_bitrate_kbps,
                                const void *trust_anchors,
                                size_t trust_anchor_count) {
  memset(ctx, 0, sizeof(*ctx));
  ctx->fd = -1;
  ctx->width = width;
  ctx->height = height;
  ctx->fps = fps;
  ctx->audio_rate = audio_rate;
  ctx->audio_channels = audio_channels;
  ps4_h264_state_init(&ctx->h264);

  ps4_rtmp_url_t parsed;
  if (ps4_rtmp_parse_url(rtmp_url, &parsed) != 0) {
    return -1;
  }

  ctx->scratch_cap = 2 * 1024 * 1024;
  ctx->scratch = (uint8_t *)malloc(ctx->scratch_cap);
  if (!ctx->scratch) {
    return -1;
  }

  ctx->fd = tcp_connect_host(parsed.host, parsed.port);
  if (ctx->fd < 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }
  if (parsed.use_tls) {
    ctx->tls = ps4_tls_connect(ctx->fd, parsed.host, trust_anchors, trust_anchor_count);
    if (!ctx->tls) {
      ps4_rtmp_close(ctx);
      return -1;
    }
  }
  if (rtmp_handshake(ctx) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }

  uint8_t chunk_sz[4] = {
      (PS4_RTMP_CHUNK_SIZE >> 24) & 0xff,
      (PS4_RTMP_CHUNK_SIZE >> 16) & 0xff,
      (PS4_RTMP_CHUNK_SIZE >> 8) & 0xff,
      PS4_RTMP_CHUNK_SIZE & 0xff,
  };
  if (rtmp_send_chunked(ctx, 2, 1, 0, 0, chunk_sz, 4) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }

  uint8_t cmd[1536];
  ps4_amf0_buf_t a;
  char tc_url[512];
  snprintf(tc_url,
           sizeof(tc_url),
           "%s://%s:%u/%s",
           parsed.use_tls ? "rtmps" : "rtmp",
           parsed.host,
           (unsigned)parsed.port,
           parsed.app);

  ps4_amf0_init(&a, cmd, sizeof(cmd));
  ps4_amf0_put_string(&a, "connect");
  ps4_amf0_put_number(&a, 1.0);
  ps4_amf0_put_object_start(&a);
  ps4_amf0_put_prop_key(&a, "app");
  ps4_amf0_put_string(&a, parsed.app);
  ps4_amf0_put_prop_key(&a, "type");
  ps4_amf0_put_string(&a, "nonprivate");
  ps4_amf0_put_prop_key(&a, "flashVer");
  ps4_amf0_put_string(&a, "FMLE/3.0 (compatible; OrbisCast)");
  ps4_amf0_put_prop_key(&a, "tcUrl");
  ps4_amf0_put_string(&a, tc_url);
  ps4_amf0_put_object_end(&a);
  if (a.overflow || rtmp_send_chunked(ctx, 3, 20, 0, 0, a.buf, a.len) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }
  drain_server_responses(ctx);

  ps4_amf0_init(&a, cmd, sizeof(cmd));
  ps4_amf0_put_string(&a, "releaseStream");
  ps4_amf0_put_number(&a, 2.0);
  ps4_amf0_put_null(&a);
  ps4_amf0_put_string(&a, parsed.stream_key);
  if (a.overflow || rtmp_send_chunked(ctx, 3, 20, 0, 0, a.buf, a.len) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }

  ps4_amf0_init(&a, cmd, sizeof(cmd));
  ps4_amf0_put_string(&a, "FCPublish");
  ps4_amf0_put_number(&a, 3.0);
  ps4_amf0_put_null(&a);
  ps4_amf0_put_string(&a, parsed.stream_key);
  if (a.overflow || rtmp_send_chunked(ctx, 3, 20, 0, 0, a.buf, a.len) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }

  ps4_amf0_init(&a, cmd, sizeof(cmd));
  ps4_amf0_put_string(&a, "createStream");
  ps4_amf0_put_number(&a, 4.0);
  ps4_amf0_put_null(&a);
  if (a.overflow || rtmp_send_chunked(ctx, 3, 20, 0, 0, a.buf, a.len) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }
  drain_server_responses(ctx);

  ps4_amf0_init(&a, cmd, sizeof(cmd));
  ps4_amf0_put_string(&a, "publish");
  ps4_amf0_put_number(&a, 5.0);
  ps4_amf0_put_null(&a);
  ps4_amf0_put_string(&a, parsed.stream_key);
  ps4_amf0_put_string(&a, "live");
  if (a.overflow || rtmp_send_chunked(ctx, 8, 20, 1, 0, a.buf, a.len) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }
  drain_server_responses(ctx);

  ps4_amf0_init(&a, cmd, sizeof(cmd));
  ps4_amf0_put_string(&a, "@setDataFrame");
  ps4_amf0_put_string(&a, "onMetaData");
  uint32_t meta_count = 4;
  if (video_bitrate_kbps > 0) {
    meta_count++;
  }
  if (audio_rate > 0) {
    meta_count += 4;
  }
  ps4_amf0_put_ecma_array_start(&a, meta_count);
  ps4_amf0_put_prop_key(&a, "width");
  ps4_amf0_put_number(&a, (double)width);
  ps4_amf0_put_prop_key(&a, "height");
  ps4_amf0_put_number(&a, (double)height);
  ps4_amf0_put_prop_key(&a, "framerate");
  ps4_amf0_put_number(&a, (double)fps);
  ps4_amf0_put_prop_key(&a, "videocodecid");
  ps4_amf0_put_number(&a, 7.0);
  if (video_bitrate_kbps > 0) {
    ps4_amf0_put_prop_key(&a, "videodatarate");
    ps4_amf0_put_number(&a, (double)video_bitrate_kbps);
  }
  if (audio_rate > 0) {
    ps4_amf0_put_prop_key(&a, "audiocodecid");
    ps4_amf0_put_number(&a, 10.0);
    ps4_amf0_put_prop_key(&a, "audiosamplerate");
    ps4_amf0_put_number(&a, (double)audio_rate);
    ps4_amf0_put_prop_key(&a, "audiodatarate");
    ps4_amf0_put_number(&a, 128.0);
    ps4_amf0_put_prop_key(&a, "stereo");
    ps4_amf0_put_bool(&a, audio_channels >= 2);
  }
  ps4_amf0_put_object_end(&a);
  if (a.overflow || rtmp_send_chunked(ctx, 4, 18, 1, 0, a.buf, a.len) != 0) {
    ps4_rtmp_close(ctx);
    return -1;
  }

  ctx->connected = 1;
  return 0;
}

int ps4_rtmp_connect(ps4_rtmp_t *ctx,
                     const char *rtmp_url,
                     int width,
                     int height,
                     int fps,
                     int audio_rate,
                     int audio_channels,
                     int video_bitrate_kbps) {
  return ps4_rtmp_connect_with_trust(ctx,
                                     rtmp_url,
                                     width,
                                     height,
                                     fps,
                                     audio_rate,
                                     audio_channels,
                                     video_bitrate_kbps,
                                     NULL,
                                     0);
}

int ps4_rtmp_send_h264_annexb(ps4_rtmp_t *ctx,
                              const uint8_t *data,
                              size_t len,
                              uint32_t ts_ms) {
  if (!ctx || !ctx->connected) {
    return -1;
  }
  int is_key = 0;
  size_t flv_len = ps4_flv_build_avc_nalu(&ctx->h264, data, len, ctx->scratch, ctx->scratch_cap, &is_key);
  if (ctx->h264.config_dirty && ctx->h264.sps_len >= 4 && ctx->h264.pps_len > 0) {
    uint8_t seq[600];
    size_t seq_len = ps4_flv_build_avc_seq_header(&ctx->h264, seq, sizeof(seq));
    if (seq_len > 0) {
      if (rtmp_send_chunked(ctx, 6, 9, 1, ts_ms, seq, seq_len) != 0) {
        return -1;
      }
      ctx->h264.config_dirty = 0;
    }
  }
  if (flv_len == 0) {
    return 0;
  }
  return rtmp_send_chunked(ctx, 6, 9, 1, ts_ms, ctx->scratch, flv_len);
}

int ps4_rtmp_send_aac(ps4_rtmp_t *ctx,
                      const uint8_t *aac_raw,
                      size_t len,
                      uint32_t ts_ms) {
  if (!ctx || !ctx->connected || ctx->audio_rate <= 0) {
    return -1;
  }
  if (!ctx->audio_header_sent) {
    uint8_t seq[4];
    size_t seq_len = ps4_flv_build_aac_seq_header(ctx->audio_rate, ctx->audio_channels, seq, sizeof(seq));
    if (seq_len == 0 || rtmp_send_chunked(ctx, 5, 8, 1, ts_ms, seq, seq_len) != 0) {
      return -1;
    }
    ctx->audio_header_sent = 1;
  }
  size_t flv_len = ps4_flv_build_aac_frame(aac_raw, len, ctx->scratch, ctx->scratch_cap);
  if (flv_len == 0) {
    return -1;
  }
  return rtmp_send_chunked(ctx, 5, 8, 1, ts_ms, ctx->scratch, flv_len);
}

void ps4_rtmp_close(ps4_rtmp_t *ctx) {
  if (!ctx) {
    return;
  }
  if (ctx->tls) {
    ps4_tls_close((ps4_tls_t *)ctx->tls);
    ctx->tls = NULL;
  }
  if (ctx->fd >= 0) {
    close(ctx->fd);
    ctx->fd = -1;
  }
  free(ctx->scratch);
  ctx->scratch = NULL;
  ctx->scratch_cap = 0;
  ctx->connected = 0;
}
