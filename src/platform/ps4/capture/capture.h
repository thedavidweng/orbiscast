// SPDX-License-Identifier: GPL-3.0-or-later
/* PS4 Avcap capture. The service only admits SceRemotePlay as a client, so
 * every call runs on a worker thread inside that process, and the worker owns
 * what the calls take (platform/ps4/worker/remote.h). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PBS_PS4_BUSY ((int)0x80a70008) /* Remote Play has the encoder */

/* Asked from our own process, before SceRemotePlay is touched. */
int pbs_ps4_remote_play_running(void);
/* Start the worker. Takes nothing from Remote Play. PBS_PS4_BUSY when a Remote
 * Play session is already running. */
int pbs_ps4_capture_begin(FILE *log);
/* Release the session and end the worker. 0 when everything was given back. */
int pbs_ps4_capture_end(void);

/* Take the capture session, the one thing Remote Play has to share. */
int pbs_ps4_acquire(void);
/* Give it back. yield: Remote Play has just taken over, so leave the global
 * capture request to it. */
int pbs_ps4_release(int yield);

int pbs_ps4_open(const uint32_t *params, size_t size);
int pbs_ps4_start(void);
int pbs_ps4_close(void);
int pbs_ps4_read(void *out, size_t size, void *info);
int pbs_ps4_info(unsigned type, void *out, size_t size);
int pbs_ps4_keyframe(void);
int pbs_ps4_set_bitrate(int bitrate_kbps, int fps);
/* Read the current system capture request without changing it. */
int pbs_ps4_static_info(unsigned type, void *out, size_t size);
int pbs_ps4_remoteplay_status(unsigned char *status);
