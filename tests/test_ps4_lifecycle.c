/* Runs the PS4 daemon's real capture code and the real worker against a simulated Avcap. The daemon is a child process,
 * this process is SceRemotePlay. SceRemotePlay keeps one Avcap reference count for everything in it, so however the
 * daemon ends, that count has to be what it was before. A leftover breaks Remote Play until the console restarts. */
#include "common/process/inject.h"
#include "platform/ps4/capture/capture.h"
#include "platform/ps4/system/control.h"
#include "platform/ps4/system/credentials.h"
#include "platform/ps4/system/kernel_write.h"
#include "platform/ps4/system/layout.h"
#include "platform/ps4/worker/boot.h"
#include "platform/ps4/worker/remote.h"
#include <netinet/in.h>
#include <ps4/kernel.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define REJECTED ((int)0x80a70001)
#define FRAME 100000

static struct {
  int references; /* Avcap references held in SceRemotePlay, by anyone */
  uint32_t request; /* StaticInfo(21), global to the console */
  int buffers, open, started;
  int native_active; /* a Remote Play session is running */
  int reject_set, reject_open, reject_stop;
  int misuse; /* Avcap used without a reference or in the wrong order */
  pid_t daemon;
  const void *kill_in; /* kill the daemon while this call runs */
} * console;
static int boot_pipe[2];
static const char *scenario;
static uint8_t kernel[0x100];

#define CHECK(c)                                                                                                       \
  do {                                                                                                                 \
    if (!(c)) {                                                                                                        \
      fprintf(stderr, "%s: failed: %s (references=%d request=%u open=%d)\n", scenario, #c, console->references,        \
              console->request, console->open);                                                                       \
      _exit(1);                                                                                                        \
    }                                                                                                                  \
  } while (0)

/* Avcap, as SceRemotePlay sees it. */
static void enter(const void *fn) {
  if (console->kill_in != fn) return;
  kill(console->daemon, SIGKILL);
  console->kill_in = NULL;
}
static long avcap_init(void) {
  enter((void *)avcap_init);
  console->references++;
  return 0;
}
static long avcap_term(void) {
  if (console->references <= 0) console->misuse = 1;
  console->references--;
  return 0;
}
static long avcap_set_static(uint64_t type, const uint32_t *value, uint64_t size) {
  enter((void *)avcap_set_static);
  if (type != 0x15 || size != 4 || console->references <= 0) console->misuse = 1;
  if (console->reject_set) return REJECTED;
  console->request = *value;
  return 0;
}
static long avcap_open(uint64_t *handle, const uint32_t *params) {
  enter((void *)avcap_open);
  if (console->native_active) return PBS_PS4_BUSY;
  if (console->reject_open) return REJECTED;
  if (console->references <= 0 || console->open || params[0] != 7) console->misuse = 1;
  console->open = 1;
  *handle = 0x77;
  return 0;
}
static long avcap_start(uint64_t handle) {
  if (handle != 0x77 || !console->open) console->misuse = 1;
  console->started = 1;
  return 0;
}
static long avcap_stop(uint64_t handle) {
  if (handle != 0x77 || !console->started) console->misuse = 1;
  console->started = 0;
  return console->reject_stop ? REJECTED : 0;
}
static long avcap_close(uint64_t handle) {
  if (handle != 0x77 || !console->open || console->started) console->misuse = 1;
  console->open = 0;
  return 0;
}
static long avcap_read(uint64_t handle, uint8_t *out, uint64_t size, uint8_t *info, uint64_t flags) {
  enter((void *)avcap_read);
  if (handle != 0x77 || !console->started || size < FRAME || flags != 1) console->misuse = 1;
  if (console->native_active) return PBS_PS4_BUSY;
  memset(out, 0xab, FRAME);
  info[0x3f] = 0xcd;
  return FRAME;
}
static long avcap_info(uint64_t handle, uint64_t type, uint8_t *out, uint64_t size) {
  if (handle != 0x77 || size < 4) console->misuse = 1;
  out[0] = (uint8_t)type;
  return 4;
}
static long other(void) { return 0; }
static long remote_play_status(uint8_t *status) {
  *status = (uint8_t)console->native_active;
  return 0;
}
static void *target_malloc(size_t size) {
  console->buffers++;
  return malloc(size);
}
static void target_free(void *p) {
  console->buffers--;
  free(p);
}
static void native_session(int on) {
  console->native_active = on;
  console->references += on ? 1 : -1;
  console->request = on ? 3 : 0;
}

intptr_t pbs_resolve_in(pid_t pid, const char *module, const char *symbol) {
  (void)pid;
  (void)module;
  if (!strcmp(symbol, "sceVshAvcapReadVideo")) return (intptr_t)avcap_read;
  if (!strcmp(symbol, "sceVshAvcapGetInfo")) return (intptr_t)avcap_info;
  return (intptr_t)other;
}
intptr_t pbs_ps4_remote_play_status_fn(pid_t pid) {
  (void)pid;
  return (intptr_t)remote_play_status;
}
/* The injection itself needs a console. Hand the worker its context the way boot.c does and let it connect back. */
int pbs_ps4_worker_boot(pbs_inject_t *ctx, pbs_worker_link *link, FILE *log) {
  (void)ctx;
  (void)log;
  if (pbs_worker_link_open(link, 0)) return -1;
  struct sockaddr_in addr = {
      .sin_family = AF_INET, .sin_port = htons((uint16_t)link->port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
#ifdef __APPLE__
  addr.sin_len = sizeof addr;
#endif
  pbs_worker_remote_ctx remote = {
      .fn_socket = (uintptr_t)socket,
      .fn_connect = (uintptr_t)connect,
      .fn_recv = (uintptr_t)recv,
      .fn_send = (uintptr_t)send,
      .fn_close = (uintptr_t)close,
      .fn_sleep = (uintptr_t)usleep,
      .fn_setsockopt = (uintptr_t)setsockopt,
      .cookie = link->cookie,
      .fn_malloc = (uintptr_t)target_malloc,
      .fn_free = (uintptr_t)target_free,
      .fn_init = (uintptr_t)avcap_init,
      .fn_term = (uintptr_t)avcap_term,
      .fn_set_static = (uintptr_t)avcap_set_static,
      .fn_open = (uintptr_t)avcap_open,
      .fn_start = (uintptr_t)avcap_start,
      .fn_stop = (uintptr_t)avcap_stop,
      .fn_close_video = (uintptr_t)avcap_close,
      .fn_rp_status = (uintptr_t)remote_play_status,
  };
  memcpy(remote.addr, &addr, sizeof remote.addr);
  if (write(boot_pipe[1], &remote, sizeof remote) != sizeof remote) return -1;
  return pbs_worker_link_accept(link, 5000);
}

int pbs_inject_begin(const char *name, pbs_inject_t *ctx) {
  (void)name;
  memset(ctx, 0, sizeof *ctx);
  ctx->pid = 48;
  ctx->attached = 1;
  return 0;
}
void pbs_inject_end(pbs_inject_t *ctx) { ctx->attached = 0; }
int pbs_inject_read_at(pbs_inject_t *ctx, intptr_t addr, void *out, size_t len) {
  (void)ctx;
  (void)addr;
  (void)out;
  (void)len;
  return -1;
}
pid_t pbs_find_pid(const char *name) {
  (void)name;
  return 48;
}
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
uint32_t kernel_get_fw_version(void) { return 0x09000000; }
const pbs_ps4_firmware *pbs_ps4_firmware_find(uint32_t version) {
  static const pbs_ps4_firmware firmware = {
      .name = "simulated",
      .acmgr_offset = 0x10,
      .acmgr_signature_size = 3,
      .acmgr_signature = {0xb0, 1, 0xc3},
      .gates = {{0x20, {0x77, 0x1c}, {0xeb, 0x1c}, 2}, {0x30, {0x74, 0x08}, {0x90, 0x90}, 2}},
  };
  (void)version;
  return &firmware;
}
intptr_t pbs_ps4_layout_trap(pbs_ps4_layout_read read, void *opaque, intptr_t anchor) {
  (void)read;
  (void)opaque;
  return anchor;
}

static const uint32_t params[66] = {7};
static uint8_t frame[0x200000];

static void stream(void) {
  uint8_t info[0x40];
  CHECK(pbs_ps4_acquire() == 0 && console->references == 1 && console->request == 3);
  CHECK(pbs_ps4_open(params, sizeof params) == 0);
  CHECK(pbs_ps4_info(2, info, 128) == 4 && info[0] == 2);
  CHECK(pbs_ps4_start() == 0);
  CHECK(pbs_ps4_read(frame, sizeof frame, info) == FRAME && frame[0] == 0xab && frame[FRAME - 1] == 0xab);
  CHECK(info[0x3f] == 0xcd);
}

static void daemon_main(void) {
  FILE *log = getenv("LIFECYCLE_LOG") ? stderr : fopen("/dev/null", "w");
  const pbs_ps4_firmware *fw = pbs_ps4_firmware_find(kernel_get_fw_version());
  memcpy(kernel + fw->acmgr_offset, fw->acmgr_signature, fw->acmgr_signature_size);
  for (unsigned i = 0; i < PBS_PS4_GATE_COUNT; i++) memcpy(kernel + fw->gates[i].offset, fw->gates[i].before, fw->gates[i].size);
  uint8_t before[sizeof kernel];
  memcpy(before, kernel, sizeof before);

  CHECK(pbs_ps4_capture_begin(log) == 0);
  CHECK(!memcmp(before, kernel, sizeof before)); /* patched only while attaching */
  CHECK(console->references == 0 && console->request == 0);

  if (!strcmp(scenario, "stream-and-exit")) {
    stream();
  } else if (!strcmp(scenario, "reopen")) {
    stream();
    for (int i = 0; i < 3; i++) {
      CHECK(pbs_ps4_close() == 0 && !console->open && console->references == 1);
      CHECK(pbs_ps4_open(params, sizeof params) == 0 && pbs_ps4_start() == 0);
    }
  } else if (!strcmp(scenario, "killed-idle")) {
    raise(SIGKILL);
  } else if (!strcmp(scenario, "killed-streaming")) {
    stream();
    raise(SIGKILL);
  } else if (!strncmp(scenario, "killed-in-", 10)) {
    console->kill_in = !strcmp(scenario, "killed-in-init")      ? (void *)avcap_init
                       : !strcmp(scenario, "killed-in-request") ? (void *)avcap_set_static
                       : !strcmp(scenario, "killed-in-open")    ? (void *)avcap_open
                                                                : (void *)avcap_read;
    stream();
    CHECK(!"killed");
  } else if (!strcmp(scenario, "request-rejected")) {
    console->reject_set = 1;
    CHECK(pbs_ps4_acquire() == REJECTED && console->references == 0);
  } else if (!strcmp(scenario, "open-rejected")) {
    console->reject_open = 1;
    CHECK(pbs_ps4_acquire() == 0 && pbs_ps4_open(params, sizeof params) == REJECTED);
  } else if (!strcmp(scenario, "stop-rejected")) {
    stream();
    console->reject_stop = 1;
    /* Reported, and the rest is still given back. */
    CHECK(pbs_ps4_release(0) == REJECTED && console->references == 0 && console->request == 0);
  } else if (!strcmp(scenario, "remote-play-first")) {
    native_session(1);
    CHECK(pbs_ps4_acquire() == PBS_PS4_BUSY && console->references == 1);
  } else if (!strcmp(scenario, "remote-play-takes-over")) {
    uint8_t info[0x40], active = 0;
    stream();
    for (int i = 0; i < 3; i++) {
      native_session(1);
      CHECK(pbs_ps4_read(frame, sizeof frame, info) == PBS_PS4_BUSY);
      CHECK(pbs_ps4_release(1) == 0 && console->references == 1 && console->request == 3);
      CHECK(pbs_ps4_remoteplay_status(&active) == 0 && active == 1);
      native_session(0);
      CHECK(pbs_ps4_remoteplay_status(&active) == 0 && active == 0);
      stream();
    }
  } else if (!strcmp(scenario, "remote-play-then-killed")) {
    stream();
    native_session(1);
    raise(SIGKILL);
  } else {
    CHECK(!"known scenario");
  }
  pbs_ps4_capture_end();
}

int main(void) {
  static const char *const scenarios[] = {
      "stream-and-exit",   "reopen",         "killed-idle",      "killed-streaming",       "killed-in-init",
      "killed-in-request", "killed-in-open", "killed-in-read",   "request-rejected",       "open-rejected",
      "stop-rejected",     "remote-play-first", "remote-play-takes-over", "remote-play-then-killed"};
  int failed = 0;
  alarm(60);
  console = mmap(NULL, sizeof *console, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  if (console == MAP_FAILED) return 1;
  for (size_t i = 0; i < sizeof scenarios / sizeof scenarios[0]; i++) {
    scenario = scenarios[i];
    memset(console, 0, sizeof *console);
    if (pipe(boot_pipe)) return 1;
    pid_t child = fork();
    if (child < 0) return 1;
    if (child == 0) {
      console->daemon = getpid();
      daemon_main();
      _exit(0);
    }
    close(boot_pipe[1]);
    pbs_worker_remote_ctx remote;
    if (read(boot_pipe[0], &remote, sizeof remote) == sizeof remote) pbs_worker_remote_main(&remote);
    close(boot_pipe[0]);
    int status = -1, native = console->native_active;
    waitpid(child, &status, 0);
    int ended = strncmp(scenario, "killed", 6) && !strstr(scenario, "then-killed") ? status == 0 : WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
    if (!ended || console->references != native || console->request != (native ? 3u : 0u) || console->open ||
        console->started || console->buffers || console->misuse) {
      fprintf(stderr, "PS4 lifecycle: %s failed: status=%x references=%d request=%u open=%d started=%d buffers=%d misuse=%d\n",
              scenario, status, console->references, console->request, console->open, console->started, console->buffers,
              console->misuse);
      failed = 1;
    }
  }
  if (!failed) puts("PS4 lifecycle tests passed.");
  return failed;
}
