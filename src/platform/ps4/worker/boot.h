// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdio.h>
#include "common/process/inject.h"
#include "platform/ps4/worker/client.h"

/* Start the worker thread in the attached target, detach, and connect to it.
 * Returns 0 when the link is ready. Any failure after the thread exists leaves
 * the target detached and the link closed, which ends the thread.
 * The code stays in the target: a closed socket does not prove the thread has
 * returned from it. */
int pbs_ps4_worker_boot(pbs_inject_t *ctx, pbs_worker_link *link, FILE *log);
/* sceShellCoreUtilGetRemotePlayStatus(uint8_t *) in the target, or 0. */
intptr_t pbs_ps4_remote_play_status_fn(pid_t pid);
