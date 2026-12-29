#define _POSIX_C_SOURCE 200809L

#include "../src/audio/aac_udp.h"
#include "../src/rtmp/amf0.h"
#include "../src/rtmp/h264_flv.h"
#include "../src/rtmp/rtmp_bridge.h"
#include "../src/rtmp/rtmp_client.h"

#ifndef ORBISCAST_DIR
#define ORBISCAST_DIR "/data/orbiscast"
#endif

#include <arpa/inet.h>
#include <assert.h>
#include <bearssl.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void test_url_parse(void) {
  ps4_rtmp_url_t u;
  assert(ps4_rtmp_parse_url("rtmp://live.twitch.tv/app/live_test_key", &u) == 0);
  assert(u.use_tls == 0);
  assert(strcmp(u.host, "live.twitch.tv") == 0);
  assert(u.port == 1935);
  assert(strcmp(u.app, "app") == 0);
  assert(strcmp(u.stream_key, "live_test_key") == 0);

  assert(ps4_rtmp_parse_url("rtmp://127.0.0.1:19350/live/demo", &u) == 0);
  assert(u.use_tls == 0);
  assert(strcmp(u.host, "127.0.0.1") == 0);
  assert(u.port == 19350);
  assert(strcmp(u.app, "live") == 0);
  assert(strcmp(u.stream_key, "demo") == 0);

  assert(ps4_rtmp_parse_url("rtmps://live-api-s.facebook.com:443/rtmp/FB-12345-0-test_key", &u) == 0);
  assert(u.use_tls == 1);
  assert(strcmp(u.host, "live-api-s.facebook.com") == 0);
  assert(u.port == 443);
  assert(strcmp(u.app, "rtmp") == 0);
  assert(strcmp(u.stream_key, "FB-12345-0-test_key") == 0);

  assert(ps4_rtmp_parse_url("rtmps://live-api-s.facebook.com/rtmp/12345?s_bl=1&s_ps=1&a=test", &u) == 0);
  assert(u.use_tls == 1);
  assert(strcmp(u.host, "live-api-s.facebook.com") == 0);
  assert(u.port == 443);
  assert(strcmp(u.app, "rtmp") == 0);
  assert(strcmp(u.stream_key, "12345?s_bl=1&s_ps=1&a=test") == 0);

  assert(ps4_rtmp_parse_url("rtmp://live.restream.io/live/re_12345_test", &u) == 0);
  assert(u.use_tls == 0);
  assert(strcmp(u.host, "live.restream.io") == 0);
  assert(u.port == 1935);
  assert(strcmp(u.app, "live") == 0);
  assert(strcmp(u.stream_key, "re_12345_test") == 0);

  char long_key[321];
  memset(long_key, 'a', 320);
  long_key[320] = '\0';
  char long_url[512];
  snprintf(long_url, sizeof(long_url), "rtmps://live-api-s.facebook.com:443/rtmp/%s", long_key);
  assert(ps4_rtmp_parse_url(long_url, &u) == 0);
  assert(u.use_tls == 1);
  assert(strcmp(u.stream_key, long_key) == 0);

  assert(ps4_rtmp_parse_url("http://example.com/a/b", &u) != 0);
  assert(ps4_rtmp_parse_url("rtmp://host/onlyapp", &u) != 0);
  assert(ps4_rtmp_parse_url("rtmps://live-api-s.facebook.com:443/rtmp/", &u) != 0);
  assert(ps4_rtmp_parse_url("rtmps://live-api-s.facebook.com:99999/rtmp/key", &u) != 0);

  const char *invalid_ports[] = {
      "", "0", "65536", "1935junk", "1935:80", "+1935", " 1935", "-1",
      "9999999999999999999999999999999999999999",
  };
  for (size_t i = 0; i < sizeof(invalid_ports) / sizeof(invalid_ports[0]); i++) {
    char url[128];
    snprintf(url, sizeof(url), "rtmp://host:%s/app/test_key", invalid_ports[i]);
    assert(ps4_rtmp_parse_url(url, &u) != 0);
  }

  assert(ps4_rtmp_parse_url("rtmp://host:1/app/test_key", &u) == 0);
  assert(u.port == 1);
  assert(ps4_rtmp_parse_url("rtmp://host:65535/app/test_key", &u) == 0);
  assert(u.port == 65535);
  assert(ps4_rtmp_parse_url("rtmp://host:01935/app/test_key", &u) == 0);
  assert(u.port == 1935);
}

static void test_amf0_and_flv(void) {
  uint8_t buf[128];
  ps4_amf0_buf_t a;
  ps4_amf0_init(&a, buf, sizeof(buf));
  ps4_amf0_put_string(&a, "connect");
  ps4_amf0_put_number(&a, 1.0);
  ps4_amf0_put_bool(&a, 1);
  ps4_amf0_put_null(&a);
  assert(!a.overflow);
  assert(buf[0] == 0x02 && buf[1] == 0x00 && buf[2] == 0x07);
  assert(memcmp(buf + 3, "connect", 7) == 0);
  assert(buf[10] == 0x00);

  ps4_h264_state_t st;
  ps4_h264_state_init(&st);
  uint8_t annexb[] = {
      0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x20, 0xac,
      0x00, 0x00, 0x01, 0x68, 0xee, 0x3c, 0x80,
      0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21,
  };
  uint8_t flv[128];
  int is_key = 0;
  size_t n = ps4_flv_build_avc_nalu(&st, annexb, sizeof(annexb), flv, sizeof(flv), &is_key);
  assert(is_key == 1);
  assert(st.config_dirty == 1);
  assert(st.sps_len == 5 && st.pps_len == 4);
  assert(n == 5 + 4 + 4);
  assert(flv[0] == 0x17 && flv[1] == 0x01);

  uint8_t seq[128];
  size_t sn = ps4_flv_build_avc_seq_header(&st, seq, sizeof(seq));
  assert(sn > 16);
  assert(seq[0] == 0x17 && seq[1] == 0x00 && seq[5] == 0x01 && seq[6] == 0x64);

  uint8_t aac_seq[8];
  assert(ps4_flv_build_aac_seq_header(48000, 2, aac_seq, sizeof(aac_seq)) == 4);
  assert(aac_seq[0] == 0xaf && aac_seq[1] == 0x00 && aac_seq[2] == 0x11 && aac_seq[3] == 0x90);
}

typedef struct {
  int listen_fd;
  size_t total_received;
  int handshake_ok;
  uint8_t prefix[4096];
  size_t prefix_len;
} mock_rtmp_t;

static void *mock_rtmp_server(void *arg) {
  mock_rtmp_t *m = (mock_rtmp_t *)arg;
  int c = accept(m->listen_fd, NULL, NULL);
  if (c < 0) {
    return NULL;
  }
  uint8_t c0c1[1537];
  size_t off = 0;
  while (off < sizeof(c0c1)) {
    ssize_t r = recv(c, c0c1 + off, sizeof(c0c1) - off, 0);
    if (r <= 0) {
      close(c);
      return NULL;
    }
    off += (size_t)r;
  }
  if (c0c1[0] == 0x03) {
    uint8_t s0s1s2[1 + 1536 + 1536];
    memset(s0s1s2, 0x42, sizeof(s0s1s2));
    s0s1s2[0] = 0x03;
    memcpy(s0s1s2 + 1537, c0c1 + 1, 1536);
    ssize_t sent = send(c, s0s1s2, sizeof(s0s1s2), 0);
    (void)sent;
    uint8_t c2[1536];
    off = 0;
    while (off < sizeof(c2)) {
      ssize_t r = recv(c, c2 + off, sizeof(c2) - off, 0);
      if (r <= 0) {
        close(c);
        return NULL;
      }
      off += (size_t)r;
    }
    m->handshake_ok = 1;
    uint8_t sink[4096];
    for (;;) {
      ssize_t r = recv(c, sink, sizeof(sink), 0);
      if (r <= 0) {
        break;
      }
      if (m->prefix_len < sizeof(m->prefix)) {
        size_t take = (size_t)r;
        if (take > sizeof(m->prefix) - m->prefix_len) {
          take = sizeof(m->prefix) - m->prefix_len;
        }
        memcpy(m->prefix + m->prefix_len, sink, take);
        m->prefix_len += take;
      }
      m->total_received += (size_t)r;
    }
  }
  close(c);
  return NULL;
}

static int prefix_has(const mock_rtmp_t *m, const char *needle) {
  size_t nlen = strlen(needle);
  for (size_t i = 0; i + nlen <= m->prefix_len; i++) {
    if (memcmp(m->prefix + i, needle, nlen) == 0) {
      return 1;
    }
  }
  return 0;
}

static void test_rtmp_loopback(void) {
  int sfd = socket(AF_INET, SOCK_STREAM, 0);
  assert(sfd >= 0);
  int one = 1;
  setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
  addr.sin_port = 0;
  assert(bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  assert(listen(sfd, 1) == 0);
  socklen_t alen = sizeof(addr);
  assert(getsockname(sfd, (struct sockaddr *)&addr, &alen) == 0);
  uint16_t port = ntohs(addr.sin_port);

  mock_rtmp_t mock = {.listen_fd = sfd, .total_received = 0, .handshake_ok = 0};
  pthread_t th;
  assert(pthread_create(&th, NULL, mock_rtmp_server, &mock) == 0);

  char url[128];
  snprintf(url, sizeof(url), "rtmp://127.0.0.1:%u/app/test_key", (unsigned)port);

  ps4_rtmp_t ctx;
  assert(ps4_rtmp_connect(&ctx, url, 1280, 720, 60, 48000, 2, 4500) == 0);

  uint8_t big_frame[6000];
  uint8_t hdr[] = {
      0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x20, 0xac,
      0x00, 0x00, 0x00, 0x01, 0x68, 0xee, 0x3c, 0x80,
      0x00, 0x00, 0x00, 0x01, 0x65,
  };
  memcpy(big_frame, hdr, sizeof(hdr));
  memset(big_frame + sizeof(hdr), 0xaa, sizeof(big_frame) - sizeof(hdr));
  assert(ps4_rtmp_send_h264_annexb(&ctx, big_frame, sizeof(big_frame), 0) == 0);

  uint8_t aac[64];
  memset(aac, 0x55, sizeof(aac));
  assert(ps4_rtmp_send_aac(&ctx, aac, sizeof(aac), 21) == 0);

  ps4_rtmp_close(&ctx);
  pthread_join(th, NULL);
  close(sfd);

  assert(mock.handshake_ok == 1);
  assert(mock.total_received > 6200);
  assert(prefix_has(&mock, "onMetaData"));
  assert(prefix_has(&mock, "videodatarate"));
  assert(prefix_has(&mock, "audiodatarate"));
}

static const unsigned char TEST_TLS_CERT_DER[] = {
    0x30, 0x82, 0x01, 0x6c, 0x30, 0x82, 0x01, 0x11, 0xa0, 0x03, 0x02, 0x01,
    0x02, 0x02, 0x14, 0x03, 0x4c, 0xb9, 0x4c, 0x8c, 0x62, 0x5b, 0xdf, 0xe9,
    0x7c, 0x5b, 0xa6, 0x7e, 0x12, 0x43, 0x66, 0x46, 0x58, 0x1b, 0x53, 0x30,
    0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02, 0x30,
    0x14, 0x31, 0x12, 0x30, 0x10, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c, 0x09,
    0x6c, 0x6f, 0x63, 0x61, 0x6c, 0x68, 0x6f, 0x73, 0x74, 0x30, 0x20, 0x17,
    0x0d, 0x32, 0x30, 0x30, 0x31, 0x30, 0x31, 0x30, 0x30, 0x30, 0x30, 0x30,
    0x30, 0x5a, 0x18, 0x0f, 0x32, 0x30, 0x39, 0x39, 0x31, 0x32, 0x33, 0x31,
    0x32, 0x33, 0x35, 0x39, 0x35, 0x39, 0x5a, 0x30, 0x14, 0x31, 0x12, 0x30,
    0x10, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c, 0x09, 0x6c, 0x6f, 0x63, 0x61,
    0x6c, 0x68, 0x6f, 0x73, 0x74, 0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a,
    0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce,
    0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04, 0x6d, 0x12, 0x10, 0xde,
    0x02, 0xdd, 0x4d, 0x6f, 0xf6, 0xdb, 0xa2, 0x39, 0x26, 0x21, 0x6e, 0x95,
    0x96, 0xa2, 0x6c, 0x32, 0xad, 0xe4, 0xc7, 0x30, 0xfd, 0xfd, 0x7a, 0xc8,
    0xba, 0x7e, 0xdc, 0x82, 0x76, 0x4c, 0x34, 0xc9, 0xfc, 0x8e, 0xa9, 0x17,
    0x6b, 0x35, 0x07, 0xfe, 0x1e, 0xff, 0xf5, 0x62, 0x51, 0xb3, 0x60, 0x60,
    0xbf, 0x94, 0xe6, 0x41, 0x6b, 0xdd, 0x83, 0x7e, 0xee, 0x20, 0xa1, 0xe8,
    0xa3, 0x3f, 0x30, 0x3d, 0x30, 0x0f, 0x06, 0x03, 0x55, 0x1d, 0x13, 0x01,
    0x01, 0xff, 0x04, 0x05, 0x30, 0x03, 0x01, 0x01, 0xff, 0x30, 0x0e, 0x06,
    0x03, 0x55, 0x1d, 0x0f, 0x01, 0x01, 0xff, 0x04, 0x04, 0x03, 0x02, 0x02,
    0x84, 0x30, 0x1a, 0x06, 0x03, 0x55, 0x1d, 0x11, 0x04, 0x13, 0x30, 0x11,
    0x82, 0x09, 0x6c, 0x6f, 0x63, 0x61, 0x6c, 0x68, 0x6f, 0x73, 0x74, 0x87,
    0x04, 0x7f, 0x00, 0x00, 0x01, 0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48,
    0xce, 0x3d, 0x04, 0x03, 0x02, 0x03, 0x49, 0x00, 0x30, 0x46, 0x02, 0x21,
    0x00, 0xfc, 0xdc, 0x56, 0x5d, 0xf0, 0x07, 0x55, 0xad, 0xda, 0xca, 0xd8,
    0x6e, 0x4f, 0xcf, 0x64, 0xf8, 0x60, 0x53, 0xf8, 0xd5, 0x12, 0xa3, 0x89,
    0xd9, 0x7d, 0x37, 0xc5, 0x3f, 0xa0, 0xfd, 0x8f, 0x20, 0x02, 0x21, 0x00,
    0xa7, 0xfc, 0xd6, 0xee, 0x7a, 0x62, 0xf3, 0x73, 0x1b, 0xc2, 0xdc, 0x40,
    0x86, 0x20, 0x42, 0x1e, 0x74, 0x85, 0x89, 0x27, 0x2e, 0xd1, 0x9d, 0x3c,
    0xb9, 0x4f, 0x48, 0x83, 0x67, 0xfc, 0x68, 0xfe,
};
static const unsigned char TEST_TLS_EC_PRIV[] = {
    0x42, 0xfc, 0x95, 0x70, 0xb8, 0x0b, 0x4d, 0x7e, 0xb0, 0x0a, 0xe1, 0x69,
    0xfb, 0x15, 0x86, 0xd2, 0x32, 0x6a, 0xaf, 0x30, 0x04, 0x34, 0xf8, 0x3f,
    0x0d, 0xfe, 0x6f, 0xd1, 0xea, 0xf6, 0x0e, 0xec,
};
static const unsigned char TEST_TLS_EC_PUB[] = {
    0x04, 0x6d, 0x12, 0x10, 0xde, 0x02, 0xdd, 0x4d, 0x6f, 0xf6, 0xdb, 0xa2,
    0x39, 0x26, 0x21, 0x6e, 0x95, 0x96, 0xa2, 0x6c, 0x32, 0xad, 0xe4, 0xc7,
    0x30, 0xfd, 0xfd, 0x7a, 0xc8, 0xba, 0x7e, 0xdc, 0x82, 0x76, 0x4c, 0x34,
    0xc9, 0xfc, 0x8e, 0xa9, 0x17, 0x6b, 0x35, 0x07, 0xfe, 0x1e, 0xff, 0xf5,
    0x62, 0x51, 0xb3, 0x60, 0x60, 0xbf, 0x94, 0xe6, 0x41, 0x6b, 0xdd, 0x83,
    0x7e, 0xee, 0x20, 0xa1, 0xe8,
};
static const unsigned char TEST_TLS_DN[] = {
    0x30, 0x14, 0x31, 0x12, 0x30, 0x10, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c,
    0x09, 0x6c, 0x6f, 0x63, 0x61, 0x6c, 0x68, 0x6f, 0x73, 0x74,
};

static int test_tls_sock_read(void *ctx, unsigned char *buf, size_t len) {
  int fd = *(int *)ctx;
  for (;;) {
    ssize_t n = recv(fd, buf, len, 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      return -1;
    }
    return (int)n;
  }
}

static int test_tls_sock_write(void *ctx, const unsigned char *buf, size_t len) {
  int fd = *(int *)ctx;
  for (;;) {
    ssize_t n = send(fd, buf, len, 0);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      return -1;
    }
    return (int)n;
  }
}

typedef struct {
  int listen_fd;
  size_t total_received;
  int handshake_ok;
  int saw_rtmps_tcurl;
  int expected_conns;
} mock_rtmps_t;

static void *mock_rtmps_server(void *arg) {
  mock_rtmps_t *m = (mock_rtmps_t *)arg;
  br_x509_certificate chain = {(unsigned char *)TEST_TLS_CERT_DER, sizeof(TEST_TLS_CERT_DER)};
  br_ec_private_key sk = {BR_EC_secp256r1, (unsigned char *)TEST_TLS_EC_PRIV, sizeof(TEST_TLS_EC_PRIV)};
  unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];

  for (int conn_idx = 0; conn_idx < m->expected_conns; conn_idx++) {
    int c = accept(m->listen_fd, NULL, NULL);
    if (c < 0) {
      break;
    }
    br_ssl_server_context sc;
    br_sslio_context ioc;
    br_ssl_server_init_full_ec(&sc, &chain, 1, BR_KEYTYPE_EC, &sk);
    br_ssl_engine_set_buffer(&sc.eng, iobuf, sizeof(iobuf), 1);
    br_ssl_server_reset(&sc);
    br_sslio_init(&ioc, &sc.eng, test_tls_sock_read, &c, test_tls_sock_write, &c);

    uint8_t c0c1[1537];
    if (br_sslio_read_all(&ioc, c0c1, sizeof(c0c1)) == 0 && c0c1[0] == 0x03) {
      uint8_t s0s1s2[1 + 1536 + 1536];
      memset(s0s1s2, 0x42, sizeof(s0s1s2));
      s0s1s2[0] = 0x03;
      memcpy(s0s1s2 + 1537, c0c1 + 1, 1536);
      if (br_sslio_write_all(&ioc, s0s1s2, sizeof(s0s1s2)) == 0 &&
          br_sslio_flush(&ioc) == 0) {
        uint8_t c2[1536];
        if (br_sslio_read_all(&ioc, c2, sizeof(c2)) == 0) {
          m->handshake_ok = 1;
          uint8_t sink[4096];
          uint8_t prefix[2048];
          size_t prefix_len = 0;
          for (;;) {
            int r = br_sslio_read(&ioc, sink, sizeof(sink));
            if (r <= 0) {
              break;
            }
            if (prefix_len < sizeof(prefix)) {
              size_t take = (size_t)r;
              if (take > sizeof(prefix) - prefix_len) {
                take = sizeof(prefix) - prefix_len;
              }
              memcpy(prefix + prefix_len, sink, take);
              prefix_len += take;
            }
            m->total_received += (size_t)r;
          }
          for (size_t i = 0; i + 8 <= prefix_len; i++) {
            if (memcmp(prefix + i, "rtmps://", 8) == 0) {
              m->saw_rtmps_tcurl = 1;
              break;
            }
          }
        }
      }
    }
    close(c);
  }
  return NULL;
}

static void test_rtmps_loopback(void) {
  int sfd = socket(AF_INET, SOCK_STREAM, 0);
  assert(sfd >= 0);
  int one = 1;
  setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
  addr.sin_port = 0;
  assert(bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  assert(listen(sfd, 2) == 0);
  socklen_t alen = sizeof(addr);
  assert(getsockname(sfd, (struct sockaddr *)&addr, &alen) == 0);
  uint16_t port = ntohs(addr.sin_port);

  mock_rtmps_t mock = {
      .listen_fd = sfd,
      .total_received = 0,
      .handshake_ok = 0,
      .saw_rtmps_tcurl = 0,
      .expected_conns = 2,
  };
  pthread_t th;
  assert(pthread_create(&th, NULL, mock_rtmps_server, &mock) == 0);

  char url[128];
  snprintf(url, sizeof(url), "rtmps://localhost:%u/rtmp/FB-12345-test", (unsigned)port);

  /* Untrusted self-signed cert must be rejected when using default root CAs. */
  ps4_rtmp_t bad_ctx;
  assert(ps4_rtmp_connect(&bad_ctx, url, 1280, 720, 60, 48000, 2, 0) != 0);

  br_x509_trust_anchor ta;
  memset(&ta, 0, sizeof(ta));
  ta.dn.data = (unsigned char *)TEST_TLS_DN;
  ta.dn.len = sizeof(TEST_TLS_DN);
  ta.flags = BR_X509_TA_CA;
  ta.pkey.key_type = BR_KEYTYPE_EC;
  ta.pkey.key.ec.curve = BR_EC_secp256r1;
  ta.pkey.key.ec.q = (unsigned char *)TEST_TLS_EC_PUB;
  ta.pkey.key.ec.qlen = sizeof(TEST_TLS_EC_PUB);

  ps4_rtmp_t ctx;
  assert(ps4_rtmp_connect_with_trust(&ctx, url, 1280, 720, 60, 48000, 2, 0, &ta, 1) == 0);

  uint8_t big_frame[6000];
  uint8_t hdr[] = {
      0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x20, 0xac,
      0x00, 0x00, 0x00, 0x01, 0x68, 0xee, 0x3c, 0x80,
      0x00, 0x00, 0x00, 0x01, 0x65,
  };
  memcpy(big_frame, hdr, sizeof(hdr));
  memset(big_frame + sizeof(hdr), 0xaa, sizeof(big_frame) - sizeof(hdr));
  assert(ps4_rtmp_send_h264_annexb(&ctx, big_frame, sizeof(big_frame), 0) == 0);

  uint8_t aac[64];
  memset(aac, 0x55, sizeof(aac));
  assert(ps4_rtmp_send_aac(&ctx, aac, sizeof(aac), 21) == 0);

  ps4_rtmp_close(&ctx);
  pthread_join(th, NULL);
  close(sfd);

  assert(mock.handshake_ok == 1);
  assert(mock.saw_rtmps_tcurl == 1);
  assert(mock.total_received > 6200);
}

static void saved_address(char *out, size_t cap) {
  FILE *f = fopen(ORBISCAST_DIR "/rtmp.cfg", "r");
  assert(f && fgets(out, (int)cap, f));
  fclose(f);
  out[strcspn(out, "\n")] = '\0';
}

static void test_rtmp_bridge_accounts(void) {
  const char *tw = "rtmp://ingest.example.com/app/twitch-key", *yt = "rtmp://a.example.com/live2/youtube-key";
  char url[256];
  (void)ps4_rtmp_bridge_forget_account("Twitch");
  (void)ps4_rtmp_bridge_forget_account("YouTube");
  assert(ps4_rtmp_bridge_select_account("Twitch") != 0);

  /* An address saved before accounts had their own file survives signing in to the other service. */
  assert(ps4_rtmp_bridge_set_config(tw) == 0);
  ps4_rtmp_bridge_keep_account("Twitch");
  assert(ps4_rtmp_bridge_save_account("YouTube", yt) == 0);
  saved_address(url, sizeof(url));
  assert(strcmp(url, yt) == 0);
  assert(ps4_rtmp_bridge_select_account("Twitch") == 0);
  saved_address(url, sizeof(url));
  assert(strcmp(url, tw) == 0);

  /* Keeping never overwrites the account's own address. */
  assert(ps4_rtmp_bridge_set_config("rtmp://other.example.com/live/pasted") == 0);
  ps4_rtmp_bridge_keep_account("Twitch");
  assert(ps4_rtmp_bridge_select_account("Twitch") == 0);
  saved_address(url, sizeof(url));
  assert(strcmp(url, tw) == 0);

  assert(ps4_rtmp_bridge_forget_account("YouTube") == 0);
  assert(ps4_rtmp_bridge_select_account("YouTube") != 0);
  assert(ps4_rtmp_bridge_select_account("Twitch") == 0);
  assert(ps4_rtmp_bridge_save_account("../Twitch", tw) != 0);
  assert(ps4_rtmp_bridge_save_account("Twitch", "not a url") != 0);

  char status[768];
  ps4_rtmp_bridge_status_json(status, sizeof(status));
  assert(!strstr(status, "store_error"));

  /* A blocked temporary file falls back to writing the address directly. */
  assert(mkdir(ORBISCAST_DIR "/rtmp.cfg.tmp", 0700) == 0);
  assert(ps4_rtmp_bridge_save_account("YouTube", yt) == 0);
  assert(rmdir(ORBISCAST_DIR "/rtmp.cfg.tmp") == 0);
  saved_address(url, sizeof(url));
  assert(strcmp(url, yt) == 0);
  ps4_rtmp_bridge_status_json(status, sizeof(status));
  assert(strstr(status, "\"store_error\":\"rtmp.cfg: open "));
  assert(strstr(status, ", direct ok 0\""));
  assert(ps4_rtmp_bridge_select_account("Twitch") == 0);
  assert(ps4_rtmp_bridge_select_account("YouTube") == 0);

  /* An account that can't be stored is still streamed to. */
  assert(ps4_rtmp_bridge_select_account("Twitch") == 0);
  assert(ps4_rtmp_bridge_forget_account("YouTube") == 0);
  assert(mkdir(ORBISCAST_DIR "/rtmp-youtube.cfg", 0700) == 0);
  assert(ps4_rtmp_bridge_save_account("YouTube", yt) == 0);
  assert(rmdir(ORBISCAST_DIR "/rtmp-youtube.cfg") == 0);
  saved_address(url, sizeof(url));
  assert(strcmp(url, yt) == 0);

  /* With no way to store the active address, it is used from memory. */
  assert(unlink(ORBISCAST_DIR "/rtmp.cfg") == 0);
  assert(mkdir(ORBISCAST_DIR "/rtmp.cfg", 0700) == 0);
  assert(ps4_rtmp_bridge_set_config(tw) == 0);
  assert(rmdir(ORBISCAST_DIR "/rtmp.cfg") == 0);
  assert(ps4_rtmp_bridge_has_config());
  assert(ps4_rtmp_bridge_keep_account("YouTube") == 0);
  assert(ps4_rtmp_bridge_select_account("YouTube") == 0);
  saved_address(url, sizeof(url));
  assert(strcmp(url, tw) == 0);
  assert(ps4_rtmp_bridge_set_config("not a url") != 0);
}

static void test_audio_levels(void) {
  const uint16_t port = 27521;
  uint16_t out[3];
  assert(orbiscast_audio_udp_start(port) == 0);
  assert(!orbiscast_audio_levels(out)); /* nothing sent yet */
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(port + 1)};
  assert(inet_pton(AF_INET, "127.0.0.1", &to.sin_addr) == 1);
  const uint16_t loud[3] = {30000, 20000, 0}, quiet[3] = {100, 200, 5000};
  assert(sendto(fd, loud, sizeof(loud), 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)sizeof(loud));
  assert(sendto(fd, quiet, sizeof(quiet), 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)sizeof(quiet));
  for (int i = 0; i < 100 && !(orbiscast_audio_levels(out) && out[2] == 5000); i++) nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
  assert(out[0] == 30000 && out[1] == 20000 && out[2] == 5000); /* the larger of the last two */
  close(fd);
  orbiscast_audio_udp_stop();
}

static void test_rtmp_bridge_mic(void) {
  char status_buf[640];
  assert(ps4_rtmp_bridge_set_mic(0) == 0);
  assert(ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf)) > 0);
  assert(strstr(status_buf, "\"mic\":0,") != NULL);
  assert(ps4_rtmp_bridge_set_mic(1600) == 0);
  assert(ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf)) > 0);
  assert(strstr(status_buf, "\"mic\":1600,") != NULL);
  assert(ps4_rtmp_bridge_set_mic(1601) != 0 && ps4_rtmp_bridge_set_mic(-1) != 0);
  assert(ps4_rtmp_bridge_set_mic(0) == 0);
}

static void test_rtmp_bridge_standby_and_av(void) {
  char status_buf[640];
  ps4_rtmp_bridge_set_standby(1);
  assert(ps4_rtmp_bridge_is_standby() == 1);
  assert(ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf)) > 0);
  assert(strstr(status_buf, "\"standby\":true") != NULL);

  ps4_rtmp_bridge_set_standby(0);
  assert(ps4_rtmp_bridge_is_standby() == 0);
  assert(ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf)) > 0);
  assert(strstr(status_buf, "\"standby\":false") != NULL);

  int sfd = socket(AF_INET, SOCK_STREAM, 0);
  assert(sfd >= 0);
  int one = 1;
  setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
  addr.sin_port = 0;
  assert(bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  assert(listen(sfd, 1) == 0);
  socklen_t alen = sizeof(addr);
  assert(getsockname(sfd, (struct sockaddr *)&addr, &alen) == 0);
  uint16_t port = ntohs(addr.sin_port);

  mock_rtmp_t mock = {.listen_fd = sfd, .total_received = 0, .handshake_ok = 0};
  pthread_t th;
  assert(pthread_create(&th, NULL, mock_rtmp_server, &mock) == 0);

  char url[128];
  snprintf(url, sizeof(url), "rtmp://127.0.0.1:%u/app/bridge_key", (unsigned)port);
  uint8_t sps[] = {0x67, 0x64, 0x00, 0x20, 0xac};
  uint8_t pps[] = {0x68, 0xee, 0x3c, 0x80};
  ps4_rtmp_bridge_set_sps_pps(sps, sizeof(sps), pps, sizeof(pps));
  assert(ps4_rtmp_bridge_start(url, 1280, 720, 60, 48000, 2) == 0);

  for (int i = 0; i < 40; i++) {
    ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
    if (strstr(status_buf, "\"connected\":true") != NULL) {
      break;
    }
    nanosleep(&(struct timespec){.tv_nsec = 25000000}, NULL);
  }
  assert(strstr(status_buf, "\"connected\":true") != NULL);
  assert(strstr(status_buf, "\"version\":\"") != NULL);
  assert(strstr(status_buf, "\"live_host\":\"127.0.0.1\"") != NULL);
  assert(strstr(status_buf, "\"live_service\":\"Custom RTMP\"") != NULL);

  /* Saving a Facebook RTMPS destination must succeed without altering the active broadcast label. */
  assert(ps4_rtmp_bridge_set_config("rtmps://live-api-s.facebook.com:443/rtmp/FB-12345-0-test") == 0);
  ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
  assert(strstr(status_buf, "\"live_host\":\"127.0.0.1\"") != NULL);
  assert(strstr(status_buf, "\"live_service\":\"Custom RTMP\"") != NULL);

  uint8_t idr[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21};
  uint8_t aac[32];
  memset(aac, 0x55, sizeof(aac));
  ps4_rtmp_bridge_feed_video(idr, sizeof(idr), 90000, 1);
  ps4_rtmp_bridge_feed_aac(aac, sizeof(aac));

  float ps5_pcm[2048];
  for (size_t i = 0; i < 2048; i++) {
    ps5_pcm[i] = (i & 1u) ? -0.5f : 0.5f;
  }
  orbiscast_audio_feed_f32le(ps5_pcm, sizeof(ps5_pcm));

  for (int i = 0; i < 40; i++) {
    ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
    if (strstr(status_buf, "\"frames_sent\":1") != NULL &&
        strstr(status_buf, "\"audio_sent\":1") != NULL) {
      break;
    }
    nanosleep(&(struct timespec){.tv_nsec = 25000000}, NULL);
  }
  assert(strstr(status_buf, "\"frames_sent\":1") != NULL);
  assert(strstr(status_buf, "\"audio_sent\":1") != NULL);

  ps4_rtmp_bridge_set_standby(1);
  assert(!ps4_rtmp_bridge_is_active());
  assert(ps4_rtmp_bridge_start(url, 1280, 720, 60, 48000, 2) != 0);
  ps4_rtmp_bridge_set_standby(0);
  ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
  assert(strstr(status_buf, "\"lan_ip\":\"") != NULL);
  assert(strstr(status_buf, "\"lan_ip\":\"127.") == NULL);
  assert(strstr(status_buf, "\"live_host\":\"\"") != NULL);
  assert(strstr(status_buf, "\"live_service\":\"\"") != NULL);
  pthread_join(th, NULL);
  close(sfd);

  /* No bitrate configured: videodatarate must be absent, audiodatarate present. */
  assert(prefix_has(&mock, "audiodatarate"));
  assert(!prefix_has(&mock, "videodatarate"));
  assert(strstr(status_buf, "\"target_kbps\":0") != NULL);
}

static void test_rtmp_bridge_ring_backpressure(void) {
  size_t video_limit = PS4_RTMP_RING_SLOTS - PS4_RTMP_RING_AUDIO_RESERVE;
  assert(!ps4_rtmp_ring_video_full(0, 0, 100));
  assert(!ps4_rtmp_ring_video_full(video_limit - 1, 0, 100));
  assert(ps4_rtmp_ring_video_full(video_limit, 0, 100));
  assert(!ps4_rtmp_ring_video_full(0, PS4_RTMP_RING_MAX_BYTES - 100, 100));
  assert(ps4_rtmp_ring_video_full(0, PS4_RTMP_RING_MAX_BYTES - 99, 100));
  assert(ps4_rtmp_ring_video_full(0, 0, PS4_RTMP_RING_MAX_BYTES + 1));

  /* Audio may use the reserved slots and only drops on a completely full ring. */
  assert(!ps4_rtmp_ring_audio_full(video_limit));
  assert(!ps4_rtmp_ring_audio_full(PS4_RTMP_RING_SLOTS - 1));
  assert(ps4_rtmp_ring_audio_full(PS4_RTMP_RING_SLOTS));

  /* Blackbox: a dead server never drains the ring, so excess video frames drop. */
  int probe = socket(AF_INET, SOCK_STREAM, 0);
  assert(probe >= 0);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
  addr.sin_port = 0;
  assert(bind(probe, (struct sockaddr *)&addr, sizeof(addr)) == 0);
  socklen_t alen = sizeof(addr);
  assert(getsockname(probe, (struct sockaddr *)&addr, &alen) == 0);
  uint16_t dead_port = ntohs(addr.sin_port);
  close(probe);

  char url[128];
  snprintf(url, sizeof(url), "rtmp://127.0.0.1:%u/app/dead_key", (unsigned)dead_port);
  ps4_rtmp_bridge_set_bitrate_kbps(4500);
  assert(ps4_rtmp_bridge_start(url, 1280, 720, 60, 48000, 2) == 0);

  char status_buf[640];
  ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
  assert(strstr(status_buf, "\"target_kbps\":4500") != NULL);

  uint8_t idr[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21};
  int feeds = 200;
  for (int i = 0; i < feeds; i++) {
    ps4_rtmp_bridge_feed_video(idr, sizeof(idr), (uint32_t)(90000 + i * 1500), 1);
  }
  ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
  char expect[64];
  snprintf(expect, sizeof(expect), "\"frames_dropped\":%d", feeds - (int)video_limit);
  assert(strstr(status_buf, expect) != NULL);
  assert(strstr(status_buf, "\"frames_sent\":0") != NULL);

  ps4_rtmp_bridge_stop();
  ps4_rtmp_bridge_set_bitrate_kbps(0);
}

static void test_media_time(void) {
  /* A source that calls 59.94 fps 60 fps stays next to the wall clock for an hour. */
  uint64_t media = 0;
  uint64_t wall = 0;
  for (int i = 0; i < 215784; i++) {
    uint64_t previous = media;
    wall += 16683;
    media = ps4_rtmp_media_time(media, 16667, wall);
    assert(media > previous);
    assert(media + 5000 > wall && wall + 5000 > media);
  }
  /* Capture reopens: two seconds without frames, then source time starts over. */
  wall += 2000000;
  media = ps4_rtmp_media_time(media, -5000000, wall);
  assert(media == wall);
  /* Two frames arriving at once keep their spacing, frames without a step still move on. */
  uint64_t first = media;
  media = ps4_rtmp_media_time(media, 16667, wall);
  assert(media - first > 16000);
  first = media;
  media = ps4_rtmp_media_time(media, 0, wall);
  assert(media == first + 1000);
}

static void test_startup_notifications(void) {
  char buf[256];

  assert(ps4_rtmp_bridge_format_ready(buf, sizeof(buf), 7520, 7520) > 0);
  assert(strcmp(buf, "OrbisCast is ready. Hold L1+R1+Touchpad in a game for the quick menu.") == 0);

  assert(ps4_rtmp_bridge_format_ready(buf, sizeof(buf), 7521, 7520) > 0);
  assert(strstr(buf, "port 7521 (7520 busy)") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_LAYOUT, 0x13520001u, 0, 0, 0) > 0);
  assert(strstr(buf, "FW 13.52") != NULL);
  assert(strstr(buf, "/data/pbs/ps4/problems.txt") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_LAYOUT, 0x09008031u, 0, 0, 0) > 0);
  assert(strstr(buf, "FW 9.00") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_LAYOUT, 0, 0, 0, 0) > 0);
  assert(strstr(buf, "kernel layout unavailable") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_OWNERSHIP, 0, 0, 0, 0) > 0);
  assert(strstr(buf, "Reboot") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_INIT, 0, -1, 0, 0) > 0);
  assert(strstr(buf, "capture init failed.") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_INIT, 0, (int)0x80a70001u, 0, 0) > 0);
  assert(strstr(buf, "0x80a70001") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_OPEN, 0, (int)0x80a70008u, 0, 0) > 0);
  assert(strstr(buf, "Remote Play is active") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_OPEN, 0, (int)0x80a7000au, 0, 0) > 0);
  assert(strstr(buf, "0x80a7000a") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_HTTP, 0, 0, 7520, 7529) > 0);
  assert(strstr(buf, "ports 7520-7529") != NULL);

  assert(ps4_rtmp_bridge_format_startup_error(buf, sizeof(buf), OC_START_ERR_GENERIC, 0, 0, 0, 0) > 0);
  assert(strstr(buf, "/data/pbs/ps4/problems.txt") != NULL);
}

int run_rtmp_tests(void) {
  test_url_parse();
  test_amf0_and_flv();
  test_media_time();
  test_rtmp_loopback();
  test_rtmps_loopback();
  test_rtmp_bridge_accounts();
  test_rtmp_bridge_mic();
  test_audio_levels();
  test_rtmp_bridge_standby_and_av();
  test_rtmp_bridge_ring_backpressure();
  test_startup_notifications();
  return 0;
}
