#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Common.h>
#include <orbis/Sysmodule.h>
#include <orbis/_types/audio_out.h>
#include <orbis/_types/common_dialog.h>
#include <orbis/_types/net.h>
#include <orbis/_types/pad.h>
#include <orbis/libkernel.h>

#define ORBISCAST_STATE_PATH "/data/orbiscast/streaming"
#define ORBISCAST_HTTP_PORT 7520
#define ORBISCAST_UDP_PORT 7521
#define RING_SLOTS 64
#define MAX_PCM_FRAMES 1024
#define MAX_PCM_BYTES (MAX_PCM_FRAMES * 4)

#define SCE_NET_SOL_SOCKET_ORBIS 0xffff
#define SCE_NET_SO_NBIO_ORBIS 0x1200

#define COMBO_OVERLAY (ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD)
#define COMBO_TOGGLE (ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_L3)
#define HOLD_THRESHOLD_US 500000ULL
#define COOLDOWN_US 1500000ULL

#define ACTION_NONE 0
#define ACTION_OVERLAY 1
#define ACTION_TOGGLE 2

#define ATTR_PUBLIC __attribute__((visibility("default")))
#define ATTR_HIDDEN __attribute__((weak)) __attribute__((visibility("hidden")))

ATTR_PUBLIC const char *g_pluginName = "orbiscast_audio_tap";
ATTR_PUBLIC const char *g_pluginDesc = "OrbisCast game audio tap, hotkey toggle, and in-game broadcast overlay";
ATTR_PUBLIC const char *g_pluginAuth = "OrbisCast";
ATTR_PUBLIC uint32_t g_pluginVersion = 0x00000400;

typedef int32_t (*audio_open_fn)(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (*audio_close_fn)(int32_t);
typedef int32_t (*audio_out_fn)(int32_t, const void *);
typedef int32_t (*audio_outs_fn)(OrbisAudioOutOutputParam *, uint32_t);
typedef int32_t (*pad_read_state_fn)(int32_t, OrbisPadData *);
typedef int32_t (*pad_read_fn)(int32_t, OrbisPadData *, int32_t);

typedef int (*net_socket_fn)(const char *, int, int, int);
typedef int (*net_setsockopt_fn)(int, int, int, const void *, uint32_t);
typedef int (*net_connect_fn)(int, const void *, uint32_t);
typedef int (*net_send_fn)(int, const void *, size_t, int);
typedef int (*net_recv_fn)(int, void *, size_t, int);
typedef int (*net_sendto_fn)(int, const void *, size_t, int, const void *, uint32_t);
typedef int (*net_close_fn)(int);

typedef struct {
  OrbisCommonDialogBaseParam base;
  uint64_t size;
  int32_t mode;
  int32_t user_id;
  const char *url;
  void *callback_init;
  uint16_t width, height, pos_x, pos_y;
  uint32_t parts;
  uint16_t header_width, header_pos_x, header_pos_y, pad0;
  uint32_t control;
  void *ime_param;
  void *webview_param;
  uint32_t animation;
  uint8_t reserved[204];
} oc_web_dialog_param_t;
_Static_assert(sizeof(oc_web_dialog_param_t) == 328, "web dialog param size");

typedef int (*dlg_init_fn)(void);
typedef int (*dlg_open_fn)(oc_web_dialog_param_t *);
typedef int (*dlg_status_fn)(void);
typedef int (*dlg_term_fn)(void);
typedef int (*user_init_fn)(int32_t *);

struct sockaddr_in_orbis {
  uint8_t sin_len;
  uint8_t sin_family;
  uint16_t sin_port;
  OrbisNetInAddr sin_addr;
  char sin_zero[8];
};

static Detour d_open;
static Detour d_close;
static Detour d_output;
static Detour d_outputs;
static Detour d_pad_state;
static Detour d_pad_read;
static int g_hooked_open = 0;
static int g_hooked_close = 0;
static int g_hooked_output = 0;
static int g_hooked_outputs = 0;
static int g_hooked_pad_state = 0;
static int g_hooked_pad_read = 0;

typedef struct {
  int32_t handle;
  uint32_t grain;
  uint32_t fmt;
  int active;
} port_info_t;

static port_info_t g_ports[16];
static volatile int g_streaming = 0;
static volatile int g_running = 0;
static int g_worker_started = 0;
static OrbisPthread g_worker;

static volatile int g_action = ACTION_NONE;
static uint64_t g_hold_start_us = 0;
static uint32_t g_hold_combo = 0;
static uint64_t g_cooldown_until_us = 0;

static net_socket_fn p_net_socket = NULL;
static net_setsockopt_fn p_net_setsockopt = NULL;
static net_connect_fn p_net_connect = NULL;
static net_send_fn p_net_send = NULL;
static net_recv_fn p_net_recv = NULL;
static net_sendto_fn p_net_sendto = NULL;
static net_close_fn p_net_close = NULL;

typedef struct {
  uint8_t buf[MAX_PCM_BYTES];
  uint32_t len;
} pcm_slot_t;

static pcm_slot_t g_ring[RING_SLOTS];
static volatile uint32_t g_head = 0;
static volatile uint32_t g_tail = 0;

static void oc_plugin_notify(const char *text) {
  OrbisNotificationRequest req;
  memset(&req, 0, sizeof(req));
  req.type = NotificationRequest;
  req.useIconImageUri = 1;
  req.targetId = -1;
  snprintf(req.message, sizeof(req.message), "%s", text);
  snprintf(req.iconUri, sizeof(req.iconUri), "cxml://psnotification/tex_icon_system");
  (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static int title_is_retail_game(void) {
  static union {
    struct proc_info pi;
    uint8_t pad[4096];
  } u;
  memset(&u, 0, sizeof(u));
  if (sys_sdk_proc_info(&u.pi) != 0) {
    return 0;
  }
  const char *t = u.pi.titleid;
  static const char *const k_prefixes[] = {
      "CUSA", "PCAS", "PCJS", "PLJS", "PLJM", "PLAS", "PCKS", "PLKS",
  };
  for (size_t i = 0; i < sizeof(k_prefixes) / sizeof(k_prefixes[0]); i++) {
    if (strncmp(t, k_prefixes[i], 4) == 0) {
      return 1;
    }
  }
  return 0;
}

static int resolve_net_api(void) {
  if (p_net_sendto) {
    return 1;
  }
  (void)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
  int32_t mod = sceKernelLoadStartModule("libSceNet.sprx", 0, NULL, 0, NULL, NULL);
  if (mod < 0) {
    mod = sceKernelLoadStartModule("/system/common/lib/libSceNet.sprx", 0, NULL, 0, NULL, NULL);
  }
  if (mod < 0) {
    return 0;
  }
  if (sceKernelDlsym(mod, "sceNetSocket", (void **)&p_net_socket) != 0 ||
      sceKernelDlsym(mod, "sceNetSetsockopt", (void **)&p_net_setsockopt) != 0 ||
      sceKernelDlsym(mod, "sceNetConnect", (void **)&p_net_connect) != 0 ||
      sceKernelDlsym(mod, "sceNetSend", (void **)&p_net_send) != 0 ||
      sceKernelDlsym(mod, "sceNetRecv", (void **)&p_net_recv) != 0 ||
      sceKernelDlsym(mod, "sceNetSendto", (void **)&p_net_sendto) != 0 ||
      sceKernelDlsym(mod, "sceNetSocketClose", (void **)&p_net_close) != 0 ||
      !p_net_socket || !p_net_setsockopt || !p_net_connect || !p_net_send ||
      !p_net_recv || !p_net_sendto || !p_net_close) {
    p_net_sendto = NULL;
    return 0;
  }
  return 1;
}

static int local_http_call(const char *method, const char *path, char *resp, size_t resp_cap) {
  if (!resolve_net_api()) {
    return -1;
  }
  int s = p_net_socket("oc_http", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_STREAM, 0);
  if (s < 0) {
    return -1;
  }
  struct sockaddr_in_orbis dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_len = (uint8_t)sizeof(dst);
  dst.sin_family = ORBIS_NET_AF_INET;
  dst.sin_port = __builtin_bswap16((uint16_t)ORBISCAST_HTTP_PORT);
  dst.sin_addr.s_addr = __builtin_bswap32(0x7f000001u);
  if (p_net_connect(s, &dst, sizeof(dst)) < 0) {
    p_net_close(s);
    return -1;
  }
  char req[256];
  int n = snprintf(req, sizeof(req),
                   "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\nContent-Length: 0\r\n\r\n",
                   method, path);
  if (n > 0) {
    (void)p_net_send(s, req, (size_t)n, 0);
  }
  size_t total = 0;
  if (resp && resp_cap > 1) {
    int r;
    while (total + 1 < resp_cap && (r = p_net_recv(s, resp + total, resp_cap - 1 - total, 0)) > 0) {
      total += (size_t)r;
    }
    resp[total] = '\0';
  }
  p_net_close(s);
  return 0;
}

static void handle_quick_toggle(void) {
  char buf[512];
  if (local_http_call("GET", "/rtmp/status", buf, sizeof(buf)) != 0) {
    oc_plugin_notify("OrbisCast isn't running. Open it from the home screen.");
    return;
  }
  if (strstr(buf, "\"standby\":true")) {
    oc_plugin_notify("OrbisCast · Paused for Remote Play. Resumes when it disconnects.");
    return;
  }
  if (strstr(buf, "\"active\":true")) {
    (void)local_http_call("POST", "/rtmp/stop", buf, sizeof(buf));
    return;
  }
  if (local_http_call("POST", "/rtmp/start", buf, sizeof(buf)) != 0 || !strstr(buf, "\"ok\":true")) {
    oc_plugin_notify("OrbisCast · Choose where to stream first. Open OrbisCast from the home screen.");
  }
}

static void handle_open_overlay(void) {
  char buf[256];
  if (local_http_call("GET", "/rtmp/status", buf, sizeof(buf)) != 0) {
    oc_plugin_notify("OrbisCast isn't running. Open it from the home screen.");
    return;
  }
  int32_t m_cd = sceKernelLoadStartModule("libSceCommonDialog.sprx", 0, NULL, 0, NULL, NULL);
  int32_t m_us = sceKernelLoadStartModule("libSceUserService.sprx", 0, NULL, 0, NULL, NULL);

  dlg_init_fn p_cd_init = NULL;
  user_init_fn p_get_user = NULL;
  dlg_init_fn p_wb_init = NULL;
  dlg_open_fn p_wb_open = NULL;
  dlg_status_fn p_wb_status = NULL;
  dlg_term_fn p_wb_term = NULL;

  if (m_cd >= 0) {
    (void)sceKernelDlsym(m_cd, "sceCommonDialogInitialize", (void **)&p_cd_init);
  }
  if (m_us >= 0) {
    (void)sceKernelDlsym(m_us, "sceUserServiceGetInitialUser", (void **)&p_get_user);
  }
  if (p_cd_init) {
    (void)p_cd_init();
  }

  (void)sceSysmoduleLoadModule(ORBIS_SYSMODULE_WEB_BROWSER_DIALOG);
  int32_t m_wb = sceKernelLoadStartModule("libSceWebBrowserDialog.sprx", 0, NULL, 0, NULL, NULL);
  if (m_wb < 0) {
    m_wb = sceKernelLoadStartModule("/system/common/lib/libSceWebBrowserDialog.sprx", 0, NULL, 0, NULL, NULL);
  }
  if (m_wb < 0) {
    oc_plugin_notify("OrbisCast · This game can't show the quick menu. Use Web Studio on your phone.");
    return;
  }

  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogInitialize", (void **)&p_wb_init);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogOpen", (void **)&p_wb_open);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogUpdateStatus", (void **)&p_wb_status);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogTerminate", (void **)&p_wb_term);

  if (!p_wb_init || !p_wb_open || !p_wb_status || !p_wb_term) {
    oc_plugin_notify("OrbisCast · This game can't show the quick menu. Use Web Studio on your phone.");
    return;
  }
  int32_t user_id = 0;
  if (p_get_user) {
    (void)p_get_user(&user_id);
  }
  if (p_wb_init() < 0) {
    oc_plugin_notify("OrbisCast · Close the open system window, then try again.");
    return;
  }

  oc_web_dialog_param_t param;
  memset(&param, 0, sizeof(param));
  param.base.size = (uint32_t)sizeof(param.base);
  param.base.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&param.base);
  param.size = sizeof(param);
  param.mode = 1;
  param.user_id = user_id;
  param.url = "http://127.0.0.1:7520/overlay";

  if (p_wb_open(&param) >= 0) {
    while (g_running && p_wb_status() == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
      sceKernelUsleep(50000);
    }
  } else {
    oc_plugin_notify("OrbisCast · This game can't show the quick menu. Use Web Studio on your phone.");
  }
  (void)p_wb_term();
}

static int check_daemon_streaming(void) {
  int fd = sceKernelOpen(ORBISCAST_STATE_PATH, 0, 0);
  if (fd >= 0) {
    sceKernelClose(fd);
    return 1;
  }
  return 0;
}

static void *udp_worker(void *arg) {
  (void)arg;
  int sock = -1;
  struct sockaddr_in_orbis dst;
  memset(&dst, 0, sizeof(dst));
  dst.sin_len = (uint8_t)sizeof(dst);
  dst.sin_family = ORBIS_NET_AF_INET;
  dst.sin_port = __builtin_bswap16((uint16_t)ORBISCAST_UDP_PORT);
  dst.sin_addr.s_addr = __builtin_bswap32(0x7f000001u);

  uint32_t tick = 0;
  while (g_running) {
    int act = __atomic_exchange_n(&g_action, ACTION_NONE, __ATOMIC_ACQ_REL);
    if (act == ACTION_OVERLAY) {
      handle_open_overlay();
    } else if (act == ACTION_TOGGLE) {
      handle_quick_toggle();
    }

    if ((tick++ & 255u) == 0) {
      g_streaming = check_daemon_streaming();
      if (sock < 0 && resolve_net_api()) {
        int s = p_net_socket("oc_audio_tap", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_DGRAM, 0);
        if (s >= 0) {
          int nbio = 1;
          (void)p_net_setsockopt(s, SCE_NET_SOL_SOCKET_ORBIS, SCE_NET_SO_NBIO_ORBIS, &nbio, sizeof(nbio));
          sock = s;
        }
      }
    }
    int sent_any = 0;
    while (g_tail != g_head) {
      uint32_t idx = g_tail % RING_SLOTS;
      if (g_streaming && sock >= 0 && p_net_sendto && g_ring[idx].len > 0) {
        (void)p_net_sendto(sock, g_ring[idx].buf, g_ring[idx].len, 0, &dst, sizeof(dst));
      }
      g_tail++;
      sent_any = 1;
    }
    if (!sent_any) {
      sceKernelUsleep(5000);
    }
  }
  if (sock >= 0 && p_net_close) {
    p_net_close(sock);
  }
  return NULL;
}

static void ensure_worker_started(void) {
  int expected = 0;
  if (!__atomic_compare_exchange_n(&g_worker_started, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
    return;
  }
  g_running = 1;
  if (scePthreadCreate(&g_worker, NULL, udp_worker, NULL, "oc_audio_tap") != 0) {
    g_running = 0;
    __atomic_store_n(&g_worker_started, 0, __ATOMIC_RELEASE);
  }
}

static void inspect_pad_buttons(OrbisPadData *data) {
  if (!data) {
    return;
  }
  uint32_t btn = data->buttons;
  uint32_t matched = 0;
  int act = ACTION_NONE;
  if ((btn & COMBO_OVERLAY) == COMBO_OVERLAY) {
    matched = COMBO_OVERLAY;
    act = ACTION_OVERLAY;
  } else if ((btn & COMBO_TOGGLE) == COMBO_TOGGLE) {
    matched = COMBO_TOGGLE;
    act = ACTION_TOGGLE;
  }
  if (!matched) {
    g_hold_combo = 0;
    g_hold_start_us = 0;
    return;
  }
  data->buttons &= ~matched;
  uint64_t now = sceKernelGetProcessTime();
  if (now < g_cooldown_until_us) {
    return;
  }
  if (g_hold_combo != matched) {
    g_hold_combo = matched;
    g_hold_start_us = now;
    return;
  }
  if (now - g_hold_start_us >= HOLD_THRESHOLD_US) {
    g_cooldown_until_us = now + COOLDOWN_US;
    g_hold_combo = 0;
    g_hold_start_us = 0;
    ensure_worker_started();
    __atomic_store_n(&g_action, act, __ATOMIC_RELEASE);
  }
}

static int32_t hook_pad_read_state(int32_t handle, OrbisPadData *data) {
  int32_t rc = Detour_Stub(&d_pad_state, pad_read_state_fn, handle, data);
  if (rc == 0 && data) {
    inspect_pad_buttons(data);
  }
  return rc;
}

static int32_t hook_pad_read(int32_t handle, OrbisPadData *data, int32_t count) {
  int32_t rc = Detour_Stub(&d_pad_read, pad_read_fn, handle, data, count);
  if (rc > 0 && data) {
    inspect_pad_buttons(&data[0]);
  }
  return rc;
}

static inline int16_t clamp_s16(int32_t v) {
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return (int16_t)v;
}

static inline int16_t clamp_f32_to_s16(float v) {
  if (v > 1.0f) v = 1.0f;
  if (v < -1.0f) v = -1.0f;
  return (int16_t)(v * 32767.0f);
}

static void tap_buffer(int32_t handle, const void *ptr) {
  if (!ptr || !g_streaming) {
    return;
  }
  uint32_t grain = 256;
  uint32_t fmt = 0;
  int matched = 0;
  for (int i = 0; i < 16; i++) {
    if (g_ports[i].active && g_ports[i].handle == handle) {
      grain = g_ports[i].grain ? g_ports[i].grain : 256;
      fmt = g_ports[i].fmt;
      matched = 1;
      break;
    }
  }
  if (!matched) {
    return;
  }
  uint32_t frames = grain;
  if (frames > MAX_PCM_FRAMES) {
    frames = MAX_PCM_FRAMES;
  }
  if ((g_head - g_tail) >= RING_SLOTS) {
    return;
  }
  uint32_t idx = g_head % RING_SLOTS;
  int16_t *dst = (int16_t *)g_ring[idx].buf;

  if (fmt == 0) {
    memcpy(dst, ptr, frames * 4u);
  } else if (fmt == 2) {
    const float *src = (const float *)ptr;
    for (uint32_t i = 0; i < frames * 2u; i++) {
      dst[i] = clamp_f32_to_s16(src[i]);
    }
  } else if (fmt == 1) {
    const int16_t *src = (const int16_t *)ptr;
    for (uint32_t i = 0; i < frames; i++) {
      const int16_t *f = src + i * 8u;
      int32_t l = (int32_t)f[0] + ((int32_t)f[2] * 7) / 10 + (int32_t)f[4] / 2 + (int32_t)f[6] / 2;
      int32_t r = (int32_t)f[1] + ((int32_t)f[2] * 7) / 10 + (int32_t)f[5] / 2 + (int32_t)f[7] / 2;
      dst[i * 2u] = clamp_s16(l);
      dst[i * 2u + 1u] = clamp_s16(r);
    }
  } else if (fmt == 3) {
    const float *src = (const float *)ptr;
    for (uint32_t i = 0; i < frames; i++) {
      const float *f = src + i * 8u;
      float l = f[0] + 0.707f * f[2] + 0.5f * f[4] + 0.5f * f[6];
      float r = f[1] + 0.707f * f[2] + 0.5f * f[5] + 0.5f * f[7];
      dst[i * 2u] = clamp_f32_to_s16(l);
      dst[i * 2u + 1u] = clamp_f32_to_s16(r);
    }
  } else {
    return;
  }

  g_ring[idx].len = frames * 4u;
  g_head++;
}

static int32_t hook_audio_open(int32_t user_id, int32_t type, int32_t index, uint32_t len, uint32_t freq, uint32_t param) {
  int32_t h = Detour_Stub(&d_open, audio_open_fn, user_id, type, index, len, freq, param);
  if (h > 0 && (type == 0 || type == 1) && freq == 48000) {
    uint32_t fmt = param & 0xffu;
    if (fmt <= 3u) {
      for (int i = 0; i < 16; i++) {
        if (!g_ports[i].active || g_ports[i].handle == h) {
          g_ports[i].handle = h;
          g_ports[i].grain = len & 0xffffu;
          g_ports[i].fmt = fmt;
          g_ports[i].active = 1;
          break;
        }
      }
      ensure_worker_started();
    }
  }
  return h;
}

static int32_t hook_audio_close(int32_t handle) {
  int32_t rc = Detour_Stub(&d_close, audio_close_fn, handle);
  for (int i = 0; i < 16; i++) {
    if (g_ports[i].active && g_ports[i].handle == handle) {
      g_ports[i].active = 0;
      break;
    }
  }
  return rc;
}

static int32_t hook_audio_output(int32_t handle, const void *ptr) {
  int32_t rc = Detour_Stub(&d_output, audio_out_fn, handle, ptr);
  if (rc >= 0) {
    tap_buffer(handle, ptr);
  }
  return rc;
}

static int32_t hook_audio_outputs(OrbisAudioOutOutputParam *param, uint32_t num) {
  int32_t rc = Detour_Stub(&d_outputs, audio_outs_fn, param, num);
  if (rc >= 0 && param && num > 0) {
    for (uint32_t i = 0; i < num; i++) {
      tap_buffer(param[i].handle, param[i].pointer);
    }
  }
  return rc;
}

static int install_detour(Detour *d, void *target, void *hook) {
  if (!target) {
    return 0;
  }
  Detour_Construct(d, DetourMode_x32);
  if (Detour_DetourFunction(d, (uint64_t)target, hook)) {
    return 1;
  }
  Detour_Construct(d, DetourMode_x64);
  return Detour_DetourFunction(d, (uint64_t)target, hook) != NULL;
}

int32_t ATTR_PUBLIC plugin_load(int32_t argc, const char *argv[]) {
  (void)argc;
  (void)argv;
  static int s_loaded = 0;
  if (s_loaded) {
    return 0;
  }
  s_loaded = 1;
  if (!title_is_retail_game()) {
    return 0;
  }
  (void)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT);
  int32_t mod = sceKernelLoadStartModule("libSceAudioOut.sprx", 0, NULL, 0, NULL, NULL);
  if (mod < 0) {
    mod = sceKernelLoadStartModule("/system/common/lib/libSceAudioOut.sprx", 0, NULL, 0, NULL, NULL);
  }
  if (mod >= 0) {
    void *fn_open = NULL;
    void *fn_close = NULL;
    void *fn_out = NULL;
    void *fn_outs = NULL;
    sceKernelDlsym(mod, "sceAudioOutOpen", &fn_open);
    sceKernelDlsym(mod, "sceAudioOutClose", &fn_close);
    sceKernelDlsym(mod, "sceAudioOutOutput", &fn_out);
    sceKernelDlsym(mod, "sceAudioOutOutputs", &fn_outs);
    g_hooked_open = install_detour(&d_open, fn_open, (void *)hook_audio_open);
    g_hooked_close = install_detour(&d_close, fn_close, (void *)hook_audio_close);
    g_hooked_output = install_detour(&d_output, fn_out, (void *)hook_audio_output);
    g_hooked_outputs = install_detour(&d_outputs, fn_outs, (void *)hook_audio_outputs);
  }

  (void)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
  int32_t pad_mod = sceKernelLoadStartModule("libScePad.sprx", 0, NULL, 0, NULL, NULL);
  if (pad_mod < 0) {
    pad_mod = sceKernelLoadStartModule("/system/common/lib/libScePad.sprx", 0, NULL, 0, NULL, NULL);
  }
  if (pad_mod >= 0) {
    void *fn_ps = NULL;
    void *fn_pr = NULL;
    sceKernelDlsym(pad_mod, "scePadReadState", &fn_ps);
    sceKernelDlsym(pad_mod, "scePadRead", &fn_pr);
    g_hooked_pad_state = install_detour(&d_pad_state, fn_ps, (void *)hook_pad_read_state);
    g_hooked_pad_read = install_detour(&d_pad_read, fn_pr, (void *)hook_pad_read);
  }
  return 0;
}

int32_t ATTR_PUBLIC plugin_unload(int32_t argc, const char *argv[]) {
  (void)argc;
  (void)argv;
  if (g_running) {
    g_running = 0;
    if (__atomic_load_n(&g_worker_started, __ATOMIC_ACQUIRE) == 1) {
      scePthreadJoin(g_worker, NULL);
      __atomic_store_n(&g_worker_started, 0, __ATOMIC_RELEASE);
    }
  }
  if (g_hooked_pad_read) Detour_Destroy(&d_pad_read);
  if (g_hooked_pad_state) Detour_Destroy(&d_pad_state);
  if (g_hooked_outputs) Detour_Destroy(&d_outputs);
  if (g_hooked_output) Detour_Destroy(&d_output);
  if (g_hooked_close) Detour_Destroy(&d_close);
  if (g_hooked_open) Detour_Destroy(&d_open);
  return 0;
}

int32_t ATTR_HIDDEN module_start(int64_t argc, const void *args) {
  (void)argc;
  (void)args;
  return 0;
}

int32_t ATTR_HIDDEN module_stop(int64_t argc, const void *args) {
  (void)argc;
  (void)args;
  return 0;
}
