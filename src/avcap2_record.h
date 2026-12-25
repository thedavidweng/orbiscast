#ifndef ORBISCAST_AVCAP2_RECORD_H
#define ORBISCAST_AVCAP2_RECORD_H

#include <stddef.h>
#include <stdint.h>

/* ResourceArbitrator id of the Remote Play capture profile, valid up to 1080p. */
#define AVCAP2_RESOURCE_ID 180
#define AVCAP2_RECORD_CAP 0x300

/* Fills out with the sceAvcap2OpenVideo record of this firmware and returns its size. */
size_t avcap2_video_record(uint8_t out[AVCAP2_RECORD_CAP],
                           uint32_t firmware,
                           int height,
                           int fps,
                           int bitrate_kbps,
                           uint32_t output_mode);
/* Where output_mode sits in that record. */
size_t avcap2_output_mode_offset(uint32_t firmware);

#endif
