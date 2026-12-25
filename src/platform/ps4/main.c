// SPDX-License-Identifier: GPL-3.0-or-later
/* PS4 Avcap backend. The HTTP viewer and RTP transport are shared with PS5. */
#include "common/http/server.h"
#include <signal.h>
#include <string.h>
#include "common/process/inject.h"
#include "platform/ps4/capture/remote.h"
#include "platform/ps4/system/credentials.h"
#include "rtmp/rtmp_bridge.h"
#include <dlfcn.h>
#include "common/media/profiles.h"
#include "capture_quality.h"

static int oc_ps4_has_neo_mode(void) {
  const char *libs[] = {"/system/common/lib/libkernel_sys.sprx", "libkernel_sys.sprx",
                        "/system/common/lib/libkernel.sprx", "libkernel.sprx"};
  for (size_t i = 0; i < sizeof(libs) / sizeof(libs[0]); i++) {
    void *kernel = dlopen(libs[i], RTLD_LAZY);
    if (!kernel) continue;
    int (*has_neo_mode)(void) = (int (*)(void))dlsym(kernel, "sceKernelHasNeoMode");
    if (has_neo_mode) {
      int neo = has_neo_mode();
      dlclose(kernel);
      return neo == 1;
    }
    dlclose(kernel);
  }
  return 0;
}

static volatile sig_atomic_t oc_shutdown_requested = 0;
static int oc_saw_shellui = 0;
static int oc_shellui_missing = 0;

static void oc_handle_shutdown_signal(int sig) {
  (void)sig;
  oc_shutdown_requested = 1;
}

static void oc_install_shutdown_handlers(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = oc_handle_shutdown_signal;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGHUP, &sa, NULL);
}

static int oc_check_console_shutdown(FILE *log) {
  if (oc_shutdown_requested) return 1;
  if (pbs_find_pid("SceRemotePlay") <= 0) {
    fprintf(log, "SceRemotePlay exited; shutting down OrbisCast cleanly\n");
    oc_shutdown_requested = 1;
    return 1;
  }
  if (oc_saw_shellui) {
    if (pbs_find_pid("SceShellUI") <= 0) {
      if (++oc_shellui_missing >= 2) {
        fprintf(log, "SceShellUI exited (console reboot/shutdown); releasing Avcap cleanly\n");
        oc_shutdown_requested = 1;
        return 1;
      }
    } else {
      oc_shellui_missing = 0;
    }
  }
  return 0;
}

#include "common/diagnostics/problem_log.h"
#include "platform/ps4/capture/capture.h"
#include "platform/ps4/system/control.h"
#include "platform/ps4/system/firmware.h"
#include "common/media/buffer.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ps4/kernel.h>

#define PBS_PS4_DATA_ROOT "/data/pbs"
#define PBS_PS4_CAPTURE_DIR PBS_PS4_DATA_ROOT "/ps4"
/* FW11 ReadVideo(flags=0) can loop indefinitely on repeated positive event
 * wakeups with an empty producer ring. Native stop/close from another thread
 * is unsafe while this call is in progress. Keep the synchronous reader
 * cancellable at its call boundaries using the verified nonwaiting ABI.
 * The native wait mode remains opt-in for controlled comparative smoke tests. */

static uint64_t milliseconds(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void ps4_static_state(FILE *log, const char *stage) {
  uint32_t capture_request = UINT32_MAX;
  int rc = pbs_ps4_static_info(21, &capture_request, sizeof capture_request);
  if (rc < 0) {
    fprintf(log, "Avcap static-info(21) %s: unavailable rc=%08x\n", stage, (unsigned)rc);
  } else {
    /* Native RemotePlay explicitly tests bit 0x20; bits 1/2 are set
     * during the setup handshake, but their meaning is not established. */
    fprintf(log, "Avcap static-info(21) %s: rc=%08x flags=%08x request_low=%u native_bit5=%u\n",
            stage, (unsigned)rc, capture_request, capture_request & 3u,
            !!(capture_request & 0x20u));
  }
}

static void ps4_packet_diagnostics(FILE *log, uint64_t index, const unsigned char *frame,
                                   int length, const unsigned char info[0x40]) {
  if (index != 0 && index != 1 && index != 59 && index != 119 && index != 299) return;
  fprintf(log, "packet[%llu] len=%d metadata=", (unsigned long long)index, length);
  for (int j = 0; j < 0x40; ++j) fprintf(log, "%02x", info[j]);
  fprintf(log, " prefix=");
  for (int j = 0; j < 24 && j < length; ++j) fprintf(log, "%02x", frame[j]);
  fputc('\n', log);
}

int main(int argc, char **argv) {
  mkdir(PBS_PS4_DATA_ROOT, 0777); mkdir(PBS_PS4_CAPTURE_DIR, 0777);
  mkdir("/data/orbiscast", 0700);
  FILE *log = fopen(PBS_PS4_CAPTURE_DIR "/capture.txt", "w");
  if (!log) return 1;
  setvbuf(log, NULL, _IONBF, 0);
  /* Compact problem index next to the full report: on a failed run it is the
   * first file to read, and it stays complete even if the report cannot be
   * fetched. Records mirror into capture.txt as PROBLEM/SUMMARY lines. */
  char problem_context[128];
  snprintf(problem_context, sizeof problem_context,
           "report=capture.txt fw=%08x usage=%d paste=%d wait_events=%d",
           kernel_get_fw_version(), 0, 0,
           0);
  pbs_problem_open(PBS_PS4_CAPTURE_DIR "/problems.txt", problem_context);
  fprintf(log, "PBS PS4 startup argc=%d argv=%p\n", argc, (void *)argv);
  oc_install_shutdown_handlers();
  oc_saw_shellui = (pbs_find_pid("SceShellUI") > 0);
  int has_neo = oc_ps4_has_neo_mode();
  unsigned ps4_res_mask = (16u | 32u | 1u) | (has_neo ? 2u : 0u);
  int height = 720;
  int fps = PS4_CAPTURE_FPS_DEFAULT;
  int bitrate_kbps = PS4_CAPTURE_BITRATE_DEFAULT_PS4_KBPS;
  {
    int cfg_height = height;
    int cfg_fps = fps;
    int cfg_bitrate_kbps = bitrate_kbps;
    if (ps4_capture_cfg_load_ex("/data/orbiscast/capture.cfg",
                                &cfg_height, &cfg_fps, &cfg_bitrate_kbps) == 0) {
      if (pbs_capture_profile_bit(cfg_height) & ps4_res_mask) height = cfg_height;
      if (ps4_capture_fps_valid(cfg_fps)) fps = cfg_fps;
      if (ps4_capture_bitrate_valid(cfg_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS))
        bitrate_kbps = cfg_bitrate_kbps;
    }
  }
  int width = ps4_capture_width_for_height(height);
  int port = PBS_HTTP_DEFAULT_PORT, status = 1, initialized = 0, started = 0;
  unsigned seconds = 0;
  /* GoldHEN inherits the host process argv (e.g. --restart-due-to-crash).
   * Interpret options only when the loader explicitly supplies avserve. */
  for (int i = argc > 1 && !strcmp(argv[1], "avserve") ? 2 : argc; i < argc; ++i) {
    if (!strcmp(argv[i], "avserve") || !strcmp(argv[i], "noaudio")) continue;
    if (!strcmp(argv[i], "720p")) { width = 1280; height = 720; continue; }
    if (!strcmp(argv[i], "1080p")) { width = 1920; height = 1080; continue; }
    const char *value = argv[i];
    int duration = !strncmp(value, "seconds=", 8);
    if (duration) value += 8;
    char *end;
    unsigned long number = strtoul(value, &end, 10);
    if (!*value || *end || (duration ? number > 60 : number < 1 || number > 65535)) {
      fprintf(log, "Invalid option: %s\n", argv[i]);
      pbs_problem_record(log, PBS_PROBLEM_FATAL, "startup", 0, 0, "Invalid option: %s", argv[i]);
      pbs_problem_finish(log, 1);
      fclose(log); return 1;
    }
    if (duration) seconds = (unsigned)number;
    else port = (int)number;
  }
  fprintf(log, "PBS PS4 fw=%08x %dx%d%d port=%d seconds=%u usage=%d paste=%d\n",
          kernel_get_fw_version(), width, height, fps, port, seconds,
          0, 0);
  pbs_h264_enable_profile_mask(ps4_res_mask);
  pbs_h264_enable_fps(1);
  pbs_h264_enable_live_bitrate(1);
  pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);
  const pbs_ps4_firmware *firmware = pbs_ps4_firmware_find(kernel_get_fw_version());
  if (!firmware) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_LAYOUT, kernel_get_fw_version(), 0, 0, 0);
    fprintf(log, "PS4 kernel layout unavailable or unsupported; no capture or kernel patches attempted\n");
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "startup", 0, 0,
                       "PS4 kernel layout unavailable or unsupported (fw=%08x); "
                       "no capture or kernel patches attempted",
                       kernel_get_fw_version());
    pbs_problem_finish(log, 1);
    fclose(log);
    return 1;
  }
  fprintf(log, "Capture ABI profile: %s\n", firmware->name);
  fprintf(log, "Layout variant=%u worker_caps=0x%x\n",
          firmware->layout_variant, firmware->worker_caps);
  fprintf(log,"Runtime layout: acmgr=+%x gates=+%x,+%x (ELF/code discovery, no firmware offset table)\n",
          firmware->acmgr_offset,firmware->gates[0].offset,firmware->gates[1].offset);
  fprintf(log, "ReadVideo flags=%d (%s), native-wait-event path=%s\n",
          1, "nonblocking ring probe", "disabled for responsive cleanup");
  void *handle = NULL;
  unsigned retries = 0;
  int rp_standby = 0;
  int startup_notified = 0;
  int user_reconfig = 0, user_reconfig_height = 0, user_reconfig_fps = 0, user_reconfig_bitrate = 0;
  int user_reconfig_active = 0;
  int prev_height = height, prev_fps = fps, prev_bitrate_kbps = bitrate_kbps;
  int user_switch = 0, requested_height = 0, requested_fps = 0, requested_bitrate_kbps = 0;
  int server_ready = 0;
  uint64_t overall_packets = 0, overall_bytes = 0, deadline = 0;
  uint64_t pts90k_accum = 0;
  int recovery_failed = 0;
  unsigned char *frame = NULL;
  if (pbs_ps4_capture_begin(log)) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_OWNERSHIP, 0, 0, 0, 0);
    startup_notified = 1;
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "ownership", 0, 0,
                       "capture begin refused: unresolved previous capture ownership/teardown");
    goto done;
  }
  ps4_static_state(log, "before init");
  int rc = pbs_ps4_init();
  fprintf(log, "Init -> %08x\n", rc);
  if (rc < 0) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_INIT, 0, rc, 0, 0);
    startup_notified = 1;
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "init", rc, 0, "Avcap Init failed before any Open");
    goto cleanup;
  }
  initialized = 1;
  {
    pbs_inject_t *wctx = pbs_ps4_control_ctx();
    if (wctx && wctx->worker && !wctx->attached) {
      int g_rc = pbs_ps4_control_gates_pending() ? pbs_ps4_control_restore_gates(log) : 0;
      int c_rc = pbs_ps4_cred_restore(log);
      fprintf(log, "Worker active; restored kernel gates rc=%d host ucred rc=%d\n", g_rc, c_rc);
    }
  }
  ps4_static_state(log, "after remote request");
capture_open:
  handle = NULL;
  started = 0;
  if (user_reconfig) user_reconfig_active = 1;
  /* Native RemotePlay uses a 0x108-byte IPC request; profile,
   * rate-control, and optional image-paste fields are selected at runtime. */
  uint32_t params[PS4_CAPTURE_VIDEO_REQUEST_WORDS];
  if (ps4_capture_build_ps4_request(params, height, fps, bitrate_kbps,
                                    0, 0)) {
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "request", 0, 0,
        "video request rejected by ABI guard for %dp%d", height, fps);
    goto cleanup;
  }
  fprintf(log, "Avcap request usage=%u profile=%u bitrate_coefficients=%u,%u\n",
          params[1], params[2], params[0x40 / 4], params[0x44 / 4]);
  /* FW11 native RemotePlay retries Avcap's *specific* 0x80a70008
   * (temporarily unavailable) return: remoteplay.elf+0x2fb376..0x2fb394
   * uses 16-ms waits with a finite ~2016-ms budget, and +0x2fd213
   * also treats 0x08 as retryable. Previous PBS aborted the entire session
   * on the first 0x08, as observed on the physical FW11 console. Only retry
   * when OpenVideoEx returned no local handle, as native failure cleanup
   * follows +0x1175->+0x11d0 without publishing one. Other errors or a
   * returned handle remain quarantined: never risk overlapping owners. */
  const uint64_t open_began = milliseconds();
  unsigned busy_retries = 0;
  do {
    rc = pbs_ps4_open(&handle, params);
    if ((uint32_t)rc != 0x80a70008u || handle ||
        milliseconds() - open_began >= 2016u) break;
    ++busy_retries;
    usleep(16000);
  } while (milliseconds() - open_began < 2016u);
  if (busy_retries) {
    fprintf(log, "OpenVideoEx transient 80a70008 retries=%u elapsed_ms=%llu\n",
            busy_retries, (unsigned long long)(milliseconds() - open_began));
    pbs_problem_record(log, PBS_PROBLEM_NOTE, "open", (int)0x80a70008u, 0,
                       "transient 80a70008: %u bounded retries in %llums (native behavior)",
                       busy_retries, (unsigned long long)(milliseconds() - open_began));
  }
  fprintf(log, "OpenVideoEx profile=%u -> %08x handle=%p\n", params[2], rc, handle);
  if (((uint32_t)rc == 0x80a70008u || (rp_standby && (uint32_t)rc == 0x80a7000au)) && !handle && server_ready && pbs_h264_server_running()) {
    if (!rp_standby) {
      fprintf(log, "Avcap busy (%08x); entering Remote Play standby\n", (unsigned)rc);
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
    }
    for (int w = 0; w < 10 && pbs_h264_server_running() && !oc_shutdown_requested; w++) {
      if (oc_check_console_shutdown(log)) break;
      usleep(200000);
    }
    if (pbs_h264_server_running() && !oc_shutdown_requested) goto capture_open;
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
  if (rc < 0 || !handle) {
    if (!server_ready && !startup_notified) {
      ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_OPEN, 0, rc, 0, 0);
      startup_notified = 1;
    }
    /* libSceAvcap may reserve its capture-ID bitmap before the IPC open
     * finishes. A failed Open can poison that slot even with *out=NULL;
     * retrying blindly can create a second owner or leak the first one. */
    fprintf(log, "OpenVideoEx failure quarantined; not reopening an unknown capture slot\n");
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "open", rc, 0,
                       "OpenVideoEx profile=%u failed and is quarantined; no reopen of an unknown slot",
                       params[2]);
    handle = NULL;
    status = 1;
    goto cleanup;
  }
  ps4_static_state(log, "after OpenVideoEx");
  /* Native PS4 SceRemotePlay +0x2FD8FA..+0x2FDA64 opens and waits for
   * Avcap GetInfo to supply headers before its caller invokes Start
   * (+0x2FD3A5). Old PBS called Start first, racing the encoder's staged
   * initialization. This wait is the observed native pre-Start barrier;
   * it does NOT assert that compositor scan-in contains visible pixels. */
  unsigned char sps[128], pps[128];
  int sps_len = 0, pps_len = 0;
  uint64_t until = milliseconds() + 2000;
  do {
    if (sps_len <= 0) sps_len = pbs_ps4_info(handle, 1, sps, sizeof sps);
    if (pps_len <= 0) pps_len = pbs_ps4_info(handle, 2, pps, sizeof pps);
    if (sps_len > 0 && pps_len > 0) break;
    usleep(5000);
  } while (milliseconds() < until);
  fprintf(log, "Pre-Start GetInfo SPS=%d PPS=%d elapsed_ms=%llu\n",
          sps_len, pps_len, (unsigned long long)(milliseconds() - (until - 2000)));
  if (sps_len <= 0 || sps_len > 128 || pps_len <= 0 || pps_len > 128 ||
      (sps[0] & 31) != 7 || (pps[0] & 31) != 8) {
    /* This path used to retry silently: the only evidence was the GetInfo line
     * above. State the exact header outcome so a failed run is diagnosed from
     * the problem index alone. */
    pbs_problem_record(log, PBS_PROBLEM_FAIL, "prestart", 0, 0,
                       "pre-Start headers invalid: SPS=%d PPS=%d nal=%02x/%02x",
                       sps_len, pps_len, sps_len > 0 ? sps[0] & 31 : 0,
                       pps_len > 0 ? pps[0] & 31 : 0);
    goto capture_retry;
  }
  rc = pbs_ps4_start(handle);
  fprintf(log, "Start -> %08x\n", rc);
  if (rc < 0) {
    pbs_problem_record(log, PBS_PROBLEM_FAIL, "start", rc, 0,
                       "Avcap Start failed after valid pre-Start headers");
    goto capture_retry;
  }
  started = 1;
  ps4_static_state(log, "after Start");
  if (!frame) frame = pbs_video_alloc(0x200000);
  pbs_audio_configure("none", 0, 0);
  if (!frame) {
    fprintf(log, "Frame buffer allocation failed errno=%d\n", errno);
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "memory", 0, errno,
                       "frame buffer allocation failed");
    goto capture_retry;
  }
  pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);
  if (pbs_h264_server_start_at_rate(port, width, height, fps, sps, sps_len, pps, pps_len)) {
    if (!server_ready && !startup_notified) {
      ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_HTTP, 0, 0, port, port + PBS_H264_PORT_SCAN - 1);
      startup_notified = 1;
    }
    fprintf(log, "HTTP server failed on ports %d-%d errno=%d\n",
            port, port + PBS_H264_PORT_SCAN - 1, errno);
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "http", 0, errno,
                       "HTTP server failed on ports %d-%d", port, port + PBS_H264_PORT_SCAN - 1);
    goto capture_retry;
  }
  if (pbs_h264_server_port() != port)
    fprintf(log, "Port %d busy, serving on %d\n", port, pbs_h264_server_port());
  /* A second client may POST /capture/restart while Open/GetInfo/Start is
   * already servicing the first request. The new encoder generation fulfills
   * both requests; carrying the stale flag into the fresh Read loop would
   * trigger an unnecessary third Open and consume recovery budget. Keep the
   * coalescing local to PS4's own reopen path; PS5 retains its behavior. */
  if (retries && pbs_h264_take_restart_request())
    fprintf(log, "Coalesced duplicate HTTP restart received during Avcap reopen\n");
  if (!server_ready) {
    fprintf(log, "PBS streaming ready: %dx%d%d HTTP port=%d\n", width, height, fps, port);
    fprintf(stderr, "PBS: PS4 streaming active %dx%d%d on HTTP port %d\n", width, height, fps, port);
  }
  if (!server_ready) {
    ps4_rtmp_bridge_notify_ready(pbs_h264_server_port(), port);
  }
  server_ready = 1;
  if (user_reconfig) {
    if (ps4_capture_cfg_save_ex("/data/orbiscast/capture.cfg", height, fps, bitrate_kbps) == 0) {
      fprintf(log, "Capture quality saved height=%d fps=%d bitrate_kbps=%d\n", height, fps, bitrate_kbps);
    } else {
      fprintf(log, "Capture quality save failed errno=%d\n", errno);
    }
    user_reconfig = user_reconfig_height = user_reconfig_fps = user_reconfig_bitrate = user_reconfig_active = 0;
  }
  if (rp_standby) {
    fprintf(log, "Remote Play ended; Avcap capture resumed\n");
    rp_standby = 0;
    retries = 0;
    ps4_rtmp_bridge_set_standby(0);
  }
  if (!deadline && seconds) deadline = milliseconds() + seconds * 1000ULL;
  uint64_t began = milliseconds(), last_frame = began, count = 0, total = 0;
  uint64_t next_source_check = began + 2000;
  int needs_restart = 0;
  int publish_failed = 0;
  int inflight_shot = 0;
  size_t min_packet = SIZE_MAX, max_packet = 0;
  uint64_t next_shutdown_check = began + 500;
  while (pbs_h264_server_running() && !oc_shutdown_requested && (!deadline || milliseconds() < deadline)) {
    if (milliseconds() >= next_shutdown_check) {
      if (oc_check_console_shutdown(log)) break;
      next_shutdown_check = milliseconds() + 500;
    }
    if (milliseconds() >= next_source_check) {
      next_source_check = milliseconds() + 2000;
    }
    if (pbs_h264_take_keyframe_request()) {
      fprintf(log, "Keyframe request\n");
      int key_rc = pbs_ps4_keyframe(handle);
      fprintf(log, "Keyframe -> %08x\n", key_rc);
      if (key_rc < 0)
        pbs_problem_record(log, PBS_PROBLEM_FAIL, "keyframe", key_rc, 0,
                           "requested IDR was refused by Avcap");
    }
    if (pbs_h264_take_bitrate_request(&requested_bitrate_kbps)) {
      int live_bitrate_rc = pbs_ps4_remote_set_bitrate(handle, requested_bitrate_kbps, fps);
      if (live_bitrate_rc == 0) {
        bitrate_kbps = requested_bitrate_kbps;
        pbs_h264_bitrate_applied(bitrate_kbps);
        if (ps4_capture_cfg_save_ex("/data/orbiscast/capture.cfg", height, fps, bitrate_kbps) == 0) {
          fprintf(log, "Capture quality saved height=%d fps=%d bitrate_kbps=%d\n", height, fps, bitrate_kbps);
        } else {
          fprintf(log, "Capture quality save failed errno=%d\n", errno);
        }
        fprintf(log, "Live bitrate updated via SetInfo(5) -> %d kbps\n", bitrate_kbps);
      } else {
        fprintf(log, "Live bitrate SetInfo(5) failed rc=%d; reopening Avcap for %d kbps\n",
                live_bitrate_rc, requested_bitrate_kbps);
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
        bitrate_kbps = requested_bitrate_kbps;
        user_reconfig = user_reconfig_bitrate = 1;
        user_switch = 1;
        needs_restart = 1;
        break;
      }
    }
    unsigned char info[0x40] = {0};
    /* FW11 native RP uses flags=0; libSceAvcap+0x1500 retries its wait on
     * EVERY positive event wake, so an empty ring with repeated wakes may
     * never return. Select+0x1802 has the same unbounded notification loop,
     * and no safe cancel ABI was found. flags=1 jumps directly to the ring
     * read (+0x1551), giving PBS bounded control for stop/restart/cleanup.
     * Retain flags=0 only as an explicitly selected comparison experiment;
     * native Stop/Close are never issued concurrently with ReadVideo. */
    rc = pbs_ps4_read(handle, frame, 0x200000, info,
                      1);
    if ((uint32_t)rc == 0x80a70004u) {
      /* A producer overrun invalidates inter-frame references. The direct
       * reader has already resynchronized its cursor; request a new IDR and
       * make both recording and clients wait for the new generation. */
      fprintf(log, "Avcap ring overrun; resynchronized, requesting IDR\n");
      pbs_problem_record(log, PBS_PROBLEM_WARN, "read", (int)0x80a70004u, 0,
                         "ring overrun at packet %llu; reader resynchronized and requested IDR",
                         (unsigned long long)overall_packets);
      pbs_h264_discontinuity();
      if (pbs_ps4_keyframe(handle) < 0) {
        pbs_problem_record(log, PBS_PROBLEM_FATAL, "keyframe", 0, 0,
                           "IDR request after ring overrun failed; capture cannot continue");
        publish_failed = 1;
        break;
      }
      continue;
    }
    if ((uint32_t)rc == 0x80a70008u) {
      fprintf(log, "Avcap preempted by Remote Play (0x80a70008); entering standby\n");
      ps4_rtmp_bridge_set_standby(1);
      rp_standby = 1;
      needs_restart = 1;
      break;
    }
    if (rc < 0) {
      fprintf(log, "Remote ReadVideo failed rc=%08x; ending capture before further target calls\n",
              (unsigned)rc);
      pbs_problem_record(log, PBS_PROBLEM_FATAL, "read", rc, 0,
                         "Remote ReadVideo failed after %llu packets; capture ended",
                         (unsigned long long)overall_packets);
      publish_failed = 1;
      break;
    }
    if (rc > 0 && rc <= 0x200000) {
      ps4_packet_diagnostics(log, overall_packets, frame, rc, info);
      if ((size_t)rc < min_packet) min_packet = (size_t)rc;
      if ((size_t)rc > max_packet) max_packet = (size_t)rc;
      if (pbs_h264_publish(frame, rc, pts90k_accum)) {
        fprintf(log, "H264 publish failed after %llu frames; stopping capture (no false streaming success)\n",
                (unsigned long long)overall_packets);
        pbs_problem_record(log, PBS_PROBLEM_FATAL, "publish", 0, 0,
                           "H264 publish failed after %llu frames", (unsigned long long)overall_packets);
        publish_failed = 1;
        break;
      }
      pts90k_accum += (uint64_t)(fps == 30 ? 3000u : 1500u);
      ++count; total += rc; last_frame = milliseconds();
      ++overall_packets; overall_bytes += rc;
    } else {
      if (milliseconds() - last_frame > 3000) {
        fprintf(log, "ReadVideo stalled rc=%08x errno=%d\n", rc, errno);
        pbs_problem_record(log, PBS_PROBLEM_FAIL, "read", rc, errno,
                           "ReadVideo stalled >3000ms after %llu packets; requesting recovery",
                           (unsigned long long)overall_packets);
        needs_restart = 1;
        break;
      }
      usleep(1000);
    }
    if (pbs_h264_take_restart_request()) {
      fprintf(log, "Restart requested by HTTP client\n");
      needs_restart = 1;
      break;
    }
  }
  uint64_t elapsed_ms = milliseconds() - began;
  double measured_fps = elapsed_ms ? (double)count * 1000.0 / (double)elapsed_ms : 0;
  double mbps = elapsed_ms ? (double)total * 8.0 / (double)elapsed_ms / 1000.0 : 0;
  fprintf(log, "session packets=%llu bytes=%llu min=%zu max=%zu elapsed_ms=%llu fps=%.2f mbps=%.5f\n",
    (unsigned long long)count, (unsigned long long)total, count ? min_packet : 0,
    max_packet, (unsigned long long)elapsed_ms, measured_fps, mbps);
  if (elapsed_ms >= 2000 && count >= 60 && mbps < 0.10) {
    fprintf(log, "WARNING: unusually low H.264 output rate; inspect decoded frames, source/scan-in unverified\n");
    pbs_problem_record(log, PBS_PROBLEM_WARN, "stream", 0, 0,
                       "unusually low H.264 output: %llu packets %.5f mbps in %llums",
                       (unsigned long long)count, mbps, (unsigned long long)elapsed_ms);
  }
  if (overall_packets && !publish_failed) status = 0;
  /* The payload cannot decode the hardware stream. This status only proves
   * packets were delivered to PBS; actual visible pixels require external
   * ffmpeg decoding and the smoke verifier. */
  fprintf(log, "transport_packets=%llu video_pixels=UNVERIFIED_NEEDS_FFMPEG publish_failed=%d\n",
          (unsigned long long)overall_packets, publish_failed);
  if (publish_failed) { status = 1; goto cleanup; }
  if (!needs_restart) goto cleanup;
capture_retry:
  if (started) {
    int stop_rc = pbs_ps4_stop(handle);
    fprintf(log, "Stop -> %08x\n", stop_rc);
    if (stop_rc < 0) {
      pbs_problem_record(log, PBS_PROBLEM_FAIL, "stop", stop_rc, 0, "Avcap Stop failed during recovery");
      recovery_failed = 1;
    }
    started = 0;
    ps4_static_state(log, "after Stop");
  }
  if (handle) {
    int close_rc = pbs_ps4_close(handle);
    fprintf(log, "Close -> %08x\n", close_rc);
    if (close_rc < 0) {
      pbs_problem_record(log, PBS_PROBLEM_FAIL, "close", close_rc, 0, "Avcap Close failed during recovery");
      recovery_failed = 1;
    }
    handle = NULL;
  }
  /* Close invalidates the local Avcap handle even if its service teardown
   * fails (libSceAvcap +0x1762), so a failed Stop/Close cannot safely be
   * followed by another Open. Report failure and release the RP request. */
  if (recovery_failed) {
    fprintf(log, "Avcap cleanup failed; refusing to reopen a potentially active resource\n");
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "cleanup", 0, 0,
                       "Avcap cleanup failed; refusing to reopen a potentially active resource");
    status = 1;
    goto cleanup;
  }
  if (oc_shutdown_requested) {
    status = 0;
    goto cleanup;
  }
  if (rp_standby) {
    pbs_h264_discontinuity();
    while (pbs_h264_server_running() && !oc_shutdown_requested && (!deadline || milliseconds() < deadline)) {
      if (oc_check_console_shutdown(log)) break;
      unsigned char native_rp = 1;
      int rp_rc = pbs_ps4_remoteplay_status(&native_rp);
      if (rp_rc >= 0 && native_rp == 0) {
        for (int w = 0; w < 5 && pbs_h264_server_running() && !oc_shutdown_requested; w++) usleep(200000);
        if (!pbs_h264_server_running() || oc_shutdown_requested) break;
        int rrc = pbs_ps4_remote_reacquire();
        fprintf(log, "Standby Reacquire -> %08x\n", rrc);
        if (rrc == 0) {
          goto capture_open;
        }
      }
      for (int w = 0; w < 5 && pbs_h264_server_running() && !oc_shutdown_requested; w++) usleep(200000);
    }
    ps4_rtmp_bridge_set_standby(0);
    goto cleanup;
  }
  if (user_reconfig && user_reconfig_active) {
    fprintf(log, "Capture quality change failed; rolling back to %dp %dfps %d kbps\n",
            prev_height, prev_fps, prev_bitrate_kbps);
    height = prev_height;
    width = ps4_capture_width_for_height(height);
    fps = prev_fps;
    bitrate_kbps = prev_bitrate_kbps;
    pbs_h264_set_bitrate(bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS);
    if (user_reconfig_height) pbs_h264_profile_failed();
    if (user_reconfig_fps) pbs_h264_fps_failed();
    if (user_reconfig_bitrate) pbs_h264_bitrate_failed();
    user_reconfig = user_reconfig_height = user_reconfig_fps = user_reconfig_bitrate = user_reconfig_active = 0;
    user_switch = 1;
  } else if (user_reconfig) {
    user_switch = 1;
  } else {
    user_switch = 0;
  }
  requested_height = 0;
  if (pbs_h264_take_profile_request(&requested_height)) {
    if (pbs_capture_profile_bit(requested_height) & ps4_res_mask) {
      if (!user_reconfig) {
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_height = 1;
      user_reconfig = 1;
      height = requested_height;
      width = ps4_capture_width_for_height(height);
      user_switch = 1;
    } else {
      pbs_h264_profile_failed();
    }
  }
  requested_fps = 0;
  if (pbs_h264_take_fps_request(&requested_fps)) {
    if (ps4_capture_fps_valid(requested_fps)) {
      if (!user_reconfig) {
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_fps = 1;
      user_reconfig = 1;
      fps = requested_fps;
      user_switch = 1;
    } else {
      pbs_h264_fps_failed();
    }
  }
  requested_bitrate_kbps = 0;
  if (pbs_h264_take_bitrate_request(&requested_bitrate_kbps)) {
    if (ps4_capture_bitrate_valid(requested_bitrate_kbps, PS4_CAPTURE_BITRATE_MAX_PS4_KBPS)) {
      if (!user_reconfig) {
        prev_height = height;
        prev_fps = fps;
        prev_bitrate_kbps = bitrate_kbps;
      }
      user_reconfig_bitrate = 1;
      user_reconfig = 1;
      bitrate_kbps = requested_bitrate_kbps;
      user_switch = 1;
    } else {
      pbs_h264_bitrate_failed();
    }
  }
  if ((server_ready && !pbs_h264_server_running()) || (!user_switch && retries >= 3) ||
      (deadline && milliseconds() >= deadline)) {
    status = 1;
    fprintf(log, "Avcap recovery incomplete after %u attempts\n", retries);
    pbs_problem_record(log, PBS_PROBLEM_FATAL, "recovery", 0, 0,
                       "Avcap recovery incomplete after %u attempts", retries);
    goto cleanup;
  }
  if (!user_switch) {
    ++retries;
    fprintf(log, "Avcap reopen attempt %u/3\n", retries);
  } else {
    fprintf(log, "User-requested capture quality change: height=%d fps=%d bitrate_kbps=%d\n",
            height, fps, bitrate_kbps);
  }
  pbs_h264_discontinuity();
  usleep(150000);
  goto capture_open;
cleanup:
  if (!server_ready && !startup_notified && status != 0) {
    ps4_rtmp_bridge_notify_startup_error(OC_START_ERR_GENERIC, 0, 0, 0, 0);
    startup_notified = 1;
  }
  fprintf(log, "total packets=%llu bytes=%llu reopen=%u\n",
          (unsigned long long)overall_packets, (unsigned long long)overall_bytes, retries);
  pbs_h264_server_stop();
  pbs_h264_server_wait();
  pbs_video_free(frame, 0x200000);
  if (started) {
    int stop_rc = pbs_ps4_stop(handle);
    fprintf(log, "Stop -> %08x\n", stop_rc);
    if (stop_rc < 0) {
      pbs_problem_record(log, PBS_PROBLEM_FAIL, "stop", stop_rc, 0, "Avcap Stop failed at teardown");
      status = 1;
    }
  }
  if (handle) {
    int close_rc = pbs_ps4_close(handle);
    fprintf(log, "Close -> %08x\n", close_rc);
    if (close_rc < 0) {
      pbs_problem_record(log, PBS_PROBLEM_FAIL, "close", close_rc, 0, "Avcap Close failed at teardown");
      status = 1;
    }
  }
  if (initialized) {
    ps4_static_state(log, "before term");
    int term_rc = pbs_ps4_term();
    fprintf(log, "Term -> %08x\n", term_rc);
    if (term_rc < 0) {
      pbs_problem_record(log, PBS_PROBLEM_FAIL, "term", term_rc, 0, "Avcap Term failed at teardown");
      status = 1;
    }
  }
  pbs_ps4_capture_end();
done:
  fprintf(log, "exit=%d\n", status);
  /* The SUMMARY names the first problem (usually the root cause) and is the
   * last thing a reader needs from the compact index. */
  pbs_problem_finish(log, status);
  fclose(log);
  return status;
}
