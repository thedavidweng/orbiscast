// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

/* Replaces a daemon that is already running, see ADR 0006. Call it before anything is written to
 * the capture log: the running daemon still owns that file. */
typedef enum {
  OC_HANDOVER_CLEAR = 0,    /* nothing was running, or it has ended */
  OC_HANDOVER_SAME,         /* this build is already running */
  OC_HANDOVER_BUSY,         /* it is broadcasting or recording */
  OC_HANDOVER_REMOTE_PLAY,  /* a new daemon could not start now */
  OC_HANDOVER_UNSUPPORTED,  /* it can't be asked to end from here */
  OC_HANDOVER_FAILED        /* it was asked, but did not confirm that it gave everything back */
} oc_handover_result;

typedef struct {
  int port, ports;          /* where a daemon can listen */
  const char *build;
  const char *log;          /* capture log of the running daemon */
  int (*remote_play)(void);
  unsigned timeout_ms;
} oc_handover_options;

oc_handover_result oc_handover(const oc_handover_options *options);

/* The handler that ends a daemon. install saves what was there before; restore puts it back and must
 * run before the payload returns, because its code is gone afterwards. */
int oc_shutdown_requested(void);
void oc_shutdown_request(void);
void oc_shutdown_handlers_install(void);
void oc_shutdown_handlers_restore(void);
