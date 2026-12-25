// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/ps4/capture/capture.h"
#include <dlfcn.h>
#include <string.h>
#include "capture_quality.h"
#include "common/process/inject.h"
#include "platform/ps4/system/control.h"
#include "platform/ps4/worker/boot.h"
#include "platform/ps4/worker/remote.h"

#define CALL_TIMEOUT_MS 4000
#define META_SIZE 0x40u
/* Scratch layout in the worker. OPEN takes its request from offset 0. */
#define INFO_OFF 0x300u
#define INFO_SIZE 0x100u
#define META_OFF 0x600u

static FILE *report;
static pbs_worker_link worker = {.listen_fd = -1, .fd = -1};
static uint64_t scratch, buffer, handle;
static uint64_t fn_read, fn_info, fn_set_info, fn_static, fn_status;

static int call(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
  int64_t result = -1;
  if (!fn || pbs_worker_link_call(&worker, fn, (uint64_t[6]){a0, a1, a2, a3, a4, 0}, &result, CALL_TIMEOUT_MS))
    return -1;
  return (int)result;
}
static int put(uint64_t offset, const void *data, size_t size) {
  return pbs_worker_link_write(&worker, scratch + offset, data, (uint32_t)size, CALL_TIMEOUT_MS);
}
static int get(uint64_t address, void *data, size_t size) {
  return pbs_worker_link_copy(&worker, address, data, (uint32_t)size, CALL_TIMEOUT_MS);
}
static int session(uint32_t cmd, uint64_t arg) {
  int64_t result = -1;
  return pbs_worker_link_session(&worker, cmd, arg, &result) ? -1 : (int)result;
}

/* Asked from our own process, before SceRemotePlay is touched. */
static int remote_play_running(void) {
  unsigned char active = 0;
  void *lib = dlopen("/system/common/lib/libSceSystemService.sprx", RTLD_LAZY);
  if (!lib) lib = dlopen("libSceSystemService.sprx", RTLD_LAZY);
  int (*status)(unsigned char *) =
      lib ? (int (*)(unsigned char *))dlsym(lib, "sceShellCoreUtilGetRemotePlayStatus") : NULL;
  if (!status) fprintf(report, "Remote Play status unavailable before attach\n");
  if (status && status(&active) < 0) active = 0;
  if (lib) dlclose(lib);
  return active != 0;
}

static uint64_t resolve_avcap(pid_t pid, const char *symbol) {
  uint64_t fn = (uint64_t)pbs_resolve_in(pid, "libSceAvcap.sprx", symbol);
  if (!fn) fprintf(report, "%s unresolved\n", symbol);
  return fn;
}

int pbs_ps4_capture_begin(FILE *log) {
  report = log;
  if (remote_play_running()) return PBS_PS4_BUSY;
  if (pbs_ps4_control_start_worker(&worker, log)) return -1;
  pid_t pid = pbs_find_pid("SceRemotePlay");
  fn_read = resolve_avcap(pid, "sceVshAvcapReadVideo");
  fn_info = resolve_avcap(pid, "sceVshAvcapGetInfo");
  fn_set_info = resolve_avcap(pid, "sceVshAvcapSetInfo");
  fn_static = resolve_avcap(pid, "sceVshAvcapGetStaticInfo");
  fn_status = (uint64_t)pbs_ps4_remote_play_status_fn(pid);
  if (!fn_read || !fn_info || !fn_set_info || pbs_worker_link_scratch(&worker, &scratch)) {
    pbs_ps4_capture_end();
    return -1;
  }
  return 0;
}

int pbs_ps4_capture_end(void) {
  int rc = 0;
  if (worker.fd >= 0) {
    rc = pbs_worker_link_exit(&worker);
    pbs_worker_link_close(&worker);
  }
  buffer = handle = 0;
  if (pbs_ps4_gates_restore(report)) rc = -1;
  return rc;
}

int pbs_ps4_acquire(void) {
  int64_t result = -1;
  if (pbs_worker_link_session(&worker, PBS_WORKER_CMD_ACQUIRE, 0, &result)) return -1;
  if (result <= 0) return result ? (int)result : -1;
  buffer = (uint64_t)result;
  return 0;
}

int pbs_ps4_release(int yield) {
  buffer = handle = 0;
  return session(PBS_WORKER_CMD_RELEASE, (uint64_t)yield);
}

int pbs_ps4_open(const uint32_t *params, size_t size) {
  int64_t result = -1;
  if (put(0, params, size) || pbs_worker_link_session(&worker, PBS_WORKER_CMD_OPEN, 0, &result)) return -1;
  if (result <= 0) return result ? (int)result : -1;
  handle = (uint64_t)result;
  return 0;
}

int pbs_ps4_start(void) { return session(PBS_WORKER_CMD_START, 0); }

int pbs_ps4_close(void) {
  handle = 0;
  return session(PBS_WORKER_CMD_CLOSE, 0);
}

int pbs_ps4_read(void *out, size_t size, void *info) {
  static const unsigned char empty[META_SIZE];
  if (!handle || size < PBS_WORKER_FRAME_CAPACITY || put(META_OFF, empty, sizeof empty)) return -1;
  /* Flag 1 never waits: a blocking read has no safe way to be cancelled. */
  int length = call(fn_read, handle, buffer, PBS_WORKER_FRAME_CAPACITY, scratch + META_OFF, 1);
  if ((uint32_t)length == 0x80a70002u) return 0; /* no packet yet */
  if (length <= 0) return length;
  if ((uint32_t)length > PBS_WORKER_FRAME_CAPACITY || get(buffer, out, (size_t)length) ||
      get(scratch + META_OFF, info, META_SIZE))
    return -1;
  return length;
}

int pbs_ps4_info(unsigned type, void *out, size_t size) {
  static const unsigned char empty[INFO_SIZE];
  if (!handle || size > INFO_SIZE || put(INFO_OFF, empty, size)) return -1;
  int length = call(fn_info, handle, type, scratch + INFO_OFF, size, 0);
  /* SPS and PPS return their size; fixed-size queries return 0. */
  size_t copied = length > 0 ? (size_t)length : size;
  if (length < 0) return length;
  return copied > size || get(scratch + INFO_OFF, out, copied) ? -1 : length;
}

int pbs_ps4_keyframe(void) {
  /* RemotePlay +2fb073 requests an intra frame using info type 3. */
  return handle ? call(fn_set_info, handle, 3, 0, 0, 0) : -1;
}

int pbs_ps4_set_bitrate(int bitrate_kbps, int fps) {
  uint32_t payload[PS4_CAPTURE_BITRATE_SETINFO_WORDS];
  if (!handle || ps4_capture_build_bitrate_setinfo(payload, bitrate_kbps, fps) ||
      put(INFO_OFF, payload, sizeof payload))
    return -1;
  return call(fn_set_info, handle, 5, scratch + INFO_OFF, 0x2c, 0);
}

int pbs_ps4_static_info(unsigned type, void *out, size_t size) {
  static const unsigned char empty[INFO_SIZE];
  if (size > INFO_SIZE || put(INFO_OFF, empty, size)) return -1;
  int rc = call(fn_static, type, scratch + INFO_OFF, size, 0, 0);
  return rc >= 0 && get(scratch + INFO_OFF, out, size) ? -1 : rc;
}

int pbs_ps4_remoteplay_status(unsigned char *status) {
  static const unsigned char unknown = 0xff;
  if (put(INFO_OFF, &unknown, 1)) return -1;
  int rc = call(fn_status, scratch + INFO_OFF, 0, 0, 0, 0);
  return get(scratch + INFO_OFF, status, 1) ? -1 : rc;
}
