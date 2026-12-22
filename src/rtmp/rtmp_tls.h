#ifndef PS4_STREAM_RTMP_TLS_H
#define PS4_STREAM_RTMP_TLS_H

#include <stddef.h>
#include <stdint.h>

typedef struct ps4_tls ps4_tls_t;

ps4_tls_t *ps4_tls_connect(int fd,
                           const char *host,
                           const void *trust_anchors,
                           size_t trust_anchor_count);

int ps4_tls_write_all(ps4_tls_t *tls, const uint8_t *buf, size_t len);
int ps4_tls_flush(ps4_tls_t *tls);
int ps4_tls_recv_all(ps4_tls_t *tls, uint8_t *buf, size_t len);
void ps4_tls_drain(ps4_tls_t *tls, int timeout_ms);
void ps4_tls_close(ps4_tls_t *tls);

#endif
