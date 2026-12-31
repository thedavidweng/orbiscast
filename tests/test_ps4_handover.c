/* Replaces a running daemon by a newer one inside one process, see ADR 0006. Each daemon is a library
 * that is unloaded as soon as it returns: a thread or signal handler it leaves behind crashes the test. */
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "platform/ps4/system/handover.h"

#define PORT 27640
#define LOG "build/handover.log"
#define CHECK(x) \
  do { \
    if (!(x)) { \
      fprintf(stderr, "handover: %s:%d: %s\n", __func__, __LINE__, #x); \
      exit(1); \
    } \
  } while (0)

typedef int (*run_fn)(const oc_handover_options *, int, int, volatile int *);
typedef struct {
  const char *library;
  int release_fails, leave_handler;
  volatile int ready, result, returned;
  pthread_t thread;
} instance;

static int remote_play;
static int remote_play_running(void) { return remote_play; }
static void original_handler(int sig) { (void)sig; }

static void *run(void *arg) {
  instance *d = arg;
  const oc_handover_options options = {
      .port = PORT, .ports = 10, .log = LOG, .remote_play = remote_play_running, .timeout_ms = 5000};
  void *library = dlopen(d->library, RTLD_NOW | RTLD_LOCAL);
  CHECK(library);
  run_fn daemon_run = (run_fn)dlsym(library, "daemon_run");
  CHECK(daemon_run);
  d->result = daemon_run(&options, d->release_fails, d->leave_handler, &d->ready);
  CHECK(dlclose(library) == 0);
  d->returned = 1;
  return NULL;
}
static void start(instance *d, const char *library) {
  d->library = library;
  CHECK(pthread_create(&d->thread, NULL, run, d) == 0);
  while (!d->ready && !d->returned) usleep(10000);
}
static void finish(instance *d) { CHECK(pthread_join(d->thread, NULL) == 0); }

static int dial(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) return fd;
  close(fd);
  return -1;
}
static void request(const char *method, const char *path, const char *body, char *out, size_t cap) {
  char text[512];
  int fd = dial(PORT);
  CHECK(fd >= 0);
  int n = snprintf(text, sizeof(text), "%s %s HTTP/1.0\r\nContent-Length: %zu\r\n\r\n%s", method, path, strlen(body), body);
  CHECK(send(fd, text, (size_t)n, 0) == n);
  size_t got = 0;
  ssize_t r;
  while (got + 1 < cap && (r = recv(fd, out + got, cap - 1 - got, 0)) > 0) got += (size_t)r;
  out[got] = '\0';
  close(fd);
}
static void stop_last(instance *d) {
  struct sigaction sa;
  CHECK(sigaction(SIGTERM, NULL, &sa) == 0 && sa.sa_handler != original_handler && sa.sa_handler != SIG_DFL);
  sa.sa_handler(SIGTERM);
  finish(d);
  CHECK(dial(PORT) < 0);
}
static void (*handler(void))(int) {
  struct sigaction sa;
  CHECK(sigaction(SIGTERM, NULL, &sa) == 0);
  return sa.sa_handler;
}

#define A "build/handover-a.so"
#define B "build/handover-b.so"
static char answer[4096];

static void replaces_repeatedly(void) {
  instance d[6] = {{0}};
  start(&d[0], A);
  CHECK(d[0].ready == PORT);
  for (int i = 1; i < 6; i++) {
    int viewer = dial(PORT), half = dial(PORT); /* one watches, one never finishes its request */
    CHECK(send(viewer, "GET /frames HTTP/1.0\r\n\r\n", 24, 0) == 24 && send(half, "GET /", 5, 0) == 5);
    start(&d[i], i % 2 ? B : A);
    CHECK(d[i].ready == PORT);
    finish(&d[i - 1]);
    CHECK(d[i - 1].result == 0);
    request("GET", "/rtmp/status", "", answer, sizeof(answer));
    CHECK(strstr(answer, i % 2 ? "\"build\":\"b\"" : "\"build\":\"a\""));
    close(viewer);
    close(half);
  }
  stop_last(&d[5]);
  CHECK(handler() == original_handler);
}

static void refuses(void) {
  instance old = {0}, same = {0}, busy = {0}, rp = {0}, now = {0};
  start(&old, A);
  start(&same, A);
  finish(&same);
  CHECK(same.result == OC_HANDOVER_SAME);

  /* Nothing listens at this address, so the broadcast keeps reconnecting. */
  request("POST", "/rtmp/start", "rtmp://127.0.0.1:9/live/test", answer, sizeof(answer));
  CHECK(strstr(answer, "\"ok\":true"));
  start(&busy, B);
  finish(&busy);
  CHECK(busy.result == OC_HANDOVER_BUSY);
  request("POST", "/rtmp/stop", "", answer, sizeof(answer));

  request("POST", "/record/start", "", answer, sizeof(answer));
  instance recording = {0};
  start(&recording, B);
  finish(&recording);
  CHECK(recording.result == OC_HANDOVER_BUSY);
  request("POST", "/record/stop", "", answer, sizeof(answer));

  remote_play = 1;
  start(&rp, B);
  finish(&rp);
  CHECK(rp.result == OC_HANDOVER_REMOTE_PLAY);
  remote_play = 0;

  request("GET", "/rtmp/status", "", answer, sizeof(answer));
  CHECK(strstr(answer, "\"build\":\"a\"")); /* refusing changes nothing */
  start(&now, B);
  finish(&old);
  CHECK(now.ready == PORT);
  stop_last(&now);
}

static void old_release_leaves_its_handler(void) {
  instance old = {.leave_handler = 1}, now = {0};
  start(&old, A);
  start(&now, B);
  finish(&old);
  CHECK(now.ready == PORT);
  stop_last(&now);
  CHECK(handler() == SIG_DFL);
  signal(SIGTERM, original_handler);
}

static void failed_release_starts_nothing(void) {
  instance old = {.release_fails = 1}, now = {0};
  start(&old, A);
  start(&now, B);
  finish(&old);
  finish(&now);
  CHECK(now.result == OC_HANDOVER_FAILED && !now.ready && dial(PORT) < 0);
}

/* Another program on the first port: answers every request with `reply`, or closes without one like a busy daemon. */
static int stub_fd;
static void *stub(void *reply) {
  int fd;
  while ((fd = accept(stub_fd, NULL, NULL)) >= 0) {
    char in[256];
    CHECK(recv(fd, in, sizeof(in), 0) > 0);
    if (reply) CHECK(send(fd, reply, strlen(reply), 0) > 0);
    close(fd);
  }
  return NULL;
}
static oc_handover_result handover_beside(const char *reply) {
  const oc_handover_options o = {
      .port = PORT, .ports = 10, .log = LOG, .build = "b", .remote_play = remote_play_running, .timeout_ms = 5000};
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  int yes = 1;
  pthread_t thread;
  stub_fd = socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(stub_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  CHECK(bind(stub_fd, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(stub_fd, 8) == 0);
  CHECK(pthread_create(&thread, NULL, stub, (void *)reply) == 0);
  oc_handover_result result = oc_handover(&o);
  CHECK(pthread_cancel(thread) == 0 && pthread_join(thread, NULL) == 0);
  close(stub_fd);
  return result;
}
static void other_programs_on_the_port(void) {
  CHECK(handover_beside("HTTP/1.0 404 Not Found\r\n\r\n") == OC_HANDOVER_CLEAR);
  CHECK(handover_beside("HTTP/1.0 200 OK\r\n\r\nhello") == OC_HANDOVER_CLEAR);
  CHECK(handover_beside(NULL) == OC_HANDOVER_FAILED); /* could be a daemon that is too busy to answer */
}

int main(void) {
  alarm(60);
  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, original_handler);
  replaces_repeatedly();
  refuses();
  old_release_leaves_its_handler();
  failed_release_starts_nothing();
  other_programs_on_the_port();
  puts("PS4 handover tests passed.");
  return 0;
}
