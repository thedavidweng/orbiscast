#include "../ps5/capture.h"
#include "../src/avcap2_record.h"

#include <assert.h>
#include <stdarg.h>
#include <string.h>

#include <ps5/kernel.h>

/* A console that grants capture, plays the part of Avcap2 and counts what stays open. */
static struct {
  int (*callback)(int id, int event, const uint8_t *data);
  int granted;
  int initialized;
  int open_handles;
  int started_handles;
  uint32_t output_mode;
  int not_active_opens;
  int open_rc;
  int read_rc;
  uint32_t firmware;
} console;

static uint32_t word(const uint8_t *p, size_t at) {
  uint32_t v;
  memcpy(&v, p + at, sizeof(v));
  return v;
}

static int fake_set_callback(int id, int (*callback)(int, int, const uint8_t *), void *user) {
  (void)user;
  assert(id == AVCAP2_RESOURCE_ID && !console.callback);
  console.callback = callback;
  return 0;
}

static int fake_clear_callback(int id) {
  assert(id == AVCAP2_RESOURCE_ID && !console.granted);
  console.callback = NULL;
  return 0;
}

static int fake_change_state(int id, const char *state, void *data, int pid) {
  (void)data;
  (void)pid;
  console.granted = strcmp(state, "RUNNING") == 0;
  if (console.granted) {
    uint8_t yes = 1;
    console.callback(id, 1, &yes);
  }
  return 0;
}

static int fake_list(int32_t active[32]) {
  active[3] = console.granted ? AVCAP2_RESOURCE_ID : 0;
  return 0;
}

static int fake_initialize(void) {
  console.initialized++;
  return 0;
}

static int fake_terminate(void) {
  assert(console.open_handles == 0);
  console.initialized--;
  return 0;
}

static int fake_output_mode(int *mode) {
  *mode = (int)console.output_mode;
  return 0;
}

static int fake_open_video(intptr_t *handle, const void *record, uint8_t flag) {
  (void)flag;
  assert(console.initialized == 1 && console.granted);
  if (console.open_rc) {
    return console.open_rc;
  }
  if (console.not_active_opens > 0) {
    console.not_active_opens--;
    console.output_mode = 0x144; /* a title starts and changes the output */
    return CAPTURE_RC_NOT_ACTIVE;
  }
  assert(word(record, avcap2_output_mode_offset(console.firmware)) == console.output_mode);
  *handle = 7;
  console.open_handles++;
  return 0;
}

static int fake_open_audio(intptr_t *handle, const void *record, uint8_t flag) {
  (void)flag;
  assert(word(record, 0) == 0x38);
  *handle = 8;
  console.open_handles++;
  return 0;
}

static int fake_start(intptr_t handle) {
  assert(handle == 7 || handle == 8);
  console.started_handles++;
  return 0;
}

static int fake_stop(intptr_t handle) {
  (void)handle;
  console.started_handles--;
  return 0;
}

static int fake_close(intptr_t handle) {
  (void)handle;
  console.open_handles--;
  return 0;
}

static int fake_headers(intptr_t handle, void *nal) {
  static const uint8_t sps[] = {0x67, 0x64, 0x00, 0x2a, 0xac};
  static const uint8_t pps[] = {0x68, 0xee, 0x3c, 0x80};
  uint8_t *p = nal;
  assert(handle == 7);
  p[0x10] = sizeof(sps);
  memcpy(p + 0x18, sps, sizeof(sps));
  p[0x98] = sizeof(pps);
  memcpy(p + 0xa0, pps, sizeof(pps));
  return 0;
}

static int fake_read(intptr_t handle, void *data, size_t cap, void *info, uint32_t nonblocking) {
  assert(nonblocking == 1);
  if (console.read_rc > 0) {
    uint64_t ticks = 240000;
    assert((size_t)console.read_rc <= cap);
    memset(data, 0x55, (size_t)console.read_rc);
    if (handle == 7) {
      memcpy((uint8_t *)info + 8, &ticks, sizeof(ticks));
    }
  }
  return console.read_rc;
}

static int fake_keyframe(intptr_t handle) {
  assert(handle == 7);
  return 0;
}

void capture_log(const char *fmt, ...) {
  (void)fmt;
}

int kernel_dynlib_handle(pid_t pid, const char *basename, uint32_t *handle) {
  (void)pid;
  (void)basename;
  *handle = 1;
  return 0;
}

#define FAKE(name, function) \
  if (strcmp(sym, name) == 0) { \
    return (intptr_t)(function); \
  }

intptr_t kernel_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym) {
  (void)pid;
  (void)handle;
  FAKE("sceKernelLoadStartModule", fake_initialize) /* never called: every module is loaded */
  FAKE("sceAvcap2Initialize", fake_initialize)
  FAKE("sceAvcap2Terminate", fake_terminate)
  FAKE("sceAvcap2GetVideoOutMode", fake_output_mode)
  FAKE("sceAvcap2OpenVideo", fake_open_video)
  FAKE("sceAvcap2OpenAudio", fake_open_audio)
  FAKE("sceAvcap2Start", fake_start)
  FAKE("sceAvcap2Stop", fake_stop)
  FAKE("sceAvcap2Close", fake_close)
  FAKE("sceAvcap2GetNonVclNalUnitStream", fake_headers)
  FAKE("sceAvcap2ReadVideo", fake_read)
  FAKE("sceAvcap2ReadAudio", fake_read)
  FAKE("sceAvcap2RequestKeyFrame", fake_keyframe)
  return 0;
}

intptr_t kernel_dynlib_resolve(pid_t pid, uint32_t handle, const char *sym) {
  (void)pid;
  (void)handle;
  FAKE("kJvjeet+f9I", fake_set_callback)
  FAKE("LqmYZGB-UEQ", fake_clear_callback)
  FAKE("CYjfezkWcaE", fake_change_state)
  FAKE("fBX+DBOwNis", fake_list)
  return 0;
}

static void assert_all_closed(void) {
  assert(console.open_handles == 0 && console.started_handles == 0);
  assert(console.initialized == 0 && !console.granted && !console.callback);
}

static void test_record_layouts(void) {
  static const struct {
    uint32_t firmware;
    size_t size;
    size_t mode;
    size_t average; /* 0 = fixed QP */
    size_t qp;
  } expected[] = {
      {0x03200004u, 0x218, 0x200, 0x88, 0x94},  {0x04030000u, 0x230, 0x218, 0xa0, 0xac},
      {0x05500008u, 0x298, 0x280, 0xa0, 0xac},  {0x07200000u, 0x2a8, 0x280, 0xa0, 0xac},
      {0x08600004u, 0x2c0, 0x280, 0, 0xac},     {0x09600004u, 0x2c0, 0x280, 0, 0xac},
      {0x10200006u, 0x2c8, 0x288, 0, 0xc4},     {0x11400000u, 0x2e0, 0x2a0, 0xc8, 0},
      {0x13000000u, 0x2e0, 0x2a0, 0xc8, 0},     {0x13600000u, 0x2e8, 0x2a8, 0xc8, 0},
      {0x14100000u, 0x2e0, 0x2a0, 0xc8, 0},     {0x14230000u, 0x2e8, 0x2a8, 0xc8, 0},
  };
  uint8_t record[AVCAP2_RECORD_CAP];
  for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
    uint32_t firmware = expected[i].firmware;
    assert(avcap2_video_record(record, firmware, 1080, 60, 6000, 0x138) == expected[i].size);
    assert(word(record, 0) == expected[i].size);
    assert(word(record, 0x14) == 2 && word(record, 0x18) == 4 && word(record, 0x1c) == 1 && word(record, 0x28) == 180);
    assert(avcap2_output_mode_offset(firmware) == expected[i].mode);
    assert(word(record, expected[i].mode) == 0x138 && word(record, expected[i].mode + 4) == 2);
    if (expected[i].average) {
      assert(word(record, expected[i].average) == 6000000 && word(record, expected[i].average + 4) == 6750000);
      assert(word(record, expected[i].average + 8) == 112612);
    }
    if (expected[i].qp) {
      assert(word(record, expected[i].qp) == (expected[i].average ? 18u : 30u));
    }
  }
  avcap2_video_record(record, 0x13000000u, 720, 30, 4500, 0);
  assert(word(record, 0x18) == 3 && word(record, 0x1c) == 0);
}

static void test_capture_session(void) {
  capture_headers_t headers;
  uint8_t frame[256];
  uint32_t pts = 0;

  console.firmware = 0x13000000u;
  console.output_mode = 0x138;
  assert(capture_init(console.firmware).error == CAPTURE_OK);

  /* The output changes between reading its mode and opening: the retry sends the new one. */
  console.not_active_opens = 2;
  assert(capture_open(1080, 60, 6000, &headers).error == CAPTURE_OK);
  assert(headers.sps_len == 5 && headers.pps_len == 4 && headers.sps[0] == 0x67 && headers.pps[0] == 0x68);
  assert(capture_open_audio() == 0);

  console.read_rc = 100;
  assert(capture_read_video(frame, sizeof(frame), &pts) == 100 && pts == 90000);
  assert(capture_read_audio(frame, sizeof(frame)) == 100);
  console.read_rc = (int)0x81950002;
  assert(capture_read_video(frame, sizeof(frame), &pts) == CAPTURE_EMPTY);
  console.read_rc = (int)0x8195000e;
  assert(capture_read_video(frame, sizeof(frame), &pts) == CAPTURE_BLOCKED);
  console.read_rc = (int)0x81950009;
  assert(capture_read_video(frame, sizeof(frame), &pts) == CAPTURE_LOST);
  capture_close_audio();
  capture_close();
  assert_all_closed();

  /* The system takes the capture back. */
  assert(capture_open(720, 30, 4500, &headers).error == CAPTURE_OK);
  console.callback(AVCAP2_RESOURCE_ID, 2, NULL);
  console.read_rc = 100;
  assert(capture_read_video(frame, sizeof(frame), &pts) == CAPTURE_LOST);
  capture_close();
  assert_all_closed();

  /* A failed open leaves nothing behind. */
  console.open_rc = CAPTURE_RC_STUCK;
  capture_result_t failed = capture_open(1080, 60, 6000, &headers);
  assert(failed.error == CAPTURE_ERR_CALL && failed.rc == CAPTURE_RC_STUCK && strcmp(failed.step, "OpenVideo") == 0);
  assert_all_closed();
  console.open_rc = 0;
  console.output_mode = 0x139;
  assert(capture_open(1080, 60, 6000, &headers).error == CAPTURE_ERR_VR);
  assert_all_closed();
}

int main(void) {
  test_record_layouts();
  test_capture_session();
  return 0;
}
