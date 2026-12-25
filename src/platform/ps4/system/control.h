// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdio.h>
#include "platform/ps4/worker/client.h"

/* Attach to SceRemotePlay, start the worker there and detach. The kernel gates
 * are patched only for this call. */
int pbs_ps4_control_start_worker(pbs_worker_link *link, FILE *log);
/* Restore any gate this process patched and has not restored yet. */
int pbs_ps4_gates_restore(FILE *log);
