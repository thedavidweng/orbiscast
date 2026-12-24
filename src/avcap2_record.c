/* SPDX-License-Identifier: GPL-3.0-only
 * Derived from ProsperoSunshine (src/platform/ps5/capture.c, encoder_qp.h, legacy4_record.h).
 * Layouts below 8.60 come from the PBS-Payload PS5 profiles; of those only 4.03 has streamed on a console. */
#include "avcap2_record.h"

#include <string.h>

#define PURPOSE_REMOTE_PLAY 2
#define MASK_COMPOSITED_SCREEN 2

typedef struct {
  uint32_t below_firmware;
  uint16_t size;
  uint16_t rate;
  uint16_t rate_size;
  uint16_t image;
  uint16_t image_size;
  uint16_t paste;
  uint16_t mode;
} old_layout_t;

static const old_layout_t old_layouts[] = {
    {0x04000000u, 0x218, 0x78, 0x68, 0x130, 0xe8, 0x178, 0x200},
    {0x05000000u, 0x230, 0x90, 0x68, 0x148, 0xe8, 0x190, 0x218},
    {0x06000000u, 0x298, 0x90, 0xd0, 0x1b0, 0xe8, 0x1f8, 0x280},
    {0x08600000u, 0x2a8, 0x90, 0xd0, 0x1b0, 0xf8, 0x1f8, 0x280},
};

static const old_layout_t *old_layout(uint32_t firmware) {
  for (size_t i = 0; i < sizeof(old_layouts) / sizeof(old_layouts[0]); i++) {
    if (firmware < old_layouts[i].below_firmware) {
      return &old_layouts[i];
    }
  }
  return NULL;
}

/* How far the part from 0x198 on sits from its place on 13.00. */
static int record_shift(uint32_t firmware) {
  if (firmware < 0x10000000u) {
    return -0x20;
  }
  if (firmware < 0x11000000u) {
    return -0x18;
  }
  if (firmware >= 0x14000000u && firmware < 0x14200000u) {
    return 0;
  }
  return firmware >= 0x13400000u ? 8 : 0;
}

static void put32(uint8_t *p, size_t at, uint32_t value) {
  memcpy(p + at, &value, sizeof(value));
}

static void put64(uint8_t *p, size_t at, uint64_t value) {
  memcpy(p + at, &value, sizeof(value));
}

static void put_rate(uint8_t *p, size_t at, int fps, int bitrate_kbps) {
  uint64_t average = (uint64_t)bitrate_kbps * 1000u;
  uint64_t peak = average * 9u / 8u;
  put32(p, at, (uint32_t)average);
  put32(p, at + 4, (uint32_t)peak);
  put32(p, at + 8, (uint32_t)(peak * 1001u / ((uint64_t)fps * 1000u)));
}

static void put_common(uint8_t *p, size_t size, int height, int fps) {
  put64(p, 0, size);
  put64(p, 8, 0x28);
  put32(p, 0x14, PURPOSE_REMOTE_PLAY);
  put32(p, 0x18, height == 720 ? 3 : 4);
  put32(p, 0x1c, fps == 60);
  put32(p, 0x28, AVCAP2_RESOURCE_ID);
}

static size_t old_record(uint8_t *p, const old_layout_t *l, int height, int fps, int bitrate_kbps, uint32_t mode) {
  put_common(p, l->size, height, fps);
  put64(p, l->rate, l->rate_size);
  put64(p, l->rate + 8u, 0x20);
  put_rate(p, l->rate + 0x10u, fps, bitrate_kbps);
  put32(p, l->rate + 0x1cu, 18);
  put32(p, l->rate + 0x20u, 51);
  put64(p, l->image, l->image_size);
  put64(p, l->image + 8u, 0x40);
  put32(p, l->image + 0x20u, height == 720 ? 1280 : 1920);
  put32(p, l->image + 0x24u, (uint32_t)height);
  put64(p, l->paste, 0x88);
  memset(p + l->paste + 8, 0xff, 0x80);
  put32(p, l->mode, mode);
  put32(p, l->mode + 4u, MASK_COMPOSITED_SCREEN);
  put64(p, l->mode + 8u, 0x10);
  put32(p, l->mode + 0x10u, 1);
  p[l->mode + 0x14] = 1;
  if (l->size == 0x2a8) {
    put64(p, l->mode + 0x18u, 0x10);
    p[l->mode + 0x20] = 1;
    put32(p, l->mode + 0x24u, 0x6e);
  }
  return l->size;
}

size_t avcap2_output_mode_offset(uint32_t firmware) {
  const old_layout_t *old = old_layout(firmware);
  return old ? old->mode : (size_t)(0x2a0 + record_shift(firmware));
}

size_t avcap2_video_record(uint8_t out[AVCAP2_RECORD_CAP],
                           uint32_t firmware,
                           int height,
                           int fps,
                           int bitrate_kbps,
                           uint32_t output_mode) {
  /* Sizes of the nested blocks on 13.00, by offset. */
  static const struct {
    uint16_t at;
    uint16_t size;
  } blocks[] = {
      {0x30, 0x58},  {0x38, 0x18},  {0x50, 0x10},  {0x88, 0x30},  {0xb8, 0xe0},  {0xc0, 0x20},  {0xe0, 0x20},
      {0x100, 0x20}, {0x120, 0x18}, {0x1e8, 0xf8}, {0x1f0, 0x28}, {0x218, 0x88}, {0x2a8, 0x10},
  };

  memset(out, 0, AVCAP2_RECORD_CAP);
  const old_layout_t *old = old_layout(firmware);
  if (old) {
    return old_record(out, old, height, fps, bitrate_kbps, output_mode);
  }

  int shift = record_shift(firmware);
  size_t size = (size_t)(0x2e0 + shift);
  put_common(out, size, height, fps);
  for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
    int at = blocks[i].at;
    if (shift < 0 && at > 0xb8 && at < 0x198) {
      continue;
    }
    put64(out, (size_t)(at >= 0x198 ? at + shift : at), (uint64_t)(at == 0xb8 ? blocks[i].size + shift : blocks[i].size));
  }
  put32(out, 0x94, (uint32_t)fps * 10u);
  if (shift >= 0) {
    put_rate(out, 0xc8, fps, bitrate_kbps);
  } else {
    /* The rate fields are not known here. The encoder holds one QP, picked so that busy scenes stay below the bitrate. */
    uint32_t qp = bitrate_kbps >= 20000 ? 21 : bitrate_kbps >= 12000 ? 24 : bitrate_kbps >= 8000 ? 27 : 30;
    size_t at = shift == -0x20 ? 0xac : 0xc4;
    put32(out, at, qp);
    put32(out, at + 4, qp + 4);
  }
  size_t mode = (size_t)(0x2a0 + shift);
  put32(out, mode, output_mode);
  put32(out, mode + 4, MASK_COMPOSITED_SCREEN);
  put32(out, mode + 0x10, 1);
  out[mode + 0x14] = 1;
  return size;
}
