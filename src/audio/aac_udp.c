#define _POSIX_C_SOURCE 200809L

#include "aac_udp.h"
#include "../rtmp/rtmp_bridge.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef ORBISCAST_HAS_VO_AACENC
#include <cmnMemory.h>
#include <voAAC.h>
#endif

#define AAC_FRAME_SAMPLES 1024
#define AAC_FRAME_BYTES (AAC_FRAME_SAMPLES * ORBISCAST_AUDIO_CHANNELS * 2)

static struct {
  int fd;
  int levels_fd;
  int running;
  pthread_t thread;
  pthread_mutex_t enc_lock;
  uint8_t pcm_accum[AAC_FRAME_BYTES];
  size_t accum_len;
#ifdef ORBISCAST_HAS_VO_AACENC
  VO_AUDIO_CODECAPI api;
  VO_HANDLE handle;
  VO_MEM_OPERATOR memop; /* the encoder keeps a pointer to it until Uninit */
  int enc_ready;
#endif
} audio_srv = {
    .fd = -1,
    .levels_fd = -1,
    .enc_lock = PTHREAD_MUTEX_INITIALIZER,
};

static void enc_ensure_locked(void) {
#ifdef ORBISCAST_HAS_VO_AACENC
  if (audio_srv.enc_ready) {
    return;
  }
  VO_CODEC_INIT_USERDATA user_data;
  memset(&audio_srv.api, 0, sizeof(audio_srv.api));
  memset(&user_data, 0, sizeof(user_data));

  voGetAACEncAPI(&audio_srv.api);
  audio_srv.memop.Alloc = cmnMemAlloc;
  audio_srv.memop.Copy = cmnMemCopy;
  audio_srv.memop.Free = cmnMemFree;
  audio_srv.memop.Set = cmnMemSet;
  audio_srv.memop.Check = cmnMemCheck;
  user_data.memflag = VO_IMF_USERMEMOPERATOR;
  user_data.memData = &audio_srv.memop;

  if (audio_srv.api.Init(&audio_srv.handle, VO_AUDIO_CodingAAC, &user_data) != VO_ERR_NONE) {
    return;
  }
  AACENC_PARAM params;
  memset(&params, 0, sizeof(params));
  params.sampleRate = ORBISCAST_AUDIO_RATE;
  params.bitRate = 128000;
  params.nChannels = ORBISCAST_AUDIO_CHANNELS;
  params.adtsUsed = 0;
  audio_srv.api.SetParam(audio_srv.handle, VO_PID_AAC_ENCPARAM, &params);
  audio_srv.enc_ready = 1;
#endif
}

static void feed_s16le_bytes(const uint8_t *pcm, size_t len) {
  if (!pcm || len == 0) {
    return;
  }
  pthread_mutex_lock(&audio_srv.enc_lock);
  if (!ps4_rtmp_bridge_is_active()) {
    audio_srv.accum_len = 0;
    pthread_mutex_unlock(&audio_srv.enc_lock);
    return;
  }
  enc_ensure_locked();
  size_t off = 0;
  while (off < len) {
    size_t take = AAC_FRAME_BYTES - audio_srv.accum_len;
    if (take > len - off) {
      take = len - off;
    }
    memcpy(audio_srv.pcm_accum + audio_srv.accum_len, pcm + off, take);
    audio_srv.accum_len += take;
    off += take;
    if (audio_srv.accum_len == AAC_FRAME_BYTES) {
      audio_srv.accum_len = 0;
#ifdef ORBISCAST_HAS_VO_AACENC
      if (audio_srv.enc_ready) {
        uint8_t aac_out[2048];
        VO_CODECBUFFER in_buf = {.Buffer = audio_srv.pcm_accum, .Length = AAC_FRAME_BYTES, .Time = 0};
        VO_CODECBUFFER out_buf = {.Buffer = aac_out, .Length = sizeof(aac_out), .Time = 0};
        VO_AUDIO_OUTPUTINFO out_info;
        memset(&out_info, 0, sizeof(out_info));
        audio_srv.api.SetInputData(audio_srv.handle, &in_buf);
        if (audio_srv.api.GetOutputData(audio_srv.handle, &out_buf, &out_info) == VO_ERR_NONE &&
            out_buf.Length > 0) {
          ps4_rtmp_bridge_feed_aac(aac_out, (size_t)out_buf.Length);
        }
      }
#endif
    }
  }
  pthread_mutex_unlock(&audio_srv.enc_lock);
}

void orbiscast_audio_feed_f32le(const void *pcm_f32, size_t len) {
  if (!pcm_f32 || len < 4 || !ps4_rtmp_bridge_is_active()) {
    return;
  }
  const float *src = (const float *)pcm_f32;
  size_t total = len / sizeof(float);
  int16_t conv[1024];
  size_t pos = 0;
  while (pos < total) {
    size_t n = total - pos;
    if (n > 1024) {
      n = 1024;
    }
    for (size_t i = 0; i < n; i++) {
      float v = src[pos + i];
      if (v > 1.0f) v = 1.0f;
      if (v < -1.0f) v = -1.0f;
      conv[i] = (int16_t)(v * 32767.0f);
    }
    feed_s16le_bytes((const uint8_t *)conv, n * sizeof(int16_t));
    pos += n;
  }
}

static struct {
  pthread_mutex_t lock;
  uint16_t last[2][3]; /* two packets, so that a reader at 10 Hz misses no peak */
  uint64_t at_ms;
} levels = {.lock = PTHREAD_MUTEX_INITIALIZER};

static uint64_t levels_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void read_levels(int fd) {
  uint16_t pkt[4];
  if (recv(fd, pkt, sizeof(pkt), 0) != (ssize_t)sizeof(levels.last[0])) return;
  pthread_mutex_lock(&levels.lock);
  memcpy(levels.last[0], levels.last[1], sizeof(levels.last[0]));
  memcpy(levels.last[1], pkt, sizeof(levels.last[1]));
  levels.at_ms = levels_now_ms();
  pthread_mutex_unlock(&levels.lock);
}

int orbiscast_audio_levels(uint16_t out[3]) {
  pthread_mutex_lock(&levels.lock);
  int fresh = levels.at_ms != 0 && levels_now_ms() - levels.at_ms < 1000u;
  for (int i = 0; i < 3; i++) {
    out[i] = levels.last[0][i] > levels.last[1][i] ? levels.last[0][i] : levels.last[1][i];
  }
  pthread_mutex_unlock(&levels.lock);
  return fresh;
}

static void *audio_udp_loop(void *arg) {
  (void)arg;
  uint8_t pkt[4096];
  while (audio_srv.running) {
    struct pollfd p[2] = {{.fd = audio_srv.fd, .events = POLLIN}, {.fd = audio_srv.levels_fd, .events = POLLIN}};
    if (poll(p, 2, 250) <= 0) continue;
    if (p[1].revents & POLLIN) read_levels(audio_srv.levels_fd);
    if (!(p[0].revents & POLLIN)) continue;
    ssize_t n = recv(audio_srv.fd, pkt, sizeof(pkt), 0);
    if (n <= 0) {
      continue;
    }
    feed_s16le_bytes(pkt, (size_t)n);
  }
  return NULL;
}

int orbiscast_audio_udp_start(uint16_t port) {
  if (audio_srv.running) {
    return 0;
  }
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) {
    return -1;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct timeval tv = {.tv_sec = 0, .tv_usec = 250000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }
  /* The meters are optional: without this socket, sound still works. */
  int levels_fd = socket(AF_INET, SOCK_DGRAM, 0);
  addr.sin_port = htons((uint16_t)(port + 1));
  if (levels_fd >= 0 && bind(levels_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(levels_fd);
    levels_fd = -1;
  }
  audio_srv.fd = fd;
  audio_srv.levels_fd = levels_fd;
  audio_srv.running = 1;
  if (pthread_create(&audio_srv.thread, NULL, audio_udp_loop, NULL) != 0) {
    audio_srv.running = 0;
    close(fd);
    audio_srv.fd = -1;
    if (levels_fd >= 0) close(levels_fd);
    audio_srv.levels_fd = -1;
    return -1;
  }
  return 0;
}

void orbiscast_audio_udp_stop(void) {
  if (audio_srv.running) {
    audio_srv.running = 0;
    pthread_join(audio_srv.thread, NULL);
    if (audio_srv.fd >= 0) {
      close(audio_srv.fd);
      audio_srv.fd = -1;
    }
    if (audio_srv.levels_fd >= 0) {
      close(audio_srv.levels_fd);
      audio_srv.levels_fd = -1;
    }
  }
  pthread_mutex_lock(&audio_srv.enc_lock);
  audio_srv.accum_len = 0;
#ifdef ORBISCAST_HAS_VO_AACENC
  if (audio_srv.enc_ready) {
    audio_srv.api.Uninit(audio_srv.handle);
    audio_srv.handle = NULL;
    audio_srv.enc_ready = 0;
  }
#endif
  pthread_mutex_unlock(&audio_srv.enc_lock);
}
