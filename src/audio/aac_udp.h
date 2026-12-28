#ifndef ORBISCAST_AAC_UDP_H
#define ORBISCAST_AAC_UDP_H

#include <stddef.h>
#include <stdint.h>

#define ORBISCAST_AUDIO_UDP_PORT 7521
#define ORBISCAST_AUDIO_RATE 48000
#define ORBISCAST_AUDIO_CHANNELS 2

/* PCM arrives on port, peak levels on port + 1. */
int orbiscast_audio_udp_start(uint16_t port);
void orbiscast_audio_udp_stop(void);
/* Peaks of the last 100 ms, 0 to 32767: game left, game right, microphone.
 * Returns 0 when none have arrived for a second. */
int orbiscast_audio_levels(uint16_t out[3]);
void orbiscast_audio_feed_f32le(const void *pcm_f32, size_t len);

#endif
