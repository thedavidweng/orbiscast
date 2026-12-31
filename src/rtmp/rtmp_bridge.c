#define _POSIX_C_SOURCE 200809L

#include "rtmp_bridge.h"
#include "rtmp_client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define RTMP_MAX_RECONNECTS 5
#define AAC_FRAME_SAMPLES 1024
#define ORBISCAST_CFG ORBISCAST_DIR "/rtmp.cfg"
#define ORBISCAST_STATE ORBISCAST_DIR "/streaming"
#define ORBISCAST_PLUGIN_STATE "/data/GoldHEN/orbiscast_streaming"
#ifndef ORBISCAST_PLUGIN_MIC
#define ORBISCAST_PLUGIN_MIC "/data/GoldHEN/orbiscast_mic"
#endif

#ifdef ORBISCAST_PS4_NOTIFY
typedef struct {
  char pad[45];
  char message[3075];
} oc_notify_req_t;
extern int sceKernelSendNotificationRequest(int, oc_notify_req_t *, size_t, int);
#endif

void ps4_rtmp_bridge_notify(const char *msg) {
  if (!msg || !msg[0]) {
    return;
  }
#ifdef ORBISCAST_PS4_NOTIFY
  oc_notify_req_t req;
  memset(&req, 0, sizeof(req));
  snprintf(req.message, sizeof(req.message), "%s", msg);
  (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
#endif
}

size_t ps4_rtmp_bridge_format_ready(char *out, size_t cap, int port, int default_port) {
  if (!out || cap == 0) {
    return 0;
  }
  int n;
  if (port > 0 && default_port > 0 && port != default_port) {
    n = snprintf(out,
                 cap,
                 "OrbisCast is ready on port %d (%d busy). Hold L1+R1+Touchpad in a game for the quick menu.",
                 port,
                 default_port);
  } else {
    n = snprintf(out, cap, "OrbisCast is ready. Hold L1+R1+Touchpad in a game for the quick menu.");
  }
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return (size_t)n >= cap ? cap - 1 : (size_t)n;
}

size_t ps4_rtmp_bridge_format_startup_error(char *out,
                                            size_t cap,
                                            oc_startup_err_t kind,
                                            uint32_t fw_version,
                                            int rc,
                                            int port_start,
                                            int port_end) {
  if (!out || cap == 0) {
    return 0;
  }
  int n = 0;
  switch (kind) {
    case OC_START_ERR_LAYOUT:
      if (fw_version != 0) {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start on FW %x.%02x: kernel layout not matched. Check /data/pbs/ps4/problems.txt.",
                     (unsigned)((fw_version >> 24) & 0xffu),
                     (unsigned)((fw_version >> 16) & 0xffu));
      } else {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start: kernel layout unavailable. Check /data/pbs/ps4/problems.txt.");
      }
      break;
    case OC_START_ERR_OWNERSHIP:
      n = snprintf(out,
                   cap,
                   "OrbisCast couldn't start: previous capture session is still open. Reboot and try again.");
      break;
    case OC_START_ERR_INIT:
      if (rc != 0 && rc != -1) {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start: capture init failed (0x%08x). Check /data/pbs/ps4/problems.txt.",
                     (unsigned)rc);
      } else {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start: capture init failed. Check /data/pbs/ps4/problems.txt.");
      }
      break;
    case OC_START_ERR_OPEN:
      if ((uint32_t)rc == 0x80a70008u) {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start: Remote Play is active. Disconnect Remote Play and try again.");
      } else if (rc != 0 && rc != -1) {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start: video capture failed (0x%08x). Check /data/pbs/ps4/problems.txt.",
                     (unsigned)rc);
      } else {
        n = snprintf(out,
                     cap,
                     "OrbisCast couldn't start: video capture failed. Check /data/pbs/ps4/problems.txt.");
      }
      break;
    case OC_START_ERR_HTTP:
      n = snprintf(out,
                   cap,
                   "OrbisCast couldn't start: ports %d-%d are busy. Close other services and try again.",
                   port_start,
                   port_end);
      break;
    case OC_START_ERR_GENERIC:
    default:
      n = snprintf(out,
                   cap,
                   "OrbisCast couldn't start: capture failed to initialize. Check /data/pbs/ps4/problems.txt.");
      break;
  }
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  return (size_t)n >= cap ? cap - 1 : (size_t)n;
}

void ps4_rtmp_bridge_notify_ready(int port, int default_port) {
  char msg[192];
  if (ps4_rtmp_bridge_format_ready(msg, sizeof(msg), port, default_port) > 0) {
    ps4_rtmp_bridge_notify(msg);
  }
}

void ps4_rtmp_bridge_notify_startup_error(oc_startup_err_t kind,
                                          uint32_t fw_version,
                                          int rc,
                                          int port_start,
                                          int port_end) {
  char msg[192];
  if (ps4_rtmp_bridge_format_startup_error(msg, sizeof(msg), kind, fw_version, rc, port_start, port_end) > 0) {
    ps4_rtmp_bridge_notify(msg);
  }
}

typedef struct {
  uint8_t *data;
  size_t len;
  size_t cap;
  uint32_t ts_ms;
  int is_audio;
  int is_key;
} rtmp_slot_t;

static struct {
  pthread_mutex_t lock;
  pthread_cond_t cond;
  pthread_t thread;
  int thread_valid; /* not joined yet, even if the broadcast is over */
  int active;
  int stopping;
  int connected;
  int standby;
  int width;
  int height;
  int fps;
  int audio_rate;
  int audio_channels;
  char url[PS4_RTMP_MAX_URL];
  char saved_url[PS4_RTMP_MAX_URL];
  int config_loaded;
  char store_error[96]; /* last failure to store an address or the settings, reported by /rtmp/status */
  rtmp_slot_t ring[PS4_RTMP_RING_SLOTS];
  size_t head;
  size_t tail;
  size_t count;
  size_t ring_bytes;
  int video_bitrate_kbps;
  uint64_t win_anchor_ms;
  uint64_t win_cur_bytes;
  uint64_t win_prev_bytes;
  uint64_t frames_sent;
  uint64_t audio_sent;
  uint64_t frames_dropped;
  uint64_t bytes_sent;
  uint64_t started_ms;
  uint32_t reconnects;
  int last_error;
  int wait_keyframe;
  uint64_t media_origin_us;
  uint32_t last_pts90k;
  uint64_t video_us;
  uint64_t audio_us;
  uint8_t sps[PS4_MAX_SPS_LEN];
  size_t sps_len;
  uint8_t pps[PS4_MAX_PPS_LEN];
  size_t pps_len;
} bridge = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER,
};

int ps4_rtmp_ring_video_full(size_t count, size_t ring_bytes, size_t len) {
  return count >= PS4_RTMP_RING_SLOTS - PS4_RTMP_RING_AUDIO_RESERVE ||
         len > PS4_RTMP_RING_MAX_BYTES ||
         ring_bytes > PS4_RTMP_RING_MAX_BYTES - len;
}

int ps4_rtmp_ring_audio_full(size_t count) {
  return count >= PS4_RTMP_RING_SLOTS;
}

void ps4_rtmp_bridge_set_bitrate_kbps(int kbps) {
  pthread_mutex_lock(&bridge.lock);
  bridge.video_bitrate_kbps = kbps > 0 ? kbps : 0;
  pthread_mutex_unlock(&bridge.lock);
}

static uint64_t mono_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static uint64_t mono_ms(void) {
  return mono_us() / 1000u;
}

/* Source steps keep frames evenly spaced, but they drift from real time, stop while capture reopens and start over
 * afterwards. A small error is worked off slowly; a large one jumps to the wall clock. */
uint64_t ps4_rtmp_media_time(uint64_t last_us, int64_t step_us, uint64_t now_us) {
  const int64_t resync_us = 100000;
  int64_t next = (int64_t)last_us + step_us;
  int64_t error = (int64_t)now_us - next;
  if (step_us <= 0 || error > resync_us || error < -resync_us) {
    next = (int64_t)now_us;
  } else {
    next += error / 64;
  }
  int64_t earliest = (int64_t)last_us + 1000;
  return (uint64_t)(next > earliest ? next : earliest);
}

static int read_url_file(const char *path, char *out, size_t cap) {
  FILE *f = fopen(path, "r");
  if (!f) {
    return -1;
  }
  int ok = fgets(out, (int)cap, f) != NULL;
  fclose(f);
  if (!ok) {
    return -1;
  }
  out[strcspn(out, "\r\n")] = '\0';
  ps4_rtmp_url_t parsed;
  return ps4_rtmp_parse_url(out, &parsed) == 0 ? 0 : -1;
}

/* Returns NULL, or the name of the call that failed with errno set. */
static const char *write_to(const char *file, const char *data, size_t len) {
  int fd = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    return "open";
  }
  errno = 0;
  if (write(fd, data, len) != (ssize_t)len) {
    int saved = errno;
    close(fd);
    errno = saved;
    return "write";
  }
  return close(fd) == 0 ? NULL : "close";
}

/* Call with bridge.lock held. Renamed into place so a crash can't leave half a file, or written directly
 * when that fails. If both fail the file is removed: outdated contents would stream to the wrong account. */
static int store_file(const char *path, const char *data, size_t len) {
  char tmp[128];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  mkdir(ORBISCAST_DIR, 0700);
  const char *step = write_to(tmp, data, len);
  if (!step && rename(tmp, path) != 0) {
    step = "rename";
  }
  if (!step) {
    return 0;
  }
  int err = errno;
  unlink(tmp);
  const char *direct = write_to(path, data, len);
  int direct_err = direct ? errno : 0;
  snprintf(bridge.store_error,
           sizeof(bridge.store_error),
           "%s: %s %d, direct %s %d",
           strrchr(path, '/') + 1,
           step,
           err,
           direct ? direct : "ok",
           direct_err);
  if (direct) {
    unlink(path);
  }
  return direct ? -1 : 0;
}

static int write_url_file(const char *path, const char *url) {
  char line[PS4_RTMP_MAX_URL + 1];
  int n = snprintf(line, sizeof(line), "%s\n", url);
  return store_file(path, line, (size_t)n);
}

int ps4_rtmp_bridge_store_settings(const char *json, size_t len) {
  pthread_mutex_lock(&bridge.lock);
  int rc = store_file(ORBISCAST_DIR "/settings.json", json, len);
  pthread_mutex_unlock(&bridge.lock);
  return rc;
}

static void load_saved_config_locked(void) {
  if (bridge.config_loaded) {
    return;
  }
  bridge.config_loaded = 1;
  char line[PS4_RTMP_MAX_URL];
  if (read_url_file(ORBISCAST_CFG, line, sizeof(line)) == 0) {
    snprintf(bridge.saved_url, sizeof(bridge.saved_url), "%s", line);
  }
}

static void write_marker_file(const char *path, int on, mode_t mode) {
  if (on) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd >= 0) {
      ssize_t r = write(fd, "1\n", 2);
      (void)r;
      close(fd);
      (void)chmod(path, mode);
    }
  } else {
    unlink(path);
  }
}

#ifdef PBS_PS4
static int read_mic(void) {
  int percent = 0;
  FILE *f = fopen(ORBISCAST_PLUGIN_MIC, "r");
  if (!f) return 0;
  if (fscanf(f, "%d", &percent) != 1 || percent < 0 || percent > 1600) percent = 0;
  fclose(f);
  return percent;
}
#endif

int ps4_rtmp_bridge_set_mic(int percent) {
  if (percent < 0 || percent > 1600) return -1;
  if (percent == 0) return unlink(ORBISCAST_PLUGIN_MIC) == 0 || errno == ENOENT ? 0 : -1;
  /* Renamed into place: the plugin may read it at any moment. */
  const char *tmp = ORBISCAST_PLUGIN_MIC ".tmp";
  FILE *f = fopen(tmp, "w");
  if (!f) return -1;
  int ok = fprintf(f, "%d\n", percent) > 0;
  if (fclose(f) != 0) ok = 0;
  if (ok && chmod(tmp, 0644) == 0 && rename(tmp, ORBISCAST_PLUGIN_MIC) == 0) return 0;
  unlink(tmp);
  return -1;
}

static void write_state_marker(int on) {
  mkdir(ORBISCAST_DIR, 0700);
  write_marker_file(ORBISCAST_STATE, on, 0600);
  /* Retail game sandboxes can read /data/GoldHEN/ but not 0700 /data/orbiscast/. */
  write_marker_file(ORBISCAST_PLUGIN_STATE, on, 0644);
}

int ps4_rtmp_bridge_set_config(const char *url) {
  ps4_rtmp_url_t parsed;
  if (!url || ps4_rtmp_parse_url(url, &parsed) != 0) {
    return -1;
  }
  pthread_mutex_lock(&bridge.lock);
  snprintf(bridge.saved_url, sizeof(bridge.saved_url), "%s", url);
  bridge.config_loaded = 1;
  int stored = write_url_file(ORBISCAST_CFG, url) == 0;
  pthread_mutex_unlock(&bridge.lock);
  if (!stored) {
    ps4_rtmp_bridge_notify("OrbisCast · Couldn't save the stream address. Set it again after you restart the console.");
  }
  return 0;
}

/* Each signed-in service keeps its own stream address, so switching needs no new sign-in. */
static const char *account_file(const char *service) {
  if (service && strcmp(service, "Twitch") == 0) {
    return ORBISCAST_DIR "/rtmp-twitch.cfg";
  }
  if (service && strcmp(service, "YouTube") == 0) {
    return ORBISCAST_DIR "/rtmp-youtube.cfg";
  }
  return NULL;
}

int ps4_rtmp_bridge_save_account(const char *service, const char *url) {
  const char *path = account_file(service);
  ps4_rtmp_url_t parsed;
  if (!path || !url || ps4_rtmp_parse_url(url, &parsed) != 0) {
    return -1;
  }
  pthread_mutex_lock(&bridge.lock);
  (void)write_url_file(path, url);
  pthread_mutex_unlock(&bridge.lock);
  return ps4_rtmp_bridge_set_config(url);
}

int ps4_rtmp_bridge_select_account(const char *service) {
  const char *path = account_file(service);
  char url[PS4_RTMP_MAX_URL];
  if (!path || read_url_file(path, url, sizeof(url)) != 0) {
    return -1;
  }
  return ps4_rtmp_bridge_set_config(url);
}

int ps4_rtmp_bridge_forget_account(const char *service) {
  const char *path = account_file(service);
  if (!path) {
    return -1;
  }
  return unlink(path) == 0 || access(path, F_OK) != 0 ? 0 : -1;
}

int ps4_rtmp_bridge_keep_account(const char *service) {
  const char *path = account_file(service);
  if (!path) {
    return -1;
  }
  if (access(path, F_OK) == 0) {
    return 0;
  }
  pthread_mutex_lock(&bridge.lock);
  load_saved_config_locked();
  int rc = bridge.saved_url[0] ? write_url_file(path, bridge.saved_url) : 0;
  pthread_mutex_unlock(&bridge.lock);
  return rc;
}

int ps4_rtmp_bridge_has_config(void) {
  pthread_mutex_lock(&bridge.lock);
  load_saved_config_locked();
  int ok = bridge.saved_url[0] != '\0';
  pthread_mutex_unlock(&bridge.lock);
  return ok;
}

static size_t strip_start_code(const uint8_t *src, size_t len, uint8_t *dst, size_t cap) {
  if (!src || len == 0) {
    return 0;
  }
  size_t off = 0;
  if (len >= 4 && src[0] == 0 && src[1] == 0 && src[2] == 0 && src[3] == 1) {
    off = 4;
  } else if (len >= 3 && src[0] == 0 && src[1] == 0 && src[2] == 1) {
    off = 3;
  }
  size_t n = len - off;
  if (n == 0 || n > cap) {
    return 0;
  }
  memcpy(dst, src + off, n);
  return n;
}

void ps4_rtmp_bridge_set_sps_pps(const uint8_t *sps, size_t sps_len, const uint8_t *pps, size_t pps_len) {
  pthread_mutex_lock(&bridge.lock);
  bridge.sps_len = strip_start_code(sps, sps_len, bridge.sps, sizeof(bridge.sps));
  bridge.pps_len = strip_start_code(pps, pps_len, bridge.pps, sizeof(bridge.pps));
  pthread_mutex_unlock(&bridge.lock);
}

static int sleep_interruptible_ms(int ms) {
  int steps = ms / 100;
  for (int i = 0; i < steps; i++) {
    pthread_mutex_lock(&bridge.lock);
    int stop = bridge.stopping;
    pthread_mutex_unlock(&bridge.lock);
    if (stop) {
      return 1;
    }
    struct timespec ts = {.tv_sec = 0, .tv_nsec = 100000000L};
    nanosleep(&ts, NULL);
  }
  return 0;
}

static void *rtmp_worker_main(void *arg) {
  (void)arg;
  char url[PS4_RTMP_MAX_URL];
  int width, height, fps, audio_rate, audio_channels, video_bitrate_kbps;
  pthread_mutex_lock(&bridge.lock);
  memcpy(url, bridge.url, sizeof(url));
  width = bridge.width;
  height = bridge.height;
  fps = bridge.fps;
  audio_rate = bridge.audio_rate;
  audio_channels = bridge.audio_channels;
  video_bitrate_kbps = bridge.video_bitrate_kbps;
  pthread_mutex_unlock(&bridge.lock);

  ps4_rtmp_url_t live_target;
  int has_live_host = ps4_rtmp_parse_url(url, &live_target) == 0;
  uint8_t *local_buf = NULL;
  size_t local_cap = 0;
  int attempts = 0;

  while (attempts <= RTMP_MAX_RECONNECTS) {
    ps4_rtmp_t client;
    if (ps4_rtmp_connect(&client, url, width, height, fps, audio_rate, audio_channels, video_bitrate_kbps) != 0) {
      pthread_mutex_lock(&bridge.lock);
      bridge.last_error = -1;
      bridge.connected = 0;
      int stop = bridge.stopping;
      pthread_mutex_unlock(&bridge.lock);
      if (stop || attempts >= RTMP_MAX_RECONNECTS) {
        break;
      }
      attempts++;
      pthread_mutex_lock(&bridge.lock);
      bridge.reconnects++;
      pthread_mutex_unlock(&bridge.lock);
      ps4_rtmp_bridge_notify("OrbisCast · Connection lost. Reconnecting…");
      if (sleep_interruptible_ms(2000 * attempts)) {
        break;
      }
      continue;
    }

    pthread_mutex_lock(&bridge.lock);
    if (bridge.sps_len >= 4 && bridge.pps_len > 0) {
      memcpy(client.h264.sps, bridge.sps, bridge.sps_len);
      client.h264.sps_len = bridge.sps_len;
      memcpy(client.h264.pps, bridge.pps, bridge.pps_len);
      client.h264.pps_len = bridge.pps_len;
      client.h264.config_dirty = 1;
    }
    bridge.connected = 1;
    bridge.last_error = 0;
    bridge.wait_keyframe = 1;
    if (bridge.started_ms == 0) {
      bridge.started_ms = mono_ms();
    }
    pthread_mutex_unlock(&bridge.lock);

    char live_msg[512];
    if (has_live_host) {
      snprintf(live_msg, sizeof(live_msg), "OrbisCast · Live on %s", live_target.host);
    } else {
      snprintf(live_msg, sizeof(live_msg), "OrbisCast · Live");
    }
    ps4_rtmp_bridge_notify(live_msg);

    int send_failed = 0;
    for (;;) {
      pthread_mutex_lock(&bridge.lock);
      while (bridge.count == 0 && !bridge.stopping) {
        pthread_cond_wait(&bridge.cond, &bridge.lock);
      }
      if (bridge.stopping) {
        pthread_mutex_unlock(&bridge.lock);
        break;
      }
      rtmp_slot_t *slot = &bridge.ring[bridge.tail];
      size_t len = slot->len;
      uint32_t ts_ms = slot->ts_ms;
      int is_audio = slot->is_audio;
      if (len > local_cap) {
        uint8_t *nb = (uint8_t *)realloc(local_buf, len);
        if (!nb) {
          bridge.tail = (bridge.tail + 1) % PS4_RTMP_RING_SLOTS;
          bridge.count--;
          bridge.ring_bytes -= len;
          bridge.frames_dropped++;
          pthread_mutex_unlock(&bridge.lock);
          continue;
        }
        local_buf = nb;
        local_cap = len;
      }
      memcpy(local_buf, slot->data, len);
      bridge.tail = (bridge.tail + 1) % PS4_RTMP_RING_SLOTS;
      bridge.count--;
      bridge.ring_bytes -= len;
      pthread_mutex_unlock(&bridge.lock);

      int rc = is_audio ? ps4_rtmp_send_aac(&client, local_buf, len, ts_ms)
                        : ps4_rtmp_send_h264_annexb(&client, local_buf, len, ts_ms);
      if (rc != 0) {
        pthread_mutex_lock(&bridge.lock);
        bridge.last_error = -2;
        bridge.connected = 0;
        pthread_mutex_unlock(&bridge.lock);
        send_failed = 1;
        break;
      }

      pthread_mutex_lock(&bridge.lock);
      if (is_audio) {
        bridge.audio_sent++;
      } else {
        bridge.frames_sent++;
      }
      bridge.bytes_sent += len;
      uint64_t now_ms = mono_ms();
      if (bridge.win_anchor_ms == 0) {
        bridge.win_anchor_ms = now_ms;
      }
      while (now_ms - bridge.win_anchor_ms >= 2000u) {
        bridge.win_prev_bytes = bridge.win_cur_bytes;
        bridge.win_cur_bytes = 0;
        bridge.win_anchor_ms += 2000u;
      }
      bridge.win_cur_bytes += len;
      pthread_mutex_unlock(&bridge.lock);
    }

    ps4_rtmp_close(&client);
    if (!send_failed) {
      break;
    }
    attempts++;
    if (attempts > RTMP_MAX_RECONNECTS) {
      break;
    }
    pthread_mutex_lock(&bridge.lock);
    bridge.reconnects++;
    bridge.head = 0;
    bridge.tail = 0;
    bridge.count = 0;
    bridge.ring_bytes = 0;
    bridge.win_anchor_ms = 0;
    bridge.win_cur_bytes = 0;
    bridge.win_prev_bytes = 0;
    bridge.wait_keyframe = 1;
    pthread_mutex_unlock(&bridge.lock);
    ps4_rtmp_bridge_notify("OrbisCast · Connection lost. Reconnecting…");
    if (sleep_interruptible_ms(2000 * attempts)) {
      break;
    }
  }

  free(local_buf);
  write_state_marker(0);

  pthread_mutex_lock(&bridge.lock);
  int was_err = (!bridge.stopping && bridge.last_error != 0);
  uint64_t started_ms = bridge.started_ms;
  bridge.connected = 0;
  bridge.active = 0;
  bridge.started_ms = 0;
  pthread_mutex_unlock(&bridge.lock);
  if (was_err) {
    ps4_rtmp_bridge_notify("OrbisCast · Couldn't reach the server. Check the network or stream key.");
  } else {
    uint64_t uptime_s = started_ms ? (mono_ms() - started_ms) / 1000u : 0;
    char stopped_msg[96];
    snprintf(stopped_msg,
             sizeof(stopped_msg),
             "OrbisCast · Broadcast ended after %llu:%02llu:%02llu",
             (unsigned long long)(uptime_s / 3600u),
             (unsigned long long)((uptime_s / 60u) % 60u),
             (unsigned long long)(uptime_s % 60u));
    ps4_rtmp_bridge_notify(stopped_msg);
  }
  return NULL;
}

int ps4_rtmp_bridge_start(const char *url, int width, int height, int fps, int audio_rate, int audio_channels) {
  char target[PS4_RTMP_MAX_URL];
  if (url && url[0] != '\0') {
    ps4_rtmp_url_t parsed;
    if (ps4_rtmp_parse_url(url, &parsed) != 0) {
      return -1;
    }
    snprintf(target, sizeof(target), "%s", url);
  } else {
    pthread_mutex_lock(&bridge.lock);
    load_saved_config_locked();
    snprintf(target, sizeof(target), "%s", bridge.saved_url);
    pthread_mutex_unlock(&bridge.lock);
    if (target[0] == '\0') {
      return -1;
    }
  }

  ps4_rtmp_bridge_stop();

  pthread_mutex_lock(&bridge.lock);
  if (bridge.standby || bridge.active) {
    pthread_mutex_unlock(&bridge.lock);
    return -1;
  }
  snprintf(bridge.url, sizeof(bridge.url), "%s", target);
  bridge.width = width > 0 ? width : 1280;
  bridge.height = height > 0 ? height : 720;
  bridge.fps = fps > 0 ? fps : 60;
  bridge.audio_rate = audio_rate;
  bridge.audio_channels = audio_channels;
  bridge.head = 0;
  bridge.tail = 0;
  bridge.count = 0;
  bridge.ring_bytes = 0;
  bridge.win_anchor_ms = 0;
  bridge.win_cur_bytes = 0;
  bridge.win_prev_bytes = 0;
  bridge.frames_sent = 0;
  bridge.audio_sent = 0;
  bridge.frames_dropped = 0;
  bridge.bytes_sent = 0;
  bridge.started_ms = 0;
  bridge.reconnects = 0;
  bridge.last_error = 0;
  bridge.stopping = 0;
  bridge.connected = 0;
  bridge.wait_keyframe = 1;
  bridge.media_origin_us = 0;
  bridge.video_us = 0;
  bridge.audio_us = 0;
  bridge.active = 1;
  write_state_marker(1);
  /* A broadcast that ended on its own is still announcing that. */
  if (bridge.thread_valid) pthread_join(bridge.thread, NULL);
  int rc = pthread_create(&bridge.thread, NULL, rtmp_worker_main, NULL);
  bridge.thread_valid = rc == 0;
  if (rc != 0) {
    bridge.active = 0;
    write_state_marker(0);
    pthread_mutex_unlock(&bridge.lock);
    return -1;
  }
  pthread_mutex_unlock(&bridge.lock);
  return 0;
}

void ps4_rtmp_bridge_stop(void) {
  pthread_mutex_lock(&bridge.lock);
  if (!bridge.thread_valid) {
    pthread_mutex_unlock(&bridge.lock);
    return;
  }
  bridge.thread_valid = 0;
  bridge.stopping = 1;
  pthread_cond_broadcast(&bridge.cond);
  pthread_t th = bridge.thread;
  pthread_mutex_unlock(&bridge.lock);
  pthread_join(th, NULL);
}

/* Call only after the acceptor and request workers have been joined, so no
 * request can queue another frame. Not part of stop(): a new broadcast can
 * start while an earlier stop is still joining the old worker. */
void ps4_rtmp_bridge_release_ring(void) {
  pthread_mutex_lock(&bridge.lock);
  for (int i = 0; i < PS4_RTMP_RING_SLOTS; i++) {
    free(bridge.ring[i].data);
    bridge.ring[i].data = NULL;
    bridge.ring[i].len = 0;
    bridge.ring[i].cap = 0;
  }
  bridge.head = 0;
  bridge.tail = 0;
  bridge.count = 0;
  bridge.ring_bytes = 0;
  pthread_mutex_unlock(&bridge.lock);
}


static void enqueue_locked(const uint8_t *data, size_t len, uint32_t ts_ms, int is_audio, int is_key) {
  rtmp_slot_t *slot = &bridge.ring[bridge.head];
  if (len > slot->cap) {
    uint8_t *nb = (uint8_t *)realloc(slot->data, len);
    if (!nb) {
      bridge.frames_dropped++;
      return;
    }
    slot->data = nb;
    slot->cap = len;
  }
  memcpy(slot->data, data, len);
  slot->len = len;
  slot->ts_ms = ts_ms;
  slot->is_audio = is_audio;
  slot->is_key = is_key;
  bridge.head = (bridge.head + 1) % PS4_RTMP_RING_SLOTS;
  bridge.count++;
  bridge.ring_bytes += len;
  pthread_cond_signal(&bridge.cond);
}

void ps4_rtmp_bridge_feed_video(const uint8_t *annexb, size_t len, uint32_t pts90k, int is_key) {
  if (!annexb || len == 0) {
    return;
  }
  pthread_mutex_lock(&bridge.lock);
  if (!bridge.active || bridge.stopping) {
    pthread_mutex_unlock(&bridge.lock);
    return;
  }
  if (bridge.wait_keyframe) {
    if (!is_key) {
      bridge.frames_dropped++;
      pthread_mutex_unlock(&bridge.lock);
      return;
    }
    bridge.wait_keyframe = 0;
  }
  if (ps4_rtmp_ring_video_full(bridge.count, bridge.ring_bytes, len)) {
    bridge.frames_dropped++;
    bridge.wait_keyframe = 1;
    pthread_mutex_unlock(&bridge.lock);
    return;
  }
  uint64_t now_us = mono_us();
  if (bridge.media_origin_us == 0) {
    bridge.media_origin_us = now_us;
  } else {
    int64_t step_us = (int64_t)(int32_t)(pts90k - bridge.last_pts90k) * 100 / 9;
    bridge.video_us = ps4_rtmp_media_time(bridge.video_us, step_us, now_us - bridge.media_origin_us);
  }
  bridge.last_pts90k = pts90k;
  enqueue_locked(annexb, len, (uint32_t)(bridge.video_us / 1000u), 0, is_key);
  pthread_mutex_unlock(&bridge.lock);
}

void ps4_rtmp_bridge_feed_aac(const uint8_t *aac_raw, size_t len) {
  if (!aac_raw || len == 0) {
    return;
  }
  pthread_mutex_lock(&bridge.lock);
  if (!bridge.active || bridge.stopping || !bridge.connected || bridge.audio_rate <= 0) {
    pthread_mutex_unlock(&bridge.lock);
    return;
  }
  if (bridge.media_origin_us == 0) {
    pthread_mutex_unlock(&bridge.lock);
    return;
  }
  /* A dropped frame still takes its time. */
  int64_t step_us = (int64_t)AAC_FRAME_SAMPLES * 1000000 / bridge.audio_rate;
  bridge.audio_us = ps4_rtmp_media_time(bridge.audio_us, step_us, mono_us() - bridge.media_origin_us);
  if (ps4_rtmp_ring_audio_full(bridge.count)) {
    bridge.frames_dropped++;
    pthread_mutex_unlock(&bridge.lock);
    return;
  }
  enqueue_locked(aac_raw, len, (uint32_t)(bridge.audio_us / 1000u), 1, 0);
  pthread_mutex_unlock(&bridge.lock);
}

void ps4_rtmp_bridge_set_standby(int standby) {
  int next = standby ? 1 : 0;
  pthread_mutex_lock(&bridge.lock);
  int prev = bridge.standby;
  bridge.standby = next;
  pthread_mutex_unlock(&bridge.lock);
  if (next && !prev) {
    int was_live = ps4_rtmp_bridge_is_active();
    ps4_rtmp_bridge_stop();
    ps4_rtmp_bridge_notify(was_live
                               ? "OrbisCast · Remote Play connected, so your broadcast ended. Disconnect it to go live again."
                               : "OrbisCast · Paused while Remote Play is connected.");
  } else if (!next && prev) {
    ps4_rtmp_bridge_notify("OrbisCast · Remote Play disconnected. You can go live again.");
  }
}

int ps4_rtmp_bridge_is_standby(void) {
  pthread_mutex_lock(&bridge.lock);
  int v = bridge.standby;
  pthread_mutex_unlock(&bridge.lock);
  return v;
}

int ps4_rtmp_bridge_is_active(void) {
  pthread_mutex_lock(&bridge.lock);
  int v = bridge.active;
  pthread_mutex_unlock(&bridge.lock);
  return v;
}

static const char *infer_live_service(const char *host) {
  if (!host || !host[0]) {
    return "";
  }
  if (strstr(host, "twitch.tv") || strstr(host, "live-video.net")) {
    return "Twitch";
  }
  if (strstr(host, "youtube.com")) {
    return "YouTube";
  }
  if (strstr(host, "facebook.com")) {
    return "Facebook Live";
  }
  if (strstr(host, "restream.io")) {
    return "Restream";
  }
  if (strstr(host, "bilivideo.com") || strstr(host, "bilibili.com")) {
    return "Bilibili";
  }
  return "Custom RTMP";
}

static void json_escape_field(const char *src, char *dst, size_t cap) {
  size_t o = 0;
  for (size_t i = 0; src && src[i] && o + 2 < cap; i++) {
    unsigned char ch = (unsigned char)src[i];
    if (ch < 0x20u) {
      continue;
    }
    if (ch == '"' || ch == '\\') {
      if (o + 3 >= cap) {
        break;
      }
      dst[o++] = '\\';
    }
    dst[o++] = (char)ch;
  }
  dst[o] = '\0';
}

void ps4_rtmp_bridge_lan_ip(char *out, size_t cap) {
  if (!out || cap == 0) {
    return;
  }
  out[0] = '\0';
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) {
    return;
  }
  struct sockaddr_in dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_family = AF_INET;
  dst.sin_port = htons(53);
  /* UDP connect queries the kernel route table without transmitting any packet. */
  dst.sin_addr.s_addr = htonl(0xc0000201u);
  if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
    struct sockaddr_in local;
    socklen_t len = (socklen_t)sizeof(local);
    memset(&local, 0, sizeof(local));
    if (getsockname(fd, (struct sockaddr *)&local, &len) == 0 &&
        local.sin_family == AF_INET) {
      uint32_t ip = ntohl(local.sin_addr.s_addr);
      if (ip != 0u && (ip >> 24) != 127u) {
        if (!inet_ntop(AF_INET, &local.sin_addr, out, (socklen_t)cap)) {
          out[0] = '\0';
        }
      }
    }
  }
  close(fd);
}

#ifndef ORBISCAST_VERSION
#define ORBISCAST_VERSION "dev"
#endif
#ifndef ORBISCAST_BUILD
#define ORBISCAST_BUILD "dev"
#endif

size_t ps4_rtmp_bridge_status_json(char *out, size_t cap) {
  char lan_ip[INET_ADDRSTRLEN] = {0};
  ps4_rtmp_bridge_lan_ip(lan_ip, sizeof(lan_ip));
  pthread_mutex_lock(&bridge.lock);
  load_saved_config_locked();
  uint64_t now_ms = mono_ms();
  uint64_t uptime_ms = (bridge.connected && bridge.started_ms > 0) ? now_ms - bridge.started_ms : 0;
  uint64_t uptime_s = uptime_ms / 1000u;
  uint64_t kbps = 0;
  if (bridge.connected && uptime_ms > 0) {
    if (uptime_ms < 2000u) {
      kbps = (bridge.bytes_sent * 8u) / uptime_ms;
    } else {
      while (bridge.win_anchor_ms != 0 && now_ms - bridge.win_anchor_ms >= 2000u) {
        bridge.win_prev_bytes = bridge.win_cur_bytes;
        bridge.win_cur_bytes = 0;
        bridge.win_anchor_ms += 2000u;
      }
      uint64_t win_bytes = bridge.win_prev_bytes + bridge.win_cur_bytes;
      uint64_t span_ms = bridge.win_anchor_ms != 0 ? (now_ms - bridge.win_anchor_ms) + 2000u : 0;
      if (span_ms > uptime_ms) {
        span_ms = uptime_ms;
      }
      kbps = span_ms > 0 ? (win_bytes * 8u) / span_ms : 0;
    }
  }
  char live_host[192] = {0};
  const char *live_service = "";
  if (bridge.active && bridge.url[0]) {
    ps4_rtmp_url_t parsed;
    if (ps4_rtmp_parse_url(bridge.url, &parsed) == 0) {
      json_escape_field(parsed.host, live_host, sizeof(live_host));
      live_service = infer_live_service(parsed.host);
    }
  }
  /* Only the PS4 plugin can add the microphone; without this field the setting stays hidden. */
#ifdef PBS_PS4
  char mic[16];
  snprintf(mic, sizeof(mic), "\"mic\":%d,", read_mic());
#else
  const char *mic = "";
#endif
  char store_error[128] = "";
  if (bridge.store_error[0]) {
    snprintf(store_error, sizeof(store_error), "\"store_error\":\"%s\",", bridge.store_error);
  }
  int n = snprintf(out,
                   cap,
                   "{%s%s\"active\":%s,\"connected\":%s,\"configured\":%s,\"standby\":%s,"
                   "\"version\":\"%s\",\"build\":\"%s\",\"lan_ip\":\"%s\",\"live_host\":\"%s\",\"live_service\":\"%s\","
                   "\"uptime_s\":%llu,\"kbps\":%llu,\"target_kbps\":%d,\"reconnects\":%u,"
                   "\"frames_sent\":%llu,\"audio_sent\":%llu,"
                   "\"frames_dropped\":%llu,\"bytes_sent\":%llu,\"last_error\":%d}",
                   mic,
                   store_error,
                   bridge.active ? "true" : "false",
                   bridge.connected ? "true" : "false",
                   bridge.saved_url[0] != '\0' ? "true" : "false",
                   bridge.standby ? "true" : "false",
                   ORBISCAST_VERSION,
                   ORBISCAST_BUILD,
                   lan_ip,
                   live_host,
                   live_service,
                   (unsigned long long)uptime_s,
                   (unsigned long long)kbps,
                   bridge.video_bitrate_kbps,
                   (unsigned)bridge.reconnects,
                   (unsigned long long)bridge.frames_sent,
                   (unsigned long long)bridge.audio_sent,
                   (unsigned long long)bridge.frames_dropped,
                   (unsigned long long)bridge.bytes_sent,
                   bridge.last_error);
  pthread_mutex_unlock(&bridge.lock);
  if (n < 0) {
    return 0;
  }
  return (size_t)n >= cap ? cap - 1 : (size_t)n;
}
