#ifndef ORBISCAST_PS5_CAPTURE_H
#define ORBISCAST_PS5_CAPTURE_H

#include <stddef.h>
#include <stdint.h>

#define CAPTURE_EMPTY 0
#define CAPTURE_LOST (-1)
/* The current app doesn't allow capture. Frames come back by themselves. */
#define CAPTURE_BLOCKED (-2)

/* OpenVideo returns this once the console's own capture path hangs; only a console restart clears it. */
#define CAPTURE_RC_STUCK ((int)0xffffffff)
#define CAPTURE_RC_NOT_ACTIVE ((int)0x81950008)

typedef enum {
  CAPTURE_OK = 0,
  CAPTURE_ERR_MODULES,
  CAPTURE_ERR_BUSY,
  CAPTURE_ERR_GRANT,
  CAPTURE_ERR_VR,
  CAPTURE_ERR_CALL,
} capture_error_t;

typedef struct {
  capture_error_t error;
  const char *step;
  int rc;
} capture_result_t;

typedef struct {
  uint8_t sps[0x80];
  size_t sps_len;
  uint8_t pps[0x80];
  size_t pps_len;
} capture_headers_t;

/* Provided by the program. */
void capture_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Loads the system modules and resolves their functions. Call once, before any other thread runs. */
capture_result_t capture_init(uint32_t firmware);
capture_result_t capture_open(int height, int fps, int bitrate_kbps, capture_headers_t *headers);
void capture_close(void);

/* Never blocks. Returns the frame's size, CAPTURE_EMPTY, CAPTURE_LOST or CAPTURE_BLOCKED. */
int capture_read_video(void *frame, size_t cap, uint32_t *pts90k);
void capture_request_keyframe(void);

/* 48 kHz stereo float PCM. May run on another thread than video, but only between open and close. */
int capture_open_audio(void);
int capture_read_audio(void *pcm, size_t cap);
void capture_close_audio(void);

#endif
