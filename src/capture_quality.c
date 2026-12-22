#define _POSIX_C_SOURCE 200809L

#include "capture_quality.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static const int k_presets[] = {1000, 1500, 2500, 3500, 4500, 6000, 8000, 10000};

int ps4_capture_bitrate_valid(int kbps, int max_kbps) {
  return kbps >= PS4_CAPTURE_BITRATE_MIN_KBPS && kbps <= max_kbps;
}

const int *ps4_capture_bitrate_presets(size_t *count) {
  if (count) {
    *count = sizeof(k_presets) / sizeof(k_presets[0]);
  }
  return k_presets;
}

const char *ps4_capture_bitrate_label(int kbps) {
  static const char *const labels[] = {
      "Very low", "Low", "Standard", "Medium", "High", "Best", "Ultra", "Max",
  };
  for (size_t i = 0; i < sizeof(k_presets) / sizeof(k_presets[0]); i++) {
    if (k_presets[i] == kbps) {
      return labels[i];
    }
  }
  return "Custom";
}

int ps4_capture_fps_valid(int fps) {
  return fps == 30 || fps == 60;
}

int ps4_capture_width_for_height(int height) {
  switch (height) {
    case 360: return 640;
    case 540: return 960;
    case 720: return 1280;
    case 1080: return 1920;
    default: return 0;
  }
}

int ps4_capture_avcap_profile_id(int height, int fps) {
  if (!ps4_capture_fps_valid(fps)) {
    return -1;
  }
  switch (height) {
    case 360: return fps == 30 ? 13 : 17;
    case 540: return fps == 30 ? 14 : 18;
    case 720: return fps == 30 ? 15 : 19;
    case 1080: return fps == 30 ? 16 : 20;
    default: return -1;
  }
}

int ps4_capture_build_ps4_request(uint32_t req[PS4_CAPTURE_VIDEO_REQUEST_WORDS],
                                  int height, int fps, int bitrate_kbps,
                                  unsigned usage, unsigned native_image_paste) {
  int profile_id = ps4_capture_avcap_profile_id(height, fps);
  if (!req || profile_id < 0 || usage > 1 || native_image_paste > 1 ||
      !ps4_capture_bitrate_valid(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS)) {
    return -1;
  }
  memset(req, 0, PS4_CAPTURE_VIDEO_REQUEST_WORDS * sizeof(uint32_t));
  req[0x04 / 4] = usage;
  req[0x08 / 4] = req[0x0c / 4] = (uint32_t)profile_id;
  uint32_t bitrate = (uint32_t)bitrate_kbps * 1000u;
  req[0x10 / 4] = (uint32_t)((float)bitrate / 1.1f);
  req[0x14 / 4] = bitrate;
  req[0x18 / 4] = 0x44u;
  req[0x1c / 4] = (uint32_t)fps;
  req[0x24 / 4] = 1u;
  req[0x30 / 4] = 9u;
  req[0x34 / 4] = (bitrate >> 3) / (uint32_t)fps;
  req[0x38 / 4] = 35u;
  req[0x3c / 4] = 51u;
  req[0x40 / 4] = (uint32_t)((double)bitrate_kbps * 0.262 + 1129.9);
  req[0x44 / 4] = (uint32_t)((double)bitrate_kbps * 0.2103 + 554.98);
  req[0x48 / 4] = (bitrate >> 3) / (uint32_t)fps;
  req[0x4c / 4] = height >= 1080 ? 20u : 25u;
  req[0x50 / 4] = bitrate / (uint32_t)fps;
  req[0x54 / 4] = (uint32_t)fps;
  if (native_image_paste) {
    req[0x5c / 4] = 0x01800000u;
    req[0x60 / 4] = 0x01600180u;
    req[0x64 / 4] = 0x00034000u;
    static const char image_paste[32] = "/SceRemotePlayImagePaste";
    memcpy((unsigned char *)req + 0x68, image_paste, sizeof image_paste);
  }
  return 0;
}

int ps4_capture_build_bitrate_setinfo(uint32_t payload[PS4_CAPTURE_BITRATE_SETINFO_WORDS],
                                      int bitrate_kbps, int fps) {
  if (!payload || !ps4_capture_bitrate_valid(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS) ||
      !ps4_capture_fps_valid(fps)) {
    return -1;
  }
  memset(payload, 0, PS4_CAPTURE_BITRATE_SETINFO_WORDS * sizeof(uint32_t));
  uint32_t bitrate = (uint32_t)bitrate_kbps * 1000u;
  payload[0] = (uint32_t)((float)bitrate / 1.1f);
  payload[1] = bitrate;
  payload[2] = (bitrate >> 3) / (uint32_t)fps;
  payload[7] = (bitrate >> 3) / (uint32_t)fps;
  payload[9] = bitrate / (uint32_t)fps;
  payload[10] = (uint32_t)fps;
  return 0;
}

/* Strict unsigned decimal: digits only, no sign, no junk, no overflow. */
static int parse_uint_strict(const char *s, size_t len, int *out) {
  if (len == 0) {
    return -1;
  }
  long v = 0;
  for (size_t i = 0; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') {
      return -1;
    }
    v = v * 10 + (s[i] - '0');
    if (v > 2147483647L) {
      return -1;
    }
  }
  *out = (int)v;
  return 0;
}

int ps4_capture_parse_query_int(const char *query, const char *key, int *out) {
  if (!query || !key || !out) {
    return -1;
  }
  size_t key_len = strlen(key);
  const char *p = query;
  for (;;) {
    if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
      const char *val = p + key_len + 1;
      const char *end = strchr(val, '&');
      size_t len = end ? (size_t)(end - val) : strlen(val);
      return parse_uint_strict(val, len, out);
    }
    const char *amp = strchr(p, '&');
    if (!amp) {
      return -1;
    }
    p = amp + 1;
  }
}

static int cfg_parse_impl(const char *text, int *height, int *fps, int *bitrate_kbps) {
  if (!text) {
    return -1;
  }
  int found = 0;
  const char *p = text;
  while (*p) {
    const char *nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    while (len > 0 && p[len - 1] == '\r') {
      len--;
    }
    int value = 0;
    int *target = NULL;
    size_t key_len = 0;
    if (len > 7 && strncmp(p, "height=", 7) == 0) {
      target = height;
      key_len = 7;
    } else if (len > 4 && strncmp(p, "fps=", 4) == 0) {
      target = fps;
      key_len = 4;
    } else if (len > 13 && strncmp(p, "bitrate_kbps=", 13) == 0) {
      target = bitrate_kbps;
      key_len = 13;
    }
    if (target && parse_uint_strict(p + key_len, len - key_len, &value) == 0 && value > 0) {
      *target = value;
      found = 1;
    }
    p = nl ? nl + 1 : p + len;
    if (!nl) {
      break;
    }
  }
  return found ? 0 : -1;
}

int ps4_capture_cfg_parse(const char *text, int *height, int *bitrate_kbps) {
  return cfg_parse_impl(text, height, NULL, bitrate_kbps);
}

int ps4_capture_cfg_parse_ex(const char *text, int *height, int *fps, int *bitrate_kbps) {
  return cfg_parse_impl(text, height, fps, bitrate_kbps);
}

size_t ps4_capture_cfg_format(char *out, size_t cap, int height, int bitrate_kbps) {
  if (!out || cap == 0) {
    return 0;
  }
  int n = snprintf(out, cap, "height=%d\nbitrate_kbps=%d\n", height, bitrate_kbps);
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return (size_t)n >= cap ? cap - 1 : (size_t)n;
}

size_t ps4_capture_cfg_format_ex(char *out, size_t cap, int height, int fps, int bitrate_kbps) {
  if (!out || cap == 0) {
    return 0;
  }
  int n = snprintf(out, cap, "height=%d\nfps=%d\nbitrate_kbps=%d\n", height, fps, bitrate_kbps);
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return (size_t)n >= cap ? cap - 1 : (size_t)n;
}

static int cfg_load_impl(const char *path, int *height, int *fps, int *bitrate_kbps) {
  if (!path) {
    return -1;
  }
  FILE *f = fopen(path, "r");
  if (!f) {
    return -1;
  }
  char buf[256];
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  buf[n] = '\0';
  return cfg_parse_impl(buf, height, fps, bitrate_kbps);
}

int ps4_capture_cfg_load(const char *path, int *height, int *bitrate_kbps) {
  if (!height || !bitrate_kbps) {
    return -1;
  }
  return cfg_load_impl(path, height, NULL, bitrate_kbps);
}

int ps4_capture_cfg_load_ex(const char *path, int *height, int *fps, int *bitrate_kbps) {
  if (!height || !fps || !bitrate_kbps) {
    return -1;
  }
  return cfg_load_impl(path, height, fps, bitrate_kbps);
}

static int cfg_write(const char *path, const char *buf, size_t len) {
  char tmp[1024];
  int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  if (tn < 0 || (size_t)tn >= sizeof(tmp)) {
    return -1;
  }
  FILE *f = fopen(tmp, "w");
  if (!f) {
    return -1;
  }
  size_t written = fwrite(buf, 1, len, f);
  int rc = fclose(f);
  if (written != len || rc != 0) {
    remove(tmp);
    return -1;
  }
  (void)chmod(tmp, 0600);
  if (rename(tmp, path) != 0) {
    remove(tmp);
    return -1;
  }
  return 0;
}

int ps4_capture_cfg_save(const char *path, int height, int bitrate_kbps) {
  if (!path || height <= 0 || bitrate_kbps <= 0) {
    return -1;
  }
  char buf[64];
  size_t len = ps4_capture_cfg_format(buf, sizeof(buf), height, bitrate_kbps);
  return cfg_write(path, buf, len);
}

int ps4_capture_cfg_save_ex(const char *path, int height, int fps, int bitrate_kbps) {
  if (!path || height <= 0 || !ps4_capture_fps_valid(fps) || bitrate_kbps <= 0) {
    return -1;
  }
  char buf[80];
  size_t len = ps4_capture_cfg_format_ex(buf, sizeof(buf), height, fps, bitrate_kbps);
  return cfg_write(path, buf, len);
}
