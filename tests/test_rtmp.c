#define _POSIX_C_SOURCE 200809L

#include "../src/audio/aac_udp.h"
#include "../src/rtmp/amf0.h"
#include "../src/rtmp/h264_flv.h"
#include "../src/rtmp/rtmp_bridge.h"
#include "../src/rtmp/rtmp_client.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static void test_url_parse(void) {
  ps4_rtmp_url_t u;
  assert(ps4_rtmp_parse_url("rtmp://live.twitch.tv/app/live_test_key", &u) == 0);
  assert(strcmp(u.host, "live.twitch.tv") == 0);
  assert(u.port == 1935);
  assert(strcmp(u.app, "app") == 0);
  assert(strcmp(u.stream_key, "live_test_key") == 0);

  assert(ps4_rtmp_parse_url("rtmp://127.0.0.1:19350/live/demo", &u) == 0);
  assert(strcmp(u.host, "127.0.0.1") == 0);
  assert(u.port == 19350);
  assert(strcmp(u.app, "live") == 0);
  assert(strcmp(u.stream_key, "demo") == 0);

  assert(ps4_rtmp_parse_url("http://example.com/a/b", &u) != 0);
  assert(ps4_rtmp_parse_url("rtmp://host/onlyapp", &u) != 0);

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
      m->total_received += (size_t)r;
    }
  }
  close(c);
  return NULL;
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
  assert(ps4_rtmp_connect(&ctx, url, 1280, 720, 60, 48000, 2) == 0);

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
}

static void test_rtmp_bridge_standby_and_av(void) {
  char status_buf[512];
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

  /* Saving a different destination while live must not alter the active broadcast label. */
  assert(ps4_rtmp_bridge_set_config("rtmp://a.rtmp.youtube.com/live2/next_key") == 0);
  ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
  assert(strstr(status_buf, "\"live_host\":\"127.0.0.1\"") != NULL);
  assert(strstr(status_buf, "\"live_service\":\"Custom RTMP\"") != NULL);

  uint8_t idr[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21};
  uint8_t aac[32];
  memset(aac, 0x55, sizeof(aac));
  ps4_rtmp_bridge_feed_video(idr, sizeof(idr), 90000, 1);
  ps4_rtmp_bridge_feed_aac(aac, sizeof(aac), 0);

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

  ps4_rtmp_bridge_stop();
  ps4_rtmp_bridge_status_json(status_buf, sizeof(status_buf));
  assert(strstr(status_buf, "\"lan_ip\":\"") != NULL);
  assert(strstr(status_buf, "\"lan_ip\":\"127.") == NULL);
  assert(strstr(status_buf, "\"live_host\":\"\"") != NULL);
  assert(strstr(status_buf, "\"live_service\":\"\"") != NULL);
  pthread_join(th, NULL);
  close(sfd);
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
  test_rtmp_loopback();
  test_rtmp_bridge_standby_and_av();
  test_startup_notifications();
  return 0;
}
