// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/ps4/system/handover.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t shutdown_requested;

static const int handled[] = {SIGTERM, SIGINT, SIGHUP};
#define HANDLED (sizeof(handled) / sizeof(handled[0]))
static struct sigaction previous[HANDLED];
static int installed;

/* oc_handover() recognizes this function in a running daemon by its machine code. Keep it a single
 * store to a variable of this file; scripts/build-ps4.sh checks the result. */
__attribute__((noinline)) static void oc_handle_shutdown_signal(int sig) {
  (void)sig;
  shutdown_requested = 1;
}
int oc_shutdown_requested(void) { return shutdown_requested != 0; }
void oc_shutdown_request(void) { shutdown_requested = 1; }

void oc_shutdown_handlers_install(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = oc_handle_shutdown_signal;
  sigemptyset(&sa.sa_mask);
  for (size_t i = 0; i < HANDLED; i++) sigaction(handled[i], &sa, &previous[i]);
  installed = 1;
}

void oc_shutdown_handlers_restore(void) {
  if (!installed) return;
  for (size_t i = 0; i < HANDLED; i++) {
    struct sigaction now;
    if (sigaction(handled[i], NULL, &now) == 0 && now.sa_handler == oc_handle_shutdown_signal)
      sigaction(handled[i], &previous[i], NULL);
  }
  installed = 0;
}

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* 0 for a 200 answer, 1 when nothing listens there, 2 for any other HTTP answer, -1 when something accepted
 * the connection but did not answer. */
static int get(int port, const char *path, char *out, size_t cap) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct timeval tv = {2, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                          .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
    close(fd);
    return 1;
  }
  char request[96];
  int n = snprintf(request, sizeof(request), "GET %s HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n", path);
  size_t got = 0;
  if (send(fd, request, (size_t)n, 0) == n) {
    ssize_t r;
    while (got + 1 < cap && (r = recv(fd, out + got, cap - 1 - got, 0)) > 0) got += (size_t)r;
  }
  close(fd);
  out[got] = '\0';
  if (strncmp(out, "HTTP/", 5) != 0) return -1;
  return strstr(out, " 200 ") ? 0 : 2;
}

/* The capture log ends with the exit line, after every thread has been joined. */
static int log_ended(const char *path, int *released) {
  static char tail[2048];
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  if (fseek(f, -(long)(sizeof(tail) - 1), SEEK_END) != 0) rewind(f);
  size_t n = fread(tail, 1, sizeof(tail) - 1, f);
  fclose(f);
  tail[n] = '\0';
  *released = strstr(tail, "Capture end -> 00000000\n") != NULL;
  return strstr(tail, "\nSUMMARY ") != NULL;
}

/* BinLoader runs every payload inside one process, so the daemon's handler can be called directly.
 * Signalling the process instead would end BinLoader too if nothing handled the signal. */
static void (*running_handler(void))(int) {
#ifdef OC_HANDOVER_HOST_TEST /* other compilers produce other machine code */
  struct sigaction host;
  return sigaction(SIGTERM, NULL, &host) || host.sa_handler == SIG_DFL ? NULL : host.sa_handler;
#else
  static const unsigned char head[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0xc7, 0x05};
  static const unsigned char tail[] = {0x01, 0x00, 0x00, 0x00, 0x5d, 0xc3};
  struct sigaction sa;
  unsigned char code[sizeof(head) + 4 + sizeof(tail)];
  if (sigaction(SIGTERM, NULL, &sa) || sa.sa_handler == SIG_DFL || sa.sa_handler == SIG_IGN) return NULL;
  /* The handler of a payload that is gone may point nowhere; a pipe reports that instead of crashing. */
  int fd[2];
  if (pipe(fd)) return NULL;
  int same = write(fd[1], (const void *)(uintptr_t)sa.sa_handler, sizeof(code)) == (ssize_t)sizeof(code) &&
             read(fd[0], code, sizeof(code)) == (ssize_t)sizeof(code) && !memcmp(code, head, sizeof(head)) &&
             !memcmp(code + sizeof(head) + 4, tail, sizeof(tail));
  close(fd[0]);
  close(fd[1]);
  return same ? sa.sa_handler : NULL;
#endif
}

/* Up to v01.08-rc.1 a daemon left its handler behind, pointing into code that is gone. */
static void remove_handler(void (*handler)(int)) {
  for (size_t i = 0; i < HANDLED; i++) {
    struct sigaction now;
    if (sigaction(handled[i], NULL, &now) == 0 && now.sa_handler == handler) signal(handled[i], SIG_DFL);
  }
}

oc_handover_result oc_handover(const oc_handover_options *o) {
  char status[2048], media[2048], build[64];
  int port = 0;
  int unanswered = 0;
  for (int attempt = 0; attempt < 3 && !port; attempt++) {
    unanswered = 0;
    for (int p = o->port; p < o->port + o->ports && !port; p++) {
      int rc = get(p, "/rtmp/status", status, sizeof(status));
      if (rc == 0 && strstr(status, "\"active\":")) port = p;
      else if (rc < 0) unanswered = 1;
    }
    if (!port && unanswered && attempt < 2) usleep(200000);
  }
  /* A listener that accepted the connection but did not answer is not proof
   * that no daemon is running. Starting anyway can truncate its capture log
   * and open a second capture. */
  if (!port) return unanswered ? OC_HANDOVER_FAILED : OC_HANDOVER_CLEAR;
  snprintf(build, sizeof(build), "\"build\":\"%s\"", o->build);
  if (strstr(status, build)) return OC_HANDOVER_SAME;
  if (get(port, "/status.json", media, sizeof(media)) != 0) return OC_HANDOVER_UNSUPPORTED;
  if (strstr(status, "\"active\":true") || strstr(media, "\"recording\":true")) return OC_HANDOVER_BUSY;
  if (o->remote_play()) return OC_HANDOVER_REMOTE_PLAY;
  void (*end)(int) = running_handler();
  if (!end) return OC_HANDOVER_UNSUPPORTED;
  end(SIGTERM);
  int released = 0;
  for (uint64_t began = now_ms(); now_ms() - began < o->timeout_ms; usleep(100000)) {
    if (!log_ended(o->log, &released) || get(port, "/rtmp/status", status, sizeof(status)) != 1) continue;
    remove_handler(end);
    usleep(500000); /* its main thread still has to return to the loader */
    return released ? OC_HANDOVER_CLEAR : OC_HANDOVER_FAILED;
  }
  return OC_HANDOVER_FAILED;
}
