// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/* Daemon side of the worker that runs inside SceRemotePlay (worker/remote.h).
 *
 * Stopping SceRemotePlay for every Avcap call kept it frozen for the whole
 * session and preceded heap corruption, so the calls run there on a thread of
 * their own. */
#include <stdint.h>

/* The worker connects to a loopback listener owned by the daemon. Any failed
 * exchange is final: the worker may still be inside the call, so nothing more
 * is sent, and closing the link makes it release the session once it returns. */
typedef struct {
  int listen_fd;
  int fd;
  uint32_t port;
  uint32_t cookie;
  int fatal;
} pbs_worker_link;

/* Listen on 127.0.0.1:port_hint (0 picks an ephemeral port). */
int pbs_worker_link_open(pbs_worker_link *link, unsigned port_hint);
/* Wait for the worker connection and verify the handshake cookie. */
int pbs_worker_link_accept(pbs_worker_link *link, unsigned timeout_ms);
/* Run fn(args[0..5]) on the worker thread. */
int pbs_worker_link_call(pbs_worker_link *link, uint64_t fn,
                         const uint64_t args[6], int64_t *result,
                         unsigned timeout_ms);
/* Copy size bytes of target memory into dst through the worker. */
int pbs_worker_link_copy(pbs_worker_link *link, uint64_t address, void *dst,
                         uint32_t size, unsigned timeout_ms);
int pbs_worker_link_write(pbs_worker_link *link, uint64_t address,
                          const void *src, uint32_t size, unsigned timeout_ms);
int pbs_worker_link_scratch(pbs_worker_link *link, uint64_t *address);
/* Run one session command (PBS_WORKER_CMD_ACQUIRE to RELEASE). */
int pbs_worker_link_session(pbs_worker_link *link, uint32_t cmd, uint64_t arg,
                            int64_t *result);
/* Release the session and end the worker. 0 when everything was given back. */
int pbs_worker_link_exit(pbs_worker_link *link);
void pbs_worker_link_close(pbs_worker_link *link);
