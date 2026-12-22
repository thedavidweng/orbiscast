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

int ps4_capture_cfg_parse(const char *text, int *height, int *bitrate_kbps) {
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

int ps4_capture_cfg_load(const char *path, int *height, int *bitrate_kbps) {
  if (!path || !height || !bitrate_kbps) {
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
  return ps4_capture_cfg_parse(buf, height, bitrate_kbps);
}

int ps4_capture_cfg_save(const char *path, int height, int bitrate_kbps) {
  if (!path || height <= 0 || bitrate_kbps <= 0) {
    return -1;
  }
  char tmp[1024];
  int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  if (tn < 0 || (size_t)tn >= sizeof(tmp)) {
    return -1;
  }
  char buf[64];
  size_t len = ps4_capture_cfg_format(buf, sizeof(buf), height, bitrate_kbps);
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
