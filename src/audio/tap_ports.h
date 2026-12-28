#ifndef ORBISCAST_TAP_PORTS_H
#define ORBISCAST_TAP_PORTS_H

#include <stdint.h>
#include <stdatomic.h>

/* SceAudioOut port types that carry TV audio. Voice, personal and pad speaker
 * stay private to the player's headset or controller. */
#define TAP_PORT_TYPE_MAIN 0
#define TAP_PORT_TYPE_BGM 1
#define TAP_PORT_TYPE_AUDIO3D 126

#define TAP_RATE 48000u
#define TAP_SOURCES 8
#define TAP_MAX_GRAIN 2048u
#define TAP_FIFO_FRAMES 8192u /* power of two */
#define TAP_MIX_FRAMES 1024u  /* 4096 bytes: one UDP packet */
/* How far one port may run ahead before a quiet one is mixed as silence.
 * Must exceed the largest grain so a slow-cadence port is not written off. */
#define TAP_STALL_FRAMES 4096u
#define TAP_SILENT_FRAMES (5u * TAP_RATE)

#define TAP_REPORT_NONE 0
#define TAP_REPORT_SIGNAL 1
#define TAP_REPORT_SILENT 2

/* One producer (the game thread that owns the port), one consumer (the mixer). */
typedef struct {
  _Atomic int32_t handle; /* 0 = free, -1 = being claimed */
  _Atomic uint32_t cfg;   /* grain << 16 | format */
  atomic_flag busy;
  _Atomic uint32_t head, tail;
  _Atomic uint32_t fed;   /* frames seen, saturating at TAP_SILENT_FRAMES */
  _Atomic int nonzero;
  _Atomic int reported;
  int live; /* consumer only */
  int16_t pcm[TAP_FIFO_FRAMES * 2u];
} tap_source_t;

typedef struct {
  tap_source_t src[TAP_SOURCES];
  int32_t mic; /* handle of the microphone, metered apart from the game */
  uint16_t peak[3]; /* game left, game right, microphone; the reader clears them */
} tap_mixer_t;

static inline void tap_peak(uint16_t *peak, int32_t v) {
  if (v < 0) v = -v;
  if (v > 32767) v = 32767;
  if (v > *peak) *peak = (uint16_t)v;
}

static inline int tap_type_supported(int32_t type) {
  return type == TAP_PORT_TYPE_MAIN || type == TAP_PORT_TYPE_BGM || type == TAP_PORT_TYPE_AUDIO3D;
}

static inline void tap_reset_report(tap_source_t *s) {
  s->fed = 0;
  s->nonzero = 0;
  s->reported = 0;
}

static inline int tap_find(tap_mixer_t *m, int32_t handle) {
  if (handle <= 0) return -1;
  for (int i = 0; i < TAP_SOURCES; i++) {
    if (m->src[i].handle == handle) return i;
  }
  return -1;
}

static inline int tap_register(tap_mixer_t *m, int32_t handle, uint32_t grain, uint32_t fmt) {
  if (handle <= 0 || !grain || grain > TAP_MAX_GRAIN || fmt > 7u) return 0;
  for (int i = 0; i < TAP_SOURCES; i++) {
    int32_t empty = 0;
    tap_source_t *s = &m->src[i];
    if (!atomic_compare_exchange_strong(&s->handle, &empty, -1)) continue;
    s->cfg = grain << 16 | fmt;
    tap_reset_report(s);
    s->handle = handle;
    return 1;
  }
  return 0;
}

/* Audio already queued for the port still gets mixed. */
static inline void tap_unregister(tap_mixer_t *m, int slot, int32_t handle) {
  if (slot >= 0 && slot < TAP_SOURCES) {
    (void)atomic_compare_exchange_strong(&m->src[slot].handle, &handle, 0);
  }
}

static inline int16_t tap_clamp_s16(int32_t v) {
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return (int16_t)v;
}

static inline int16_t tap_f32_to_s16(float v) {
  if (v > 1.0f) v = 1.0f;
  if (v < -1.0f) v = -1.0f;
  return (int16_t)(v * 32767.0f);
}

/* SceAudioOut formats: 0=S16 mono, 1=S16 stereo, 2=S16 8ch, 3=float mono,
 * 4=float stereo, 5=float 8ch, 6=S16 8ch std, 7=float 8ch std. */
static inline void tap_convert(uint32_t fmt, const void *ptr, uint32_t offset, uint32_t frames, int16_t *dst) {
  if (fmt == 0u) {
    const int16_t *src = (const int16_t *)ptr + offset;
    for (uint32_t i = 0; i < frames; i++) {
      dst[i * 2u] = src[i];
      dst[i * 2u + 1u] = src[i];
    }
  } else if (fmt == 1u) {
    const int16_t *src = (const int16_t *)ptr + offset * 2u;
    for (uint32_t i = 0; i < frames * 2u; i++) {
      dst[i] = src[i];
    }
  } else if (fmt == 2u || fmt == 6u) {
    const int16_t *src = (const int16_t *)ptr + offset * 8u;
    for (uint32_t i = 0; i < frames; i++) {
      const int16_t *f = src + i * 8u;
      int32_t l = (int32_t)f[0] + ((int32_t)f[2] * 7) / 10 + (int32_t)f[4] / 2 + (int32_t)f[6] / 2;
      int32_t r = (int32_t)f[1] + ((int32_t)f[2] * 7) / 10 + (int32_t)f[5] / 2 + (int32_t)f[7] / 2;
      dst[i * 2u] = tap_clamp_s16(l);
      dst[i * 2u + 1u] = tap_clamp_s16(r);
    }
  } else if (fmt == 3u) {
    const float *src = (const float *)ptr + offset;
    for (uint32_t i = 0; i < frames; i++) {
      int16_t s = tap_f32_to_s16(src[i]);
      dst[i * 2u] = s;
      dst[i * 2u + 1u] = s;
    }
  } else if (fmt == 4u) {
    const float *src = (const float *)ptr + offset * 2u;
    for (uint32_t i = 0; i < frames * 2u; i++) {
      dst[i] = tap_f32_to_s16(src[i]);
    }
  } else {
    const float *src = (const float *)ptr + offset * 8u;
    for (uint32_t i = 0; i < frames; i++) {
      const float *f = src + i * 8u;
      float l = f[0] + 0.707f * f[2] + 0.5f * f[4] + 0.5f * f[6];
      float r = f[1] + 0.707f * f[2] + 0.5f * f[5] + 0.5f * f[7];
      dst[i * 2u] = tap_f32_to_s16(l);
      dst[i * 2u + 1u] = tap_f32_to_s16(r);
    }
  }
}

/* Real-time safe: never blocks or allocates. A full FIFO drops the buffer. */
static inline void tap_push(tap_source_t *s, const void *ptr) {
  if (!ptr || atomic_flag_test_and_set(&s->busy)) return;
  uint32_t cfg = s->cfg;
  uint32_t grain = cfg >> 16;
  uint32_t head = atomic_load_explicit(&s->head, memory_order_relaxed);
  uint32_t tail = atomic_load_explicit(&s->tail, memory_order_acquire);
  if (grain <= TAP_FIFO_FRAMES - (head - tail)) {
    int any = 0;
    for (uint32_t off = 0; off < grain;) {
      uint32_t at = (head + off) % TAP_FIFO_FRAMES;
      uint32_t n = grain - off;
      if (n > TAP_FIFO_FRAMES - at) n = TAP_FIFO_FRAMES - at;
      int16_t *dst = &s->pcm[at * 2u];
      tap_convert(cfg & 0xffffu, ptr, off, n, dst);
      for (uint32_t i = 0; i < n * 2u; i++) any |= dst[i];
      off += n;
    }
    atomic_store_explicit(&s->head, head + grain, memory_order_release);
    if (any) s->nonzero = 1;
    if (s->fed < TAP_SILENT_FRAMES) s->fed += grain;
  }
  atomic_flag_clear(&s->busy);
}

/* Microphone setting: 0 off, 1 automatic, otherwise a fixed gain in percent. */
#define TAP_MIC_AUTO 1
#define TAP_MIC_MAX_PERCENT 1600

/* Automatic gain: brings speech to about -18 LUFS, whatever the headset.
 * Levels are mean squares of 16-bit samples; the rates assume 16 ms blocks. */
#define TAP_AGC_TARGET 9.6e6f /* -20.5 dBFS in mono, which plays in both channels */
#define TAP_AGC_QUIETEST 1100.0f /* -60 dBFS: nothing below this counts as speech */
#define TAP_AGC_MIN_GAIN 0.25f
#define TAP_AGC_MAX_GAIN 16.0f

typedef struct {
  float gain;   /* chosen from the speech level; starts at 4 */
  float speech; /* smoothed level while someone speaks, 0 before the first word */
  float floor;  /* background noise */
  float peak;   /* loudest recent speech, so that quieter sounds in the room are left alone */
  float used;   /* gain at the end of the previous block */
} tap_agc_t;

/* Leaves quiet samples alone and bends loud ones so that they stay below -1 dBFS. */
static inline int16_t tap_soft_limit(float v) {
  const float knee = 16384.0f, room = 29204.0f - 16384.0f;
  float a = v < 0 ? -v : v;
  if (a > knee) {
    float over = a - knee;
    a = knee + room * over / (over + room);
  }
  return (int16_t)(v < 0 ? -a : a);
}

static inline void tap_agc_adapt(tap_agc_t *s, const int16_t *pcm, uint32_t samples) {
  float mean = 0, level = 0;
  if (s->gain <= 0) s->gain = 4.0f;
  for (uint32_t i = 0; i < samples; i++) mean += pcm[i];
  mean /= (float)samples;
  for (uint32_t i = 0; i < samples; i++) level += (pcm[i] - mean) * (pcm[i] - mean);
  level /= (float)samples;

  s->floor = level < s->floor || s->floor <= 0 ? level + 1.0f : s->floor * 1.0037f; /* 1 dB/s */
  s->peak *= 0.9985f; /* 0.4 dB/s */
  if (level > TAP_AGC_QUIETEST && level > s->floor * 8.0f && level * 32.0f > s->peak) {
    if (level > s->peak) s->peak = level;
    s->speech += (level - s->speech) * (s->speech > 0 ? 0.03f : 1.0f);
    float out = s->speech * s->gain * s->gain;
    if (out < TAP_AGC_TARGET * 0.9f) s->gain *= 1.011f;      /* up 6 dB/s */
    else if (out > TAP_AGC_TARGET * 1.1f) s->gain *= 0.978f; /* down 12 dB/s */
    if (s->gain < TAP_AGC_MIN_GAIN) s->gain = TAP_AGC_MIN_GAIN;
    if (s->gain > TAP_AGC_MAX_GAIN) s->gain = TAP_AGC_MAX_GAIN;
  }
}

static inline void tap_mic_gain(tap_agc_t *s, int16_t *pcm, uint32_t samples, int setting) {
  if (samples == 0) return;
  if (setting == TAP_MIC_AUTO) tap_agc_adapt(s, pcm, samples);
  float to = setting == TAP_MIC_AUTO ? s->gain : (float)setting / 100.0f;
  float step = (to - s->used) / (float)samples;
  for (uint32_t i = 0; i < samples; i++) pcm[i] = tap_soft_limit((float)pcm[i] * (s->used += step));
  s->used = to;
}

/* Triples 16 kHz mono to 48 kHz. prev carries the last sample between buffers. */
static inline void tap_upsample3(const int16_t *in, uint32_t frames, int16_t *out, int16_t *prev) {
  int32_t p = *prev;
  for (uint32_t i = 0; i < frames; i++) {
    int32_t s = in[i];
    out[i * 3u] = (int16_t)(p + (s - p) / 3);
    out[i * 3u + 1u] = (int16_t)(p + (s - p) * 2 / 3);
    out[i * 3u + 2u] = (int16_t)s;
    p = s;
  }
  *prev = (int16_t)p;
}

/* Sums the ports into at most TAP_MIX_FRAMES stereo frames. Returns 0 while a
 * port that has been delivering still owes its next buffer. */
static inline uint32_t tap_mix(tap_mixer_t *m, int16_t *out) {
  uint32_t avail[TAP_SOURCES];
  uint32_t frames = TAP_MIX_FRAMES, most = 0;
  int owed = 0;
  for (int i = 0; i < TAP_SOURCES; i++) {
    tap_source_t *s = &m->src[i];
    uint32_t head = atomic_load_explicit(&s->head, memory_order_acquire);
    avail[i] = head - atomic_load_explicit(&s->tail, memory_order_relaxed);
    if (avail[i]) {
      s->live = 1;
      if (avail[i] < frames) frames = avail[i];
      if (avail[i] > most) most = avail[i];
    } else if (s->handle == 0) {
      s->live = 0;
    } else if (s->live) {
      owed = 1;
    }
  }
  if (!most || (owed && most < TAP_STALL_FRAMES)) return 0;

  for (uint32_t k = 0; k < frames; k++) {
    int32_t l = 0, r = 0, mic = 0;
    for (int i = 0; i < TAP_SOURCES; i++) {
      if (!avail[i]) continue;
      tap_source_t *s = &m->src[i];
      uint32_t at = (atomic_load_explicit(&s->tail, memory_order_relaxed) + k) % TAP_FIFO_FRAMES;
      if (m->mic && s->handle == m->mic) {
        mic += s->pcm[at * 2u]; /* mono: both channels are the same */
        continue;
      }
      l += s->pcm[at * 2u];
      r += s->pcm[at * 2u + 1u];
    }
    tap_peak(&m->peak[0], l);
    tap_peak(&m->peak[1], r);
    tap_peak(&m->peak[2], mic);
    out[k * 2u] = tap_clamp_s16(l + mic);
    out[k * 2u + 1u] = tap_clamp_s16(r + mic);
  }
  for (int i = 0; i < TAP_SOURCES; i++) {
    tap_source_t *s = &m->src[i];
    if (avail[i]) {
      uint32_t tail = atomic_load_explicit(&s->tail, memory_order_relaxed);
      atomic_store_explicit(&s->tail, tail + frames, memory_order_release);
    } else {
      s->live = 0;
    }
  }
  return frames;
}

/* Each verdict is returned once: silence after TAP_SILENT_FRAMES of zeros,
 * signal on the first non-zero sample. */
static inline int tap_report(tap_source_t *s) {
  if (s->handle <= 0) return TAP_REPORT_NONE;
  int report = TAP_REPORT_NONE;
  if (s->nonzero) {
    report = TAP_REPORT_SIGNAL;
  } else if (s->fed >= TAP_SILENT_FRAMES) {
    report = TAP_REPORT_SILENT;
  }
  if (!report || (s->reported & report)) return TAP_REPORT_NONE;
  s->reported |= report;
  return report;
}

#endif
