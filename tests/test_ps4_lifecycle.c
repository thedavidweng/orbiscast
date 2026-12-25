/* Runs the PS4 daemon's real capture lifecycle (the patched PBS-Payload sources) against a simulated SceRemotePlay.
 * SceRemotePlay keeps one Avcap reference count for everything in its process, so whatever happens, the daemon has to
 * leave that count as it found it. A leftover reference breaks Remote Play until the console restarts.
 * scripts/build-release.sh runs this on every build. */
#include "common/process/inject.h"
#include "platform/ps4/capture/capture.h"
#include "platform/ps4/capture/remote.h"
#include "platform/ps4/system/control.h"
#include "platform/ps4/worker/boot.h"
#include <ps4/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { INIT = 0x1000, TERM = 0x1010, SET_STATIC = 0x1020, STATUS = 0x1030, ALLOC = 0x1040, OTHER = 0x1050 };
#define REJECTED ((long)(int32_t)0x80a70001)

static int references;    /* Avcap references held in SceRemotePlay, by anyone */
static uint32_t request;  /* StaticInfo(21), global to the console */
static int native_active; /* a Remote Play session is running */
static int reject_set;
static int timeout_set;
static uint8_t target[0x4000]; /* scratch memory in SceRemotePlay */
static uint8_t kernel[0x1000000];

#define CHECK(c)                                                                        \
  do {                                                                                  \
    if (!(c)) {                                                                         \
      fprintf(stderr, "%s: failed: %s (references=%d)\n", scenario, #c, references);    \
      exit(1);                                                                          \
    }                                                                                   \
  } while (0)

static void native_session_starts(void) {
  native_active = 1;
  references++;
  request = 3;
}

static void native_session_ends(void) {
  native_active = 0;
  request = 0;
  references--;
}

long pbs_inject_call_fast(pbs_inject_t *ctx, intptr_t fn, const uint64_t args[6]) {
  (void)ctx;
  if (fn == INIT) {
    references++;
  } else if (fn == TERM) {
    references--;
  } else if (fn == SET_STATIC) {
    if (timeout_set) return PBS_CALL_TIMEOUT;
    if (reject_set || references <= 0) return REJECTED;
    memcpy(&request, target + args[1], sizeof request);
  } else if (fn == STATUS) {
    target[args[0]] = (uint8_t)native_active;
  } else if (fn == ALLOC) {
    return 0x100000;
  }
  return 0;
}

intptr_t pbs_resolve_in(pid_t pid, const char *module, const char *symbol) {
  (void)pid;
  (void)module;
  if (!strcmp(symbol, "sceVshAvcapInit")) return INIT;
  if (!strcmp(symbol, "sceVshAvcapTerm")) return TERM;
  if (!strcmp(symbol, "sceVshAvcapSetStaticInfo")) return SET_STATIC;
  if (!strcmp(symbol, "sceShellCoreUtilGetRemotePlayStatus")) return STATUS;
  if (!strcmp(symbol, "malloc")) return ALLOC;
  return OTHER;
}

int pbs_inject_begin_preferred(const char *name, pbs_inject_t *ctx, intptr_t page) {
  (void)name;
  (void)page;
  memset(ctx, 0, sizeof *ctx);
  ctx->pid = 48;
  ctx->attached = 1;
  ctx->scratch = 0x1000;
  ctx->scratch_len = 0x1000;
  return 0;
}
void pbs_inject_end(pbs_inject_t *ctx) { ctx->attached = 0; }
int pbs_inject_ensure_stopped(pbs_inject_t *ctx) { (void)ctx; return 0; }
int pbs_inject_revalidate_scratch(pbs_inject_t *ctx) { (void)ctx; return 0; }
int pbs_inject_resume(pbs_inject_t *ctx) { (void)ctx; return 0; }
long pbs_inject_call(pbs_inject_t *ctx, intptr_t fn, const uint64_t args[6]) { return pbs_inject_call_fast(ctx, fn, args); }
int pbs_inject_write_at(pbs_inject_t *ctx, intptr_t addr, const void *in, size_t len) {
  (void)ctx;
  memcpy(target + addr, in, len);
  return 0;
}
int pbs_inject_read_at(pbs_inject_t *ctx, intptr_t addr, void *out, size_t len) {
  (void)ctx;
  memcpy(out, target + addr, len);
  return 0;
}
int pbs_inject_write(pbs_inject_t *ctx, const void *in, size_t len) { return pbs_inject_write_at(ctx, ctx->scratch, in, len); }
uint64_t pbs_process_birth_epoch(pid_t pid) { (void)pid; return 1234; }
int pbs_ps4_worker_boot(pbs_inject_t *ctx, FILE *log) {
  (void)log;
  ctx->attached = 0;
  ctx->worker = 1;
  return 0;
}
int pbs_ps4_worker_shutdown(void) { return 0; }
int pbs_ps4_cred_elevate(FILE *log) { (void)log; return 0; }
int pbs_ps4_cred_restore(FILE *log) { (void)log; return 0; }
int pbs_ps4_kernel_write_init(FILE *log) { (void)log; return 0; }
int kernel_copyout(intptr_t address, void *data, size_t size) {
  memcpy(data, kernel + (address - KERNEL_ADDRESS_IMAGE_BASE), size);
  return 0;
}
int kernel_copyin(const void *data, intptr_t address, size_t size) {
  memcpy(kernel + (address - KERNEL_ADDRESS_IMAGE_BASE), data, size);
  return 0;
}
int kernel_dynlib_handle(pid_t pid, const char *name, uint32_t *handle) { (void)pid; (void)name; (void)handle; return -1; }

static void load_kernel_image(void) {
  const pbs_ps4_firmware *fw = pbs_ps4_firmware_find(kernel_get_fw_version());
  memcpy(kernel + fw->acmgr_offset, fw->acmgr_signature, fw->acmgr_signature_size);
  for (unsigned i = 0; i < PBS_PS4_GATE_COUNT; i++) memcpy(kernel + fw->gates[i].offset, fw->gates[i].before, fw->gates[i].size);
}

/* The daemon keeps its state in statics, so each scenario runs in its own process. */
int main(int argc, char **argv) {
  const char *scenario = argc > 1 ? argv[1] : "";
  FILE *log = getenv("LIFECYCLE_LOG") ? stderr : fopen("/dev/null", "w");
  load_kernel_image();
  static uint8_t before[sizeof kernel];
  memcpy(before, kernel, sizeof before);

  int expected_references = 0;
  uint32_t expected_request = 0;
  CHECK(pbs_ps4_capture_begin(log) == 0);
  if (!strcmp(scenario, "clean-exit")) {
    CHECK(pbs_ps4_init() == 0 && references == 1 && request == 3);
    CHECK(pbs_ps4_term() == 0);
  } else if (!strcmp(scenario, "request-rejected")) {
    reject_set = 1;
    CHECK(pbs_ps4_init() < 0);
  } else if (!strcmp(scenario, "release-rejected")) {
    CHECK(pbs_ps4_init() == 0);
    reject_set = 1;
    expected_request = 3;
    CHECK(pbs_ps4_term() < 0);
  } else if (!strcmp(scenario, "request-timeout")) {
    /* Nobody knows what the call did, so nothing may be undone. */
    timeout_set = 1;
    expected_references = 1;
    CHECK(pbs_ps4_init() < 0);
  } else if (!strcmp(scenario, "standby-resume")) {
    CHECK(pbs_ps4_init() == 0);
    for (int i = 0; i < 3; i++) {
      native_session_starts();
      native_session_ends();
      reject_set = 1; /* not ready right after the session */
      CHECK(pbs_ps4_remote_reacquire() < 0);
      reject_set = 0;
      CHECK(pbs_ps4_remote_reacquire() == 0 && references == 1 && request == 3);
    }
    CHECK(pbs_ps4_term() == 0);
  } else if (!strcmp(scenario, "exit-during-remote-play")) {
    CHECK(pbs_ps4_init() == 0);
    native_session_starts();
    expected_references = 1; /* the session's own */
    expected_request = 3;
    pbs_ps4_term();
  } else {
    fprintf(stderr, "unknown scenario\n");
    return 2;
  }
  pbs_ps4_capture_end();
  CHECK(references == expected_references);
  CHECK(request == expected_request);
  CHECK(!memcmp(before, kernel, sizeof before));
  return 0;
}
