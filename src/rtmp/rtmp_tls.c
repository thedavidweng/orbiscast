#define _POSIX_C_SOURCE 200809L

#include "rtmp_tls.h"

#include <bearssl.h>
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <trust_anchors.h>

struct ps4_tls {
  int fd;
  br_ssl_client_context sc;
  br_x509_minimal_context xc;
  br_sslio_context ioc;
  unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
};

static int tls_sock_read(void *ctx, unsigned char *buf, size_t len) {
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

static int tls_sock_write(void *ctx, const unsigned char *buf, size_t len) {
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

static int tls_time_check(void *tctx,
                          uint32_t not_before_days,
                          uint32_t not_before_seconds,
                          uint32_t not_after_days,
                          uint32_t not_after_seconds) {
  (void)tctx;
  time_t now = time(NULL);
  /* Consoles without an NTP-synced RTC (dead CMOS battery) report pre-2024 dates.
   * Keep full X.509 signature-chain and hostname verification active in that case. */
  if (now < (time_t)1704067200) {
    return 0;
  }
  uint64_t u = (uint64_t)now;
  uint32_t vd = (uint32_t)(u / 86400u) + 719528u;
  uint32_t vs = (uint32_t)(u % 86400u);
  if (vd < not_before_days || (vd == not_before_days && vs < not_before_seconds)) {
    return -1;
  }
  if (vd > not_after_days || (vd == not_after_days && vs > not_after_seconds)) {
    return 1;
  }
  return 0;
}

ps4_tls_t *ps4_tls_connect(int fd,
                           const char *host,
                           const void *trust_anchors,
                           size_t trust_anchor_count) {
  if (fd < 0 || !host || !host[0]) {
    return NULL;
  }
  ps4_tls_t *t = (ps4_tls_t *)calloc(1, sizeof(*t));
  if (!t) {
    return NULL;
  }
  t->fd = fd;

  const br_x509_trust_anchor *tas = NULL;
  size_t ta_num = 0;
  if (trust_anchors && trust_anchor_count > 0) {
    tas = (const br_x509_trust_anchor *)trust_anchors;
    ta_num = trust_anchor_count;
  } else {
    tas = orbiscast_tls_trust_anchors(&ta_num);
  }

  br_ssl_client_init_full(&t->sc, &t->xc, tas, ta_num);
  br_x509_minimal_set_time_callback(&t->xc, NULL, tls_time_check);
  br_ssl_engine_set_buffer(&t->sc.eng, t->iobuf, sizeof(t->iobuf), 1);
  if (br_ssl_client_reset(&t->sc, host, 0) == 0) {
    free(t);
    return NULL;
  }
  br_sslio_init(&t->ioc, &t->sc.eng, tls_sock_read, &t->fd, tls_sock_write, &t->fd);
  if (br_sslio_flush(&t->ioc) != 0) {
    free(t);
    return NULL;
  }
  return t;
}

int ps4_tls_write_all(ps4_tls_t *tls, const uint8_t *buf, size_t len) {
  if (!tls || (!buf && len > 0)) {
    return -1;
  }
  if (len == 0) {
    return 0;
  }
  return br_sslio_write_all(&tls->ioc, buf, len) == 0 ? 0 : -1;
}

int ps4_tls_flush(ps4_tls_t *tls) {
  if (!tls) {
    return -1;
  }
  return br_sslio_flush(&tls->ioc) == 0 ? 0 : -1;
}

int ps4_tls_recv_all(ps4_tls_t *tls, uint8_t *buf, size_t len) {
  if (!tls || (!buf && len > 0)) {
    return -1;
  }
  if (len == 0) {
    return 0;
  }
  return br_sslio_read_all(&tls->ioc, buf, len) == 0 ? 0 : -1;
}

void ps4_tls_drain(ps4_tls_t *tls, int timeout_ms) {
  if (!tls) {
    return;
  }
  uint8_t tmp[512];
  int wait_ms = timeout_ms;
  for (;;) {
    unsigned state = br_ssl_engine_current_state(&tls->sc.eng);
    if (state & BR_SSL_CLOSED) {
      return;
    }
    if (state & BR_SSL_RECVAPP) {
      if (br_sslio_read(&tls->ioc, tmp, sizeof(tmp)) <= 0) {
        return;
      }
      wait_ms = 20;
      continue;
    }
    struct pollfd pfd;
    pfd.fd = tls->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int pr = poll(&pfd, 1, wait_ms);
    if (pr <= 0 || !(pfd.revents & POLLIN)) {
      return;
    }
    if (br_sslio_read(&tls->ioc, tmp, sizeof(tmp)) <= 0) {
      return;
    }
    wait_ms = 20;
  }
}

void ps4_tls_close(ps4_tls_t *tls) {
  if (!tls) {
    return;
  }
  free(tls);
}
