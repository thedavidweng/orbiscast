#ifndef PS4_CAPTURE_QUALITY_H
#define PS4_CAPTURE_QUALITY_H

#include <stddef.h>
#include <stdint.h>

#define PS4_CAPTURE_BITRATE_MIN_KBPS 1000
#define PS4_CAPTURE_BITRATE_MAX_PS4_KBPS 15000
#define PS4_CAPTURE_BITRATE_MAX_PS5_KBPS 30000
#define PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS 4500
#define PS4_CAPTURE_BITRATE_DEFAULT_PS5_KBPS 6000
#define PS4_CAPTURE_FPS_DEFAULT 60
#define PS4_CAPTURE_VIDEO_REQUEST_WORDS 66
#define PS4_CAPTURE_BITRATE_SETINFO_WORDS 11

int ps4_capture_bitrate_valid(int kbps, int max_kbps);
const int *ps4_capture_bitrate_presets(size_t *count);
const char *ps4_capture_bitrate_label(int kbps);

int ps4_capture_fps_valid(int fps);
int ps4_capture_width_for_height(int height);
int ps4_capture_avcap_profile_id(int height, int fps);
int ps4_capture_build_ps4_request(uint32_t req[PS4_CAPTURE_VIDEO_REQUEST_WORDS],
                                  int height, int fps, int bitrate_kbps,
                                  unsigned usage, unsigned native_image_paste);
int ps4_capture_build_bitrate_setinfo(uint32_t payload[PS4_CAPTURE_BITRATE_SETINFO_WORDS],
                                      int bitrate_kbps, int fps);

int ps4_capture_parse_query_int(const char *query, const char *key, int *out);

int ps4_capture_cfg_parse(const char *text, int *height, int *bitrate_kbps);
size_t ps4_capture_cfg_format(char *out, size_t cap, int height, int bitrate_kbps);
int ps4_capture_cfg_load(const char *path, int *height, int *bitrate_kbps);
int ps4_capture_cfg_save(const char *path, int height, int bitrate_kbps);

int ps4_capture_cfg_parse_ex(const char *text, int *height, int *fps, int *bitrate_kbps);
size_t ps4_capture_cfg_format_ex(char *out, size_t cap, int height, int fps, int bitrate_kbps);
int ps4_capture_cfg_load_ex(const char *path, int *height, int *fps, int *bitrate_kbps);
int ps4_capture_cfg_save_ex(const char *path, int height, int fps, int bitrate_kbps);

#endif
