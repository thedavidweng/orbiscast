/* SPDX-License-Identifier: GPL-3.0-only
 * In-process Avcap2 capture. Derived from ProsperoSunshine (src/platform/ps5/capture.c, ra_nids.h). */
#include "capture.h"

#include "avcap2_record.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <ps5/kernel.h>

#define RC_AGAIN ((int)0x81950002)
#define RC_PROTECTED ((int)0x8195000e)

#define STEP_MS 20
#define RESOURCE_FREE_WAIT_MS 800
#define GRANT_WAIT_MS 6000
#define OUTPUT_WAIT_MS 2000
#define OPEN_ATTEMPTS 25
#define OPEN_RETRY_MS 40

#define EVENT_STATE_ANSWER 1
#define EVENT_REVOKED 2

typedef int (*load_module_fn)(const char *path, size_t argc, const void *argv, uint32_t flags, void *opt, int *result);
typedef int (*arbitrator_callback_fn)(int id, int event, const uint8_t *data);

static struct {
  int (*set_callback)(int id, arbitrator_callback_fn callback, void *user);
  int (*clear_callback)(int id);
  int (*change_state)(int id, const char *state, void *data, int pid);
  int (*list_active)(int32_t active[32]);
  int (*initialize)(void);
  int (*terminate)(void);
  int (*get_output_mode)(int *mode);
  int (*open_video)(intptr_t *handle, const void *record, uint8_t flag);
  int (*open_audio)(intptr_t *handle, const void *record, uint8_t flag);
  int (*start)(intptr_t handle);
  int (*stop)(intptr_t handle);
  int (*close)(intptr_t handle);
  int (*get_headers)(intptr_t handle, void *nal);
  int (*read_video)(intptr_t handle, void *data, size_t cap, void *info, uint32_t nonblocking);
  int (*read_audio)(intptr_t handle, void *data, size_t cap, void *info, uint32_t nonblocking);
  int (*request_keyframe)(intptr_t handle);
} api;

static struct {
  uint32_t firmware;
  int registered;
  int initialized;
  int video_opened;
  int video_started;
  intptr_t video;
  int audio_opened;
  int audio_started;
  intptr_t audio;
} session;

typedef enum { GRANT_PENDING, GRANT_HELD, GRANT_REFUSED, GRANT_REVOKED } grant_t;
static atomic_int grant;

static int on_arbitrator_event(int id, int event, const uint8_t *data) {
  if (id != AVCAP2_RESOURCE_ID) {
    return 0;
  }
  if (event == EVENT_STATE_ANSWER && data) {
    atomic_store(&grant, data[0] == 1 ? GRANT_HELD : GRANT_REFUSED);
  } else if (event == EVENT_REVOKED) {
    atomic_store(&grant, GRANT_REVOKED);
  }
  return 0;
}

static void sleep_ms(int ms) {
  usleep((useconds_t)ms * 1000u);
}

static void put32(uint8_t *p, size_t at, uint32_t value) {
  memcpy(p + at, &value, sizeof(value));
}

static void put64(uint8_t *p, size_t at, uint64_t value) {
  memcpy(p + at, &value, sizeof(value));
}

static capture_result_t result(capture_error_t error, const char *step, int rc) {
  if (error == CAPTURE_OK) {
    capture_log("%s", step);
  } else {
    capture_log("%s failed: 0x%08x", step, (unsigned)rc);
  }
  return (capture_result_t){.error = error, .step = step, .rc = rc};
}

static uint32_t load_module(load_module_fn load, const char *name) {
  uint32_t handle = 0;
  if (kernel_dynlib_handle(-1, name, &handle) == 0 && handle) {
    return handle;
  }
  char path[128];
  int start_result = 0;
  snprintf(path, sizeof(path), "/system/common/lib/%s", name);
  int rc = load(path, 0, NULL, 0, NULL, &start_result);
  capture_log("load %s: 0x%08x", name, (unsigned)rc);
  return kernel_dynlib_handle(-1, name, &handle) == 0 ? handle : 0;
}

capture_result_t capture_init(uint32_t firmware) {
  static const char *const kernels[] = {"libkernel_web.sprx", "libkernel_sys.sprx", "libkernel.sprx"};
  session.firmware = firmware;

  load_module_fn load = NULL;
  for (size_t i = 0; i < sizeof(kernels) / sizeof(kernels[0]) && !load; i++) {
    uint32_t handle = 0;
    if (kernel_dynlib_handle(-1, kernels[i], &handle) == 0 && handle) {
      load = (load_module_fn)kernel_dynlib_dlsym(-1, handle, "sceKernelLoadStartModule");
    }
  }
  if (!load) {
    return result(CAPTURE_ERR_MODULES, "sceKernelLoadStartModule", 0);
  }
  if (!load_module(load, "libSceIpmi.sprx")) {
    return result(CAPTURE_ERR_MODULES, "libSceIpmi", 0);
  }
  uint32_t avcap2 = load_module(load, "libSceAvcap2.sprx");
  if (!avcap2) {
    return result(CAPTURE_ERR_MODULES, "libSceAvcap2", 0);
  }
  uint32_t arbitrator = load_module(load, "libSceResourceArbitrator.sprx");
  if (!arbitrator) {
    return result(CAPTURE_ERR_MODULES, "libSceResourceArbitrator", 0);
  }

  /* The last one has no known name, so all four are looked up by NID. */
  const struct {
    void *slot;
    const char *nid;
    const char *name;
  } by_nid[] = {
      {&api.set_callback, "kJvjeet+f9I", "sceResourceArbitratorSetCallback"},
      {&api.clear_callback, "LqmYZGB-UEQ", "sceResourceArbitratorClearCallback"},
      {&api.change_state, "CYjfezkWcaE", "sceResourceArbitratorChangeState"},
      {&api.list_active, "fBX+DBOwNis", "ResourceArbitrator active list"},
  };
  for (size_t i = 0; i < sizeof(by_nid) / sizeof(by_nid[0]); i++) {
    intptr_t address = kernel_dynlib_resolve(-1, arbitrator, by_nid[i].nid);
    if (!address) {
      return result(CAPTURE_ERR_MODULES, by_nid[i].name, 0);
    }
    memcpy(by_nid[i].slot, &address, sizeof(address));
  }

  const struct {
    void *slot;
    const char *name;
  } by_name[] = {
      {&api.initialize, "sceAvcap2Initialize"},
      {&api.terminate, "sceAvcap2Terminate"},
      {&api.get_output_mode, "sceAvcap2GetVideoOutMode"},
      {&api.open_video, "sceAvcap2OpenVideo"},
      {&api.open_audio, "sceAvcap2OpenAudio"},
      {&api.start, "sceAvcap2Start"},
      {&api.stop, "sceAvcap2Stop"},
      {&api.close, "sceAvcap2Close"},
      {&api.get_headers, "sceAvcap2GetNonVclNalUnitStream"},
      {&api.read_video, "sceAvcap2ReadVideo"},
      {&api.read_audio, "sceAvcap2ReadAudio"},
      {&api.request_keyframe, "sceAvcap2RequestKeyFrame"},
  };
  for (size_t i = 0; i < sizeof(by_name) / sizeof(by_name[0]); i++) {
    intptr_t address = kernel_dynlib_dlsym(-1, avcap2, by_name[i].name);
    if (!address) {
      return result(CAPTURE_ERR_MODULES, by_name[i].name, 0);
    }
    memcpy(by_name[i].slot, &address, sizeof(address));
  }
  return result(CAPTURE_OK, "capture modules ready", 0);
}

/* The arbitrator still lists the resource for a moment after our own close. */
static int resource_is_free(void) {
  for (int waited = 0;; waited += STEP_MS) {
    int32_t active[32] = {0};
    int listed = 0;
    if (api.list_active(active) == 0) {
      for (size_t i = 0; i < 32; i++) {
        listed |= active[i] == AVCAP2_RESOURCE_ID;
      }
    }
    if (!listed) {
      return 1;
    }
    if (waited >= RESOURCE_FREE_WAIT_MS) {
      return 0;
    }
    sleep_ms(STEP_MS);
  }
}

/* A console on a 1080p display can report mode 0 for good; while a title starts the output has mode 0 for a moment. */
static int wait_for_output_mode(void) {
  int mode = 0;
  for (int waited = 0; waited < OUTPUT_WAIT_MS; waited += STEP_MS) {
    if (api.get_output_mode(&mode) == 0 && mode != 0) {
      break;
    }
    sleep_ms(STEP_MS);
  }
  return mode;
}

static capture_result_t open_session(int height, int fps, int bitrate_kbps, capture_headers_t *headers) {
  if (!resource_is_free()) {
    return result(CAPTURE_ERR_BUSY, "capture resource", 0);
  }
  atomic_store(&grant, GRANT_PENDING);
  int rc = api.set_callback(AVCAP2_RESOURCE_ID, on_arbitrator_event, NULL);
  if (rc != 0) {
    return result(CAPTURE_ERR_CALL, "SetCallback", rc);
  }
  session.registered = 1;
  rc = api.change_state(AVCAP2_RESOURCE_ID, "RUNNING", NULL, getpid());
  if (rc < 0) {
    return result(CAPTURE_ERR_CALL, "ChangeState", rc);
  }
  for (int waited = 0; atomic_load(&grant) == GRANT_PENDING && waited < GRANT_WAIT_MS; waited += STEP_MS) {
    sleep_ms(STEP_MS);
  }
  if (atomic_load(&grant) != GRANT_HELD) {
    return result(CAPTURE_ERR_GRANT, "capture permission", atomic_load(&grant));
  }
  rc = api.initialize();
  if (rc != 0) {
    return result(CAPTURE_ERR_CALL, "Initialize", rc);
  }
  session.initialized = 1;

  int mode = wait_for_output_mode();
  if (mode & 3) {
    return result(CAPTURE_ERR_VR, "output in VR mode", mode);
  }
  uint8_t record[AVCAP2_RECORD_CAP];
  size_t size = avcap2_video_record(record, session.firmware, height, fps, bitrate_kbps, (uint32_t)mode);
  capture_log("OpenVideo %dp%d %d kbps, record 0x%zx, output mode 0x%x", height, fps, bitrate_kbps, size, (unsigned)mode);
  for (int attempt = 1;; attempt++) {
    rc = api.open_video(&session.video, record, 0);
    if (rc != CAPTURE_RC_NOT_ACTIVE || attempt == OPEN_ATTEMPTS || atomic_load(&grant) != GRANT_HELD) {
      break;
    }
    /* It also answers this when the output changed since its mode was read. */
    sleep_ms(OPEN_RETRY_MS);
    if (api.get_output_mode(&mode) == 0) {
      put32(record, avcap2_output_mode_offset(session.firmware), (uint32_t)mode);
    }
  }
  if (rc != 0) {
    return result(CAPTURE_ERR_CALL, "OpenVideo", rc);
  }
  session.video_opened = 1;
  rc = api.start(session.video);
  if (rc != 0) {
    return result(CAPTURE_ERR_CALL, "Start", rc);
  }
  session.video_started = 1;

  uint8_t nal[0x1a8] = {0};
  put64(nal, 0, sizeof(nal));
  rc = api.get_headers(session.video, nal);
  uint64_t sps_len = 0;
  uint64_t pps_len = 0;
  memcpy(&sps_len, nal + 0x10, sizeof(sps_len));
  memcpy(&pps_len, nal + 0x98, sizeof(pps_len));
  if (rc != 0 || sps_len < 4 || sps_len > sizeof(headers->sps) || pps_len == 0 || pps_len > sizeof(headers->pps)) {
    return result(CAPTURE_ERR_CALL, "GetNonVclNalUnitStream", rc);
  }
  memcpy(headers->sps, nal + 0x18, sps_len);
  headers->sps_len = sps_len;
  memcpy(headers->pps, nal + 0xa0, pps_len);
  headers->pps_len = pps_len;
  return result(CAPTURE_OK, "video capture running", 0);
}

capture_result_t capture_open(int height, int fps, int bitrate_kbps, capture_headers_t *headers) {
  capture_result_t opened = open_session(height, fps, bitrate_kbps, headers);
  if (opened.error != CAPTURE_OK) {
    capture_close();
  }
  return opened;
}

static void log_close(const char *step, int rc) {
  if (rc < 0) {
    capture_log("%s: 0x%08x", step, (unsigned)rc);
  }
}

void capture_close_audio(void) {
  if (session.audio_started) {
    log_close("audio Stop", api.stop(session.audio));
  }
  if (session.audio_opened) {
    log_close("audio Close", api.close(session.audio));
  }
  session.audio_started = 0;
  session.audio_opened = 0;
}

void capture_close(void) {
  if (session.video_started) {
    log_close("video Stop", api.stop(session.video));
  }
  if (session.video_opened) {
    log_close("video Close", api.close(session.video));
  }
  if (session.initialized) {
    log_close("Terminate", api.terminate());
  }
  if (session.registered) {
    log_close("ChangeState STOP", api.change_state(AVCAP2_RESOURCE_ID, "STOP", NULL, getpid()));
    log_close("ClearCallback", api.clear_callback(AVCAP2_RESOURCE_ID));
  }
  session.video_started = 0;
  session.video_opened = 0;
  session.initialized = 0;
  session.registered = 0;
}

static int read_result(const char *step, int rc, size_t cap) {
  if (rc == RC_AGAIN || rc == 0) {
    return CAPTURE_EMPTY;
  }
  if (rc == RC_PROTECTED) {
    return CAPTURE_BLOCKED;
  }
  if (rc < 0 || (size_t)rc > cap) {
    capture_log("%s: 0x%08x", step, (unsigned)rc);
    return CAPTURE_LOST;
  }
  return rc;
}

int capture_read_video(void *frame, size_t cap, uint32_t *pts90k) {
  if (atomic_load(&grant) != GRANT_HELD) {
    capture_log("the system took the capture back");
    return CAPTURE_LOST;
  }
  uint8_t info[0x70] = {0};
  put64(info, 0, sizeof(info));
  int size = read_result("ReadVideo", api.read_video(session.video, frame, cap, info, 1), cap);
  if (size > 0) {
    uint64_t ticks_240khz = 0;
    memcpy(&ticks_240khz, info + 8, sizeof(ticks_240khz));
    *pts90k = (uint32_t)(ticks_240khz * 3u / 8u);
  }
  return size;
}

void capture_request_keyframe(void) {
  int rc = api.request_keyframe(session.video);
  if (rc < 0) {
    capture_log("RequestKeyFrame: 0x%08x", (unsigned)rc);
  }
}

int capture_open_audio(void) {
  uint8_t record[0x38] = {0};
  put64(record, 0, sizeof(record));
  put64(record, 8, 0x18);
  put32(record, 0x14, 2);
  put32(record, 0x1c, AVCAP2_RESOURCE_ID);
  put64(record, 0x20, 0x10);
  int rc = api.open_audio(&session.audio, record, 0);
  if (rc == 0) {
    session.audio_opened = 1;
    rc = api.start(session.audio);
  }
  if (rc != 0) {
    capture_log("audio capture: 0x%08x", (unsigned)rc);
    capture_close_audio();
    return rc;
  }
  session.audio_started = 1;
  return 0;
}

int capture_read_audio(void *pcm, size_t cap) {
  uint8_t info[0x10] = {0};
  put64(info, 0, sizeof(info));
  return read_result("ReadAudio", api.read_audio(session.audio, pcm, cap, info, 1), cap);
}
