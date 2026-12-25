/* SPDX-License-Identifier: GPL-3.0-only */
#include "capture.h"

#include "capture_quality.h"
#include "common/http/server.h"
#include "rtmp_bridge.h"

#include <arpa/inet.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>

#define PROCESS_NAME "orbiscast.elf"
#define DATA_DIR "/data/orbiscast"
#define LOG_PATH DATA_DIR "/ps5.log"
#define CAPTURE_CFG DATA_DIR "/capture.cfg"

#define PROFILE_720_AND_1080 3u
#define FRAME_CAP 0x200000u
#define NO_FRAME_MS 3000u
/* Killing a copy that holds the capture can hang capture until a console restart, so it gets time to close it. */
#define REPLACE_WAIT_MS 15000
#define FIRST_OPEN_LIMIT_MS 30000u
#define LOST_LIMIT_MS 60000u
#define REOPEN_FAST_MS 250
#define REOPEN_SLOW_MS 2000
#define AUDIO_RETRY_MS 2000

typedef struct {
  int height;
  int fps;
  int bitrate_kbps;
} quality_t;

typedef enum { CHANGE_NONE, CHANGE_HEIGHT, CHANGE_FPS, CHANGE_BITRATE } change_t;

static volatile sig_atomic_t terminated;
static FILE *log_file;
static uint32_t firmware;
static uint64_t last_capture_ms; /* a reopened capture may still deliver nothing */
static int loss_notified;

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static void sleep_ms(int ms) {
  usleep((useconds_t)ms * 1000u);
}

void capture_log(const char *fmt, ...) {
  char line[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);
  if (log_file) {
    fprintf(log_file, "%llu %s\n", (unsigned long long)now_ms(), line);
  }
}

static void on_terminate(int sig) {
  (void)sig;
  terminated = 1;
}

/* libkernel; the SDK has no header for these. */
int sceKernelOpenEventFlag(intptr_t *flag, const char *name);
int sceKernelPollEventFlag(intptr_t flag, uint64_t pattern, uint32_t mode, uint64_t *bits);

/* True once the console leaves its working state for rest mode or power off.
 * Sockets don't survive rest mode, so the payload ends instead of staying behind unreachable. */
static int entering_rest_mode(void) {
  enum { WAIT_OR = 2, NO_MATCHING_BIT = (int)0x80020010, WORKING = 1000, LEAVING = 0x200700 };
  static intptr_t info_flag, status_flag;
  static int state; /* 0 = not opened, 1 = opened, 2 = seen working, -1 = not readable */
  if (state == 0) {
    int opened = sceKernelOpenEventFlag(&info_flag, "SceSystemStateMgrInfo") == 0 &&
                 sceKernelOpenEventFlag(&status_flag, "SceSystemStateMgrStatus") == 0;
    state = opened ? 1 : -1;
    capture_log("rest mode detection %s", opened ? "on" : "unavailable");
  }
  uint64_t info = 0;
  uint64_t status = 0;
  if (state < 0 || sceKernelPollEventFlag(info_flag, ~(uint64_t)0, WAIT_OR, &info) != 0) {
    return 0;
  }
  int rc = sceKernelPollEventFlag(status_flag, ~(uint64_t)0, WAIT_OR, &status);
  if (rc == NO_MATCHING_BIT) {
    status = 0;
  } else if (rc != 0) {
    return 0;
  }
  int working = (info & 0xffffu) == WORKING && (status & LEAVING) == 0;
  if (working) {
    state = 2;
  }
  return state == 2 && !working;
}

static int should_quit(void) {
  static uint64_t next_check;
  if (!terminated && now_ms() >= next_check) {
    next_check = now_ms() + 200;
    if (entering_rest_mode()) {
      capture_log("the console enters rest mode");
      terminated = 1;
    }
  }
  return terminated;
}

/* Process records as HearBridge-PS5 (src/takeover.c) measured them on the console. */
static pid_t find_running_copy(void) {
  enum { PID_AT = 72, NAME_AT = 447, NAME_SIZE = 20 };
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t size = 0;
  if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0) {
    return -1;
  }
  size += size / 4;
  uint8_t *records = malloc(size);
  if (!records || sysctl(mib, 4, records, &size, NULL, 0) != 0) {
    free(records);
    return -1;
  }
  pid_t found = -1;
  for (size_t at = 0; at + NAME_AT + NAME_SIZE <= size;) {
    int length;
    pid_t pid;
    memcpy(&length, records + at, sizeof(length));
    if (length < NAME_AT + NAME_SIZE) {
      capture_log("unknown process record size %d", length);
      break;
    }
    memcpy(&pid, records + at + PID_AT, sizeof(pid));
    if (pid != getpid() && strncmp((const char *)records + at + NAME_AT, PROCESS_NAME, NAME_SIZE) == 0) {
      found = pid;
    }
    at += (size_t)length;
  }
  free(records);
  return found;
}

static int process_gone(pid_t pid, int wait_ms) {
  for (int waited = 0; waited < wait_ms; waited += 100) {
    if (kill(pid, 0) != 0 && errno == ESRCH) {
      return 1;
    }
    sleep_ms(100);
  }
  return 0;
}

static void replace_running_copy(void) {
  pid_t pid = find_running_copy();
  if (pid <= 1) {
    return;
  }
  capture_log("replacing pid %d", (int)pid);
  kill(pid, SIGTERM);
  if (!process_gone(pid, REPLACE_WAIT_MS)) {
    capture_log("pid %d did not end, killing it", (int)pid);
    kill(pid, SIGKILL);
    process_gone(pid, 3000);
  }
}

static void notify_ready(void) {
  char ip[INET_ADDRSTRLEN];
  char msg[160];
  ps4_rtmp_bridge_lan_ip(ip, sizeof(ip));
  if (ip[0]) {
    snprintf(msg, sizeof(msg), "OrbisCast is ready. Open http://%s:%d on a phone or computer.", ip, pbs_h264_server_port());
  } else {
    snprintf(msg, sizeof(msg), "OrbisCast is ready on port %d. Connect the console to a network.", pbs_h264_server_port());
  }
  ps4_rtmp_bridge_notify(msg);
}

static void notify_failure(capture_result_t failed) {
  char msg[256];
  const char *what = "OrbisCast can't capture";
  if (failed.rc == CAPTURE_RC_STUCK && strcmp(failed.step, "OpenVideo") == 0) {
    snprintf(msg, sizeof(msg), "%s: the console's capture has stopped responding. Restart the console.", what);
  } else if (failed.error == CAPTURE_ERR_BUSY) {
    snprintf(msg, sizeof(msg), "%s: another app is capturing. Disconnect Remote Play and close other capture apps.", what);
  } else if (failed.error == CAPTURE_ERR_VR) {
    snprintf(msg, sizeof(msg), "%s while PS VR2 is in use.", what);
  } else {
    snprintf(msg,
             sizeof(msg),
             "%s on FW %x.%02x: %s failed (0x%08x). Log: " LOG_PATH,
             what,
             (unsigned)(firmware >> 24),
             (unsigned)(firmware >> 16) & 0xffu,
             failed.step,
             (unsigned)failed.rc);
  }
  ps4_rtmp_bridge_notify(msg);
}

static void *audio_main(void *arg) {
  atomic_int *stop = arg;
  static uint8_t pcm[0xc000];
  uint64_t samples = 0;
  int opened = 0;
  uint64_t retry_at = 0;
  while (!atomic_load(stop)) {
    if (!opened) {
      if (now_ms() < retry_at) {
        sleep_ms(20);
        continue;
      }
      opened = capture_open_audio() == 0;
      retry_at = now_ms() + AUDIO_RETRY_MS;
      continue;
    }
    int size = capture_read_audio(pcm, sizeof(pcm));
    if (size > 0) {
      pbs_audio_publish(pcm, (size_t)size, (uint32_t)(samples * 90000u / 48000u));
      samples += (size_t)size / (2 * sizeof(float));
    } else if (size == CAPTURE_LOST) {
      capture_close_audio();
      opened = 0;
      retry_at = now_ms() + AUDIO_RETRY_MS;
    } else {
      sleep_ms(5);
    }
  }
  capture_close_audio();
  return NULL;
}

static change_t take_quality_change(quality_t *q) {
  if (pbs_h264_take_profile_request(&q->height)) {
    return CHANGE_HEIGHT;
  }
  if (pbs_h264_take_fps_request(&q->fps)) {
    return CHANGE_FPS;
  }
  if (pbs_h264_take_bitrate_request(&q->bitrate_kbps)) {
    return CHANGE_BITRATE;
  }
  return CHANGE_NONE;
}

static void quality_change_failed(change_t change) {
  if (change == CHANGE_HEIGHT) {
    pbs_h264_profile_failed();
  } else if (change == CHANGE_FPS) {
    pbs_h264_fps_failed();
  } else if (change == CHANGE_BITRATE) {
    pbs_h264_bitrate_failed();
  }
}

/* Publishes frames until the capture ends, the payload quits or another quality is requested in *next. */
static change_t pump_video(uint8_t *frame, quality_t *next) {
  uint64_t idle_since = now_ms();
  while (!should_quit()) {
    change_t change = take_quality_change(next);
    if (change != CHANGE_NONE) {
      (void)pbs_h264_take_restart_request(); /* the reopen for the change covers it */
      return change;
    }
    if (pbs_h264_take_restart_request()) {
      return CHANGE_NONE;
    }
    if (pbs_h264_take_keyframe_request()) {
      capture_request_keyframe();
    }
    uint32_t pts90k = 0;
    int size = capture_read_video(frame, FRAME_CAP, &pts90k);
    if (size == CAPTURE_LOST) {
      return CHANGE_NONE;
    }
    if (size > 0) {
      pbs_h264_publish(frame, (size_t)size, pts90k);
    }
    if (size != CAPTURE_EMPTY) {
      idle_since = last_capture_ms = now_ms();
      if (loss_notified) {
        loss_notified = 0;
        notify_ready();
      }
    } else if (now_ms() - idle_since > NO_FRAME_MS) {
      capture_log("no frame for %u ms", NO_FRAME_MS);
      return CHANGE_NONE;
    }
    if (size <= 0) {
      sleep_ms(2);
    }
  }
  return CHANGE_NONE;
}

static int start_server(const quality_t *q, const capture_headers_t *headers) {
  pbs_h264_set_bitrate(q->bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS5_KBPS);
  return pbs_h264_server_start_at_rate(PBS_HTTP_DEFAULT_PORT,
                                       ps4_capture_width_for_height(q->height),
                                       q->height,
                                       q->fps,
                                       headers->sps,
                                       headers->sps_len,
                                       headers->pps,
                                       headers->pps_len);
}

static void end_broadcast_if_lost(capture_result_t failed) {
  if (now_ms() - last_capture_ms >= LOST_LIMIT_MS && !loss_notified) {
    ps4_rtmp_bridge_stop();
    notify_failure(failed);
    loss_notified = 1;
  }
}

static void run(uint8_t *frame) {
  quality_t quality = {1080, PS4_CAPTURE_FPS_DEFAULT, PS4_CAPTURE_BITRATE_DEFAULT_PS5_KBPS};
  quality_t saved;
  if (ps4_capture_cfg_load_ex(CAPTURE_CFG, &saved.height, &saved.fps, &saved.bitrate_kbps) == 0 &&
      (saved.height == 720 || saved.height == 1080) && ps4_capture_fps_valid(saved.fps) &&
      ps4_capture_bitrate_valid(saved.bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS5_KBPS)) {
    quality = saved;
  }
  quality_t working = quality;
  change_t change = CHANGE_NONE;
  int ready = 0;
  last_capture_ms = now_ms();

  pbs_h264_enable_profile_mask(PROFILE_720_AND_1080);
  pbs_h264_enable_fps(1);
  pbs_audio_configure("pcm_f32le", 2, 48000);

  while (!should_quit()) {
    capture_headers_t headers;
    capture_result_t opened = capture_open(quality.height, quality.fps, quality.bitrate_kbps, &headers);
    if (opened.error != CAPTURE_OK) {
      int stuck = opened.rc == CAPTURE_RC_STUCK && strcmp(opened.step, "OpenVideo") == 0;
      if (change != CHANGE_NONE && !stuck) {
        quality_change_failed(change);
        change = CHANGE_NONE;
        quality = working;
        continue;
      }
      uint64_t lost_ms = now_ms() - last_capture_ms;
      if (stuck || (!ready && lost_ms >= FIRST_OPEN_LIMIT_MS)) {
        notify_failure(opened);
        return;
      }
      end_broadcast_if_lost(opened);
      sleep_ms(lost_ms < 10000 ? REOPEN_FAST_MS : REOPEN_SLOW_MS);
      continue;
    }
    if (start_server(&quality, &headers) != 0) {
      ps4_rtmp_bridge_notify_startup_error(
          OC_START_ERR_HTTP, firmware, 0, PBS_HTTP_DEFAULT_PORT, PBS_HTTP_DEFAULT_PORT + PBS_H264_PORT_SCAN - 1);
      capture_close();
      return;
    }
    if (change != CHANGE_NONE) {
      ps4_capture_cfg_save_ex(CAPTURE_CFG, quality.height, quality.fps, quality.bitrate_kbps);
    }
    working = quality;
    if (!ready) {
      notify_ready();
    }
    ready = 1;

    atomic_int stop_audio = 0;
    pthread_t audio;
    int audio_running = pthread_create(&audio, NULL, audio_main, &stop_audio) == 0;
    change = pump_video(frame, &quality);
    atomic_store(&stop_audio, 1);
    if (audio_running) {
      pthread_join(audio, NULL);
    }
    capture_close();
    pbs_h264_discontinuity();
    end_broadcast_if_lost((capture_result_t){.error = CAPTURE_ERR_CALL, .step = "ReadVideo"});
  }
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, on_terminate);
  mkdir(DATA_DIR, 0755);
  unlink(LOG_PATH); /* a copy about to be replaced may still write to the old file */
  log_file = fopen(LOG_PATH, "w");
  if (log_file) {
    setvbuf(log_file, NULL, _IOLBF, 0);
  }
  firmware = kernel_get_fw_version();
  capture_log("OrbisCast %s, firmware 0x%08x", ORBISCAST_VERSION, (unsigned)firmware);

  replace_running_copy();
  syscall(SYS_thr_set_name, -1, PROCESS_NAME);

  uint8_t *frame = malloc(FRAME_CAP);
  capture_result_t loaded = capture_init(firmware);
  if (!frame || loaded.error != CAPTURE_OK) {
    notify_failure(loaded);
    return 1;
  }
  run(frame);
  /* The process ends here, so the threads that serve clients are not waited for. */
  pbs_h264_server_stop();
  capture_log("ended");
  return 0;
}
