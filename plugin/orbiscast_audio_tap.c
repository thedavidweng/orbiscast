#include "../src/hook_jump.h"
#include "tap_ports.h"
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Common.h>
#include <HDE64.h>
#include <Syscall.h>
#include <orbis/Sysmodule.h>
#include <orbis/_types/audio_out.h>
#include <orbis/_types/common_dialog.h>
#include <orbis/_types/net.h>
#include <orbis/_types/pad.h>
#include <orbis/libkernel.h>

#define ORBISCAST_STATE_PATH "/data/GoldHEN/orbiscast_streaming"
#define ORBISCAST_PLUGIN_LOG "/data/GoldHEN/orbiscast_plugin.log"
#define ORBISCAST_MIC_PATH "/data/GoldHEN/orbiscast_mic"
#define MIC_HANDLE 0x7fffffff /* mixer key; the system never returns it */
#define MIC_FRAMES 256u /* 16 ms: sceAudioInOpen only takes 16 kHz */
#define ORBISCAST_TRIGGER_OVERLAY "/data/GoldHEN/orbiscast_trigger_overlay"
#define ORBISCAST_TRIGGER_TOGGLE "/data/GoldHEN/orbiscast_trigger_toggle"
#define ORBISCAST_TRIGGER_CLOSE "/data/GoldHEN/orbiscast_trigger_close"
#define ORBISCAST_OVERLAY_ALIVE "/data/GoldHEN/orbiscast_overlay_alive"
#define ORBISCAST_HTTP_PORT_BASE 7520
#define ORBISCAST_HTTP_PORT_SCAN 10
#define ORBISCAST_UDP_PORT 7521
#define OPEN_LOG_SLOTS 24
#define UNTAPPED_SLOTS 32
#define OUTPUTS_MAX 32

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
ATTR_PUBLIC uint32_t g_pluginVersion = 0x00000500;

typedef int32_t (*audio_open_fn)(int32_t, int32_t, int32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (*audio_close_fn)(int32_t);
typedef int32_t (*audio_out_fn)(int32_t, const void *);
typedef int32_t (*audio_outs_fn)(OrbisAudioOutOutputParam *, uint32_t);
typedef int32_t (*mic_open_fn)(int32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (*mic_input_fn)(int32_t, void *);
typedef int32_t (*mic_handle_fn)(int32_t);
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
typedef int (*dlg_close_fn)(void);
typedef int (*dlg_term_fn)(void);
typedef int (*user_init_fn)(int32_t *);
typedef int (*sys_param_int_fn)(int32_t, int32_t *);
typedef struct {
  int32_t event_num;
  uint8_t is_system_ui_overlaid;
  uint8_t is_in_background_execution;
  uint8_t is_cpu_mode_7cpu_normal;
  uint8_t is_game_live_streaming_on_air;
  uint8_t is_out_of_vr_play_area;
  uint8_t pad[119];
} oc_sys_status_t;
typedef int (*sys_get_status_fn)(oc_sys_status_t *);

static int find_loaded_symbol(const char *sym, void **out_addr);

struct sockaddr_in_orbis {
  uint8_t sin_len;
  uint8_t sin_family;
  uint16_t sin_port;
  OrbisNetInAddr sin_addr;
  char sin_zero[8];
};

typedef struct {
  Detour d;
  uint8_t orig[16];
  size_t orig_len;
  void *custom_stub;
  int active;
} oc_detour_t;

static oc_detour_t d_open;
static oc_detour_t d_close;
static oc_detour_t d_output;
static oc_detour_t d_outputs;
static oc_detour_t d_pad_state;
static oc_detour_t d_pad_read;

static tap_mixer_t g_mixer;
static _Atomic int g_streaming;
static _Atomic int g_running;
static int g_worker_started = 0;
static OrbisPthread g_worker;

static volatile int g_action = ACTION_NONE;
static uint64_t g_hold_start_us = 0;
static uint32_t g_hold_combo = 0;
static int g_hold_fired = 0;
static uint64_t g_cooldown_until_us = 0;
static uint16_t g_daemon_port = 0;
static int g_logged_audio_tap = 0;

/* The open hook only records; the worker does the file I/O. */
typedef struct {
  _Atomic int ready;
  int32_t handle, type;
  uint32_t len, freq, param;
  int tapped;
} open_log_t;
static open_log_t g_opens[OPEN_LOG_SLOTS];
static _Atomic uint32_t g_open_count;
static _Atomic int32_t g_untapped[UNTAPPED_SLOTS];
static _Atomic int32_t g_unseen;

static void oc_plugin_log(const char *fmt, ...) {
  char line[256];
  char kmsg[280];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  if (n <= 0) {
    return;
  }
  snprintf(kmsg, sizeof(kmsg), "[OrbisCast] %s", line);
  (void)sys_sdk_cmd(GOLDHEN_SDK_CMD_KLOG, kmsg);
  size_t len = (size_t)n >= sizeof(line) ? sizeof(line) - 1 : (size_t)n;
  int fd = sceKernelOpen(ORBISCAST_PLUGIN_LOG, O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd >= 0) {
    (void)sceKernelWrite(fd, line, len);
    sceKernelClose(fd);
  }
}

static net_socket_fn p_net_socket = NULL;
static net_setsockopt_fn p_net_setsockopt = NULL;
static net_connect_fn p_net_connect = NULL;
static net_send_fn p_net_send = NULL;
static net_recv_fn p_net_recv = NULL;
static net_sendto_fn p_net_sendto = NULL;
static net_close_fn p_net_close = NULL;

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

static char g_title_id[32] = "";

static int title_should_hook(void) {
  static union {
    struct proc_info pi;
    uint8_t pad[4096];
  } u;
  memset(&u, 0, sizeof(u));
  if (sys_sdk_proc_info(&u.pi) != 0) {
    return 0;
  }
  const char *t = u.pi.titleid;
  if (!t[0]) {
    return 0;
  }
  snprintf(g_title_id, sizeof(g_title_id), "%.31s", t);
  /* Strictly require 4 uppercase letters + 5 digits (e.g. CUSA12345, WILI00001),
   * excluding PS4 system apps (NPXS*) and OrbisCast itself (ORBC00001). */
  if (strlen(t) != 9) {
    return 0;
  }
  for (int i = 0; i < 4; i++) {
    if (t[i] < 'A' || t[i] > 'Z') return 0;
  }
  for (int i = 4; i < 9; i++) {
    if (t[i] < '0' || t[i] > '9') return 0;
  }
  if (strncmp(t, "NPXS", 4) == 0 || strcmp(t, "ORBC00001") == 0) {
    return 0;
  }
  return 1;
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

static int local_http_call_port(uint16_t port, const char *method, const char *path, char *resp, size_t resp_cap) {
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
  dst.sin_port = __builtin_bswap16(port);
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

static uint16_t find_daemon_port(char *status_buf, size_t status_cap) {
  if (g_daemon_port && local_http_call_port(g_daemon_port, "GET", "/rtmp/status", status_buf, status_cap) == 0) {
    return g_daemon_port;
  }
  for (uint16_t p = ORBISCAST_HTTP_PORT_BASE; p < ORBISCAST_HTTP_PORT_BASE + ORBISCAST_HTTP_PORT_SCAN; p++) {
    if (local_http_call_port(p, "GET", "/rtmp/status", status_buf, status_cap) == 0) {
      g_daemon_port = p;
      return p;
    }
  }
  g_daemon_port = 0;
  return 0;
}

static void handle_quick_toggle(void) {
  char buf[512];
  uint16_t port = find_daemon_port(buf, sizeof(buf));
  oc_plugin_log("toggle: port=%u\n", (unsigned)port);
  if (!port) {
    oc_plugin_notify("OrbisCast isn't running. Open it from the home screen.");
    return;
  }
  if (strstr(buf, "\"standby\":true")) {
    oc_plugin_notify("OrbisCast · Disconnect Remote Play, then go live.");
    return;
  }
  if (strstr(buf, "\"active\":true")) {
    (void)local_http_call_port(port, "POST", "/rtmp/stop", buf, sizeof(buf));
    return;
  }
  if (local_http_call_port(port, "POST", "/rtmp/start", buf, sizeof(buf)) != 0 || !strstr(buf, "\"ok\":true")) {
    oc_plugin_notify("OrbisCast · Choose where to stream first. Open OrbisCast from the home screen.");
  }
}

static void handle_open_overlay(void) {
  char buf[256];
  uint16_t port = find_daemon_port(buf, sizeof(buf));
  oc_plugin_log("overlay: triggered port=%u\n", (unsigned)port);
  if (!port) {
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
  dlg_close_fn p_wb_close = NULL;
  dlg_term_fn p_wb_term = NULL;

  if (m_cd >= 0) {
    (void)sceKernelDlsym(m_cd, "sceCommonDialogInitialize", (void **)&p_cd_init);
  }
  if (m_us >= 0) {
    (void)sceKernelDlsym(m_us, "sceUserServiceGetInitialUser", (void **)&p_get_user);
  }
  int cd_rc = p_cd_init ? p_cd_init() : -1;

  (void)sceSysmoduleLoadModule(ORBIS_SYSMODULE_WEB_BROWSER_DIALOG);
  int32_t m_wb = sceKernelLoadStartModule("libSceWebBrowserDialog.sprx", 0, NULL, 0, NULL, NULL);
  if (m_wb < 0) {
    m_wb = sceKernelLoadStartModule("/system/common/lib/libSceWebBrowserDialog.sprx", 0, NULL, 0, NULL, NULL);
  }
  if (m_wb < 0) {
    oc_plugin_log("overlay: load WebBrowserDialog failed rc=0x%08x\n", (unsigned)m_wb);
    oc_plugin_notify("OrbisCast · This game can't show the quick menu. Use Web Studio on your phone.");
    return;
  }

  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogInitialize", (void **)&p_wb_init);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogOpen", (void **)&p_wb_open);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogUpdateStatus", (void **)&p_wb_status);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogClose", (void **)&p_wb_close);
  (void)sceKernelDlsym(m_wb, "sceWebBrowserDialogTerminate", (void **)&p_wb_term);

  if (!p_wb_init || !p_wb_open || !p_wb_status || !p_wb_term) {
    oc_plugin_log("overlay: missing symbols\n");
    oc_plugin_notify("OrbisCast · This game can't show the quick menu. Use Web Studio on your phone.");
    return;
  }
  int32_t user_id = 0;
  if (p_get_user) {
    (void)p_get_user(&user_id);
  }
  int init_rc = p_wb_init();
  if (init_rc < 0) {
    oc_plugin_log("overlay: wb_init failed cd=0x%08x init=0x%08x\n", (unsigned)cd_rc, (unsigned)init_rc);
    oc_plugin_notify("OrbisCast · Close the open system window, then try again.");
    return;
  }

  int32_t enter_assign = 0;
  sys_param_int_fn p_sys_param_int = NULL;
  if (!find_loaded_symbol("sceSystemServiceParamGetInt", (void **)&p_sys_param_int)) {
    int32_t m_ss = sceKernelLoadStartModule("libSceSystemService.sprx", 0, NULL, 0, NULL, NULL);
    if (m_ss >= 0) {
      (void)sceKernelDlsym(m_ss, "sceSystemServiceParamGetInt", (void **)&p_sys_param_int);
    }
  }
  if (p_sys_param_int) {
    (void)p_sys_param_int(1000, &enter_assign);
  }

  int efd = sceKernelOpen("/data/GoldHEN/orbiscast_enter", O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (efd >= 0) {
    const char *ev = (enter_assign == 1) ? "cross" : "circle";
    (void)sceKernelWrite(efd, ev, strlen(ev));
    sceKernelClose(efd);
  }
  char overlay_url[64];
  snprintf(overlay_url, sizeof(overlay_url), "http://127.0.0.1:%u/overlay", (unsigned)port);

  oc_web_dialog_param_t param;
  memset(&param, 0, sizeof(param));
  param.base.size = (uint32_t)sizeof(param.base);
  param.base.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&param.base);
  param.size = sizeof(param);
  param.mode = 2;
  param.width = 1920;
  param.height = 1080;
  param.header_width = 1920;
  param.user_id = user_id;
  param.url = overlay_url;

  sys_get_status_fn p_sys_get_status = NULL;
  if (!find_loaded_symbol("sceSystemServiceGetStatus", (void **)&p_sys_get_status)) {
    int32_t m_ss2 = sceKernelLoadStartModule("libSceSystemService.sprx", 0, NULL, 0, NULL, NULL);
    if (m_ss2 >= 0) {
      (void)sceKernelDlsym(m_ss2, "sceSystemServiceGetStatus", (void **)&p_sys_get_status);
    }
  }

  (void)sceKernelUnlink(ORBISCAST_TRIGGER_CLOSE);
  (void)sceKernelUnlink(ORBISCAST_OVERLAY_ALIVE);
  int open_rc = p_wb_open(&param);
  oc_plugin_log("overlay: cd=0x%08x init=0x%08x user=0x%08x open=0x%08x url=%s\n",
                (unsigned)cd_rc, (unsigned)init_rc, (unsigned)user_id, (unsigned)open_rc, overlay_url);
  if (open_rc >= 0) {
    int st = ORBIS_COMMON_DIALOG_STATUS_RUNNING;
    int close_requested = 0;
    int bg_abort = 0;
    int watchdog_abort = 0;
    int page_loaded = 0;
    uint64_t opened_us = sceKernelGetProcessTime();
    while (g_running && (st = p_wb_status()) == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
      if (sceKernelUnlink(ORBISCAST_TRIGGER_CLOSE) == 0) {
        close_requested = 1;
        break;
      }
      if (p_sys_get_status) {
        oc_sys_status_t ss;
        memset(&ss, 0, sizeof(ss));
        if (p_sys_get_status(&ss) == 0 && ss.is_in_background_execution) {
          bg_abort = 1;
          break;
        }
      }
      if (!page_loaded) {
        int afd = sceKernelOpen(ORBISCAST_OVERLAY_ALIVE, 0, 0);
        if (afd >= 0) {
          sceKernelClose(afd);
          page_loaded = 1;
        } else if (sceKernelGetProcessTime() - opened_us > 3500000ULL) {
          /* Dialog opened but never loaded /overlay: this title can't composite WebBrowserDialog.
           * Close immediately so SceShellUI never deadlocks if the user closes the game from Home. */
          watchdog_abort = 1;
          break;
        }
      }
      sceKernelUsleep(50000);
    }
    int close_rc = p_wb_close ? p_wb_close() : 0;
    if ((close_requested || bg_abort || watchdog_abort) && p_wb_close) {
      for (int i = 0; i < 40 && g_running && p_wb_status() == ORBIS_COMMON_DIALOG_STATUS_RUNNING; i++) {
        sceKernelUsleep(50000);
      }
    }
    oc_plugin_log("overlay: finished status=%d remote_close=%d bg=%d watchdog=%d close=0x%08x\n",
                  st, close_requested, bg_abort, watchdog_abort, (unsigned)close_rc);
    if (watchdog_abort) {
      oc_plugin_notify("OrbisCast · This game can't show the quick menu. Hold L1+R1+L3 to toggle broadcast.");
    }
  } else {
    oc_plugin_notify("OrbisCast · This game can't show the quick menu. Hold L1+R1+L3 to toggle broadcast.");
  }
  (void)p_wb_term();
  g_cooldown_until_us = sceKernelGetProcessTime() + COOLDOWN_US;
  __atomic_store_n(&g_action, ACTION_NONE, __ATOMIC_RELEASE);
}

static int marker_exists(const char *path) {
  int fd = sceKernelOpen(path, 0, 0);
  if (fd >= 0) {
    sceKernelClose(fd);
    return 1;
  }
  return 0;
}

static _Atomic int g_mic_wanted; /* the setting, see TAP_MIC_AUTO */
static _Atomic int g_mic_running;

/* Reads the microphone while the broadcast is on and the user has turned it on. */
static void *mic_worker(void *arg) {
  (void)arg;
  mic_open_fn p_open = NULL;
  mic_input_fn p_input = NULL;
  mic_handle_fn p_close = NULL, p_silent = NULL;
  int32_t (*p_get_user)(int32_t *) = NULL;
  int32_t user = 0, h = -1;

  (void)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOIN);
  (void)find_loaded_symbol("sceAudioInOpen", (void **)&p_open);
  (void)find_loaded_symbol("sceAudioInInput", (void **)&p_input);
  (void)find_loaded_symbol("sceAudioInClose", (void **)&p_close);
  (void)find_loaded_symbol("sceAudioInGetSilentState", (void **)&p_silent);
  (void)find_loaded_symbol("sceUserServiceGetInitialUser", (void **)&p_get_user);
  int32_t user_rc = p_get_user ? p_get_user(&user) : -1;
  if (p_open && p_input && p_close && user_rc == 0) {
    h = p_open(user, 0, 0, MIC_FRAMES, 16000u, 0);
  }
  int slot = -1;
  if (h > 0 && tap_register(&g_mixer, MIC_HANDLE, MIC_FRAMES * 3u, 0)) {
    slot = tap_find(&g_mixer, MIC_HANDLE);
  }
  oc_plugin_log("mic: open h=0x%08x symbols=%d/%d/%d user=0x%08x\n", (unsigned)h,
                p_open != NULL, p_input != NULL, p_close != NULL, (unsigned)user_rc);

  static int16_t in[MIC_FRAMES], up[MIC_FRAMES * 3u];
  tap_agc_t agc = {0};
  int16_t prev = 0;
  int32_t silent = -1;
  uint32_t n = 0;
  int setting = 0, wanted;
  while (slot >= 0 && (wanted = g_mic_wanted) != 0) {
    setting = wanted;
    uint64_t before = sceKernelGetProcessTime();
    int32_t rc = p_input(h, in);
    if (rc < 0) {
      oc_plugin_log("mic: input failed rc=0x%08x\n", (unsigned)rc);
      break;
    }
    tap_mic_gain(&agc, in, MIC_FRAMES, setting);
    tap_upsample3(in, MIC_FRAMES, up, &prev);
    tap_push(&g_mixer.src[slot], up);
    if (p_silent && (n++ & 63u) == 0) {
      int32_t now = p_silent(h);
      if (now != silent) oc_plugin_log("mic: silent=0x%x\n", (unsigned)now);
      silent = now;
    }
    /* The call paces itself; do not spin if this firmware returns at once. */
    if (sceKernelGetProcessTime() - before < 500u) sceKernelUsleep(16000);
  }
  tap_unregister(&g_mixer, slot, MIC_HANDLE);
  if (h > 0) p_close(h);
  oc_plugin_log("mic: closed setting=%d speech=%u floor=%u gain=%u%%\n", setting, (unsigned)agc.speech, (unsigned)agc.floor,
                (unsigned)(agc.used * 100.0f));
  /* After a failure, wait for the next change instead of retrying in a loop. */
  while (g_mic_wanted) sceKernelUsleep(200000);
  g_mic_running = 0;
  return NULL;
}

static int read_mic_volume(void) {
  char text[8] = {0};
  int fd = sceKernelOpen(ORBISCAST_MIC_PATH, 0, 0);
  if (fd < 0) return 0;
  (void)sceKernelRead(fd, text, sizeof(text) - 1u);
  sceKernelClose(fd);
  int percent = atoi(text);
  return percent < 0 || percent > TAP_MIC_MAX_PERCENT ? 0 : percent;
}

static void update_mic(void) {
  g_mic_wanted = g_streaming ? read_mic_volume() : 0;
  if (!g_mic_wanted || g_mic_running) return;
  OrbisPthread thread;
  g_mic_running = 1;
  if (scePthreadCreate(&thread, NULL, mic_worker, NULL, "oc_mic") != 0) {
    g_mic_running = 0;
    return;
  }
  (void)scePthreadDetach(thread);
}

static void log_audio_state(uint32_t *next_open, uint64_t streaming_since, int *logged_no_pcm, int32_t *logged_unseen) {
  while (*next_open < OPEN_LOG_SLOTS && g_opens[*next_open].ready) {
    const open_log_t *o = &g_opens[(*next_open)++];
    oc_plugin_log("audio: open h=%d type=%d grain=%u freq=%u fmt=%u param=0x%08x tapped=%d\n",
                  o->handle, o->type, o->len, o->freq, o->param & 0xffu, o->param, o->tapped);
  }
  if (!g_streaming) {
    return;
  }
  int fed = 0;
  for (int i = 0; i < TAP_SOURCES; i++) {
    tap_source_t *s = &g_mixer.src[i];
    fed |= s->fed != 0;
    int report = tap_report(s);
    if (report) {
      oc_plugin_log("audio: h=%d pcm=%s\n", (int)s->handle, report == TAP_REPORT_SIGNAL ? "signal" : "all-zero");
    }
  }
  int32_t unseen = g_unseen;
  if (unseen && unseen != *logged_unseen) {
    *logged_unseen = unseen;
    oc_plugin_log("audio: output on unknown h=%d (opened before the plugin or by another call)\n", unseen);
  }
  if (!fed && !*logged_no_pcm && sceKernelGetProcessTime() - streaming_since > 5000000ULL) {
    *logged_no_pcm = 1;
    oc_plugin_log("audio: no PCM from any tapped port\n");
  }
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

  int send_failed = 0;
  uint32_t tick = 0;
  uint32_t next_open = 0;
  uint64_t streaming_since = 0;
  int logged_no_pcm = 0;
  int32_t logged_unseen = 0;
  static int16_t mix[TAP_MIX_FRAMES * 2u];
  struct sockaddr_in_orbis levels_dst = dst;
  levels_dst.sin_port = __builtin_bswap16((uint16_t)(ORBISCAST_UDP_PORT + 1));
  uint32_t metered = 0;
  g_mixer.mic = MIC_HANDLE;
  while (g_running) {
    int act = __atomic_exchange_n(&g_action, ACTION_NONE, __ATOMIC_ACQ_REL);
    if (act == ACTION_OVERLAY) {
      handle_open_overlay();
    } else if (act == ACTION_TOGGLE) {
      handle_quick_toggle();
    }

    if ((tick++ & 63u) == 0) {
      int streaming = marker_exists(ORBISCAST_STATE_PATH);
      if (streaming != g_streaming) {
        g_streaming = streaming;
        g_logged_audio_tap = 0;
        send_failed = 0;
        streaming_since = sceKernelGetProcessTime();
        logged_no_pcm = 0;
        logged_unseen = 0;
        g_unseen = 0;
        for (int i = 0; streaming && i < TAP_SOURCES; i++) {
          tap_reset_report(&g_mixer.src[i]);
        }
        oc_plugin_log("audio: streaming=%d\n", streaming);
      }
      update_mic();
      log_audio_state(&next_open, streaming_since, &logged_no_pcm, &logged_unseen);
      if (sceKernelUnlink(ORBISCAST_TRIGGER_OVERLAY) == 0) {
        oc_plugin_log("trigger: remote overlay\n");
        __atomic_store_n(&g_action, ACTION_OVERLAY, __ATOMIC_RELEASE);
      } else if (sceKernelUnlink(ORBISCAST_TRIGGER_TOGGLE) == 0) {
        oc_plugin_log("trigger: remote toggle\n");
        __atomic_store_n(&g_action, ACTION_TOGGLE, __ATOMIC_RELEASE);
      }
      if (g_streaming && sock < 0 && resolve_net_api()) {
        int s = p_net_socket("oc_audio_tap", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_DGRAM, 0);
        if (s >= 0) {
          int nbio = 1;
          (void)p_net_setsockopt(s, SCE_NET_SOL_SOCKET_ORBIS, SCE_NET_SO_NBIO_ORBIS, &nbio, sizeof(nbio));
          sock = s;
        }
      }
    }
    int sent_any = 0;
    uint32_t frames;
    while ((frames = tap_mix(&g_mixer, mix)) != 0) {
      if (g_streaming && sock >= 0 && p_net_sendto) {
        int len = (int)(frames * 4u);
        int sr = p_net_sendto(sock, mix, (size_t)len, 0, &dst, sizeof(dst));
        if (sr != len && !send_failed) {
          send_failed = 1;
          oc_plugin_log("audio: UDP send failed rc=%d\n", sr);
        }
        if (!g_logged_audio_tap && sr == len) {
          g_logged_audio_tap = 1;
          oc_plugin_log("audio: first UDP PCM packet sent len=%d rc=%d\n", len, sr);
        }
        metered += frames;
        if (metered >= 2400u) { /* levels for Web Studio, 20 times a second */
          (void)p_net_sendto(sock, g_mixer.peak, sizeof(g_mixer.peak), 0, &levels_dst, sizeof(levels_dst));
          memset(g_mixer.peak, 0, sizeof(g_mixer.peak));
          metered = 0;
        }
      }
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
    g_hold_fired = 0;
    return;
  }
  data->buttons &= ~matched;
  if (g_hold_fired) {
    return;
  }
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
    g_hold_fired = 1;
    g_hold_combo = 0;
    g_hold_start_us = 0;
    ensure_worker_started();
    __atomic_store_n(&g_action, act, __ATOMIC_RELEASE);
  }
}

static int32_t hook_pad_read_state(int32_t handle, OrbisPadData *data) {
  int32_t rc = Detour_Stub(&d_pad_state.d, pad_read_state_fn, handle, data);
  if (rc == 0 && data) {
    ensure_worker_started();
    inspect_pad_buttons(data);
  }
  return rc;
}

static int32_t hook_pad_read(int32_t handle, OrbisPadData *data, int32_t count) {
  int32_t rc = Detour_Stub(&d_pad_read.d, pad_read_fn, handle, data, count);
  if (rc > 0 && data) {
    inspect_pad_buttons(&data[0]);
  }
  return rc;
}

static int find_untapped(int32_t handle) {
  for (int i = 0; i < UNTAPPED_SLOTS; i++) {
    if (g_untapped[i] == handle) return i;
  }
  return -1;
}

static void tap_buffer(int32_t handle, const void *ptr) {
  if (!ptr || handle <= 0 || !g_streaming) {
    return;
  }
  int slot = tap_find(&g_mixer, handle);
  if (slot >= 0) {
    tap_push(&g_mixer.src[slot], ptr);
  } else if (find_untapped(handle) < 0) {
    g_unseen = handle;
  }
}

static void record_open(int32_t h, int32_t type, uint32_t len, uint32_t freq, uint32_t param, int tapped) {
  uint32_t i = atomic_fetch_add(&g_open_count, 1u);
  if (i >= OPEN_LOG_SLOTS) {
    return;
  }
  open_log_t *o = &g_opens[i];
  o->handle = h;
  o->type = type;
  o->len = len;
  o->freq = freq;
  o->param = param;
  o->tapped = tapped;
  o->ready = 1;
}

static int32_t hook_audio_open(int32_t user_id, int32_t type, int32_t index, uint32_t len, uint32_t freq, uint32_t param) {
  int32_t h = Detour_Stub(&d_open.d, audio_open_fn, user_id, type, index, len, freq, param);
  int tapped = h > 0 && tap_type_supported(type) && freq == TAP_RATE &&
               tap_register(&g_mixer, h, len, param & 0xffu);
  if (h > 0 && !tapped) {
    int free_slot = find_untapped(0);
    if (free_slot >= 0) g_untapped[free_slot] = h;
  }
  record_open(h, type, len, freq, param, tapped);
  if (h > 0) {
    ensure_worker_started();
  }
  return h;
}

static int32_t hook_audio_close(int32_t handle) {
  /* The game can reuse the handle as soon as the native close returns. */
  int slot = tap_find(&g_mixer, handle);
  int untapped = handle > 0 ? find_untapped(handle) : -1;
  int32_t rc = Detour_Stub(&d_close.d, audio_close_fn, handle);
  if (rc >= 0) {
    tap_unregister(&g_mixer, slot, handle);
    if (untapped >= 0) g_untapped[untapped] = 0;
  }
  return rc;
}

/* Copy before the native call: afterwards the game may refill the buffer. */
static int32_t hook_audio_output(int32_t handle, const void *ptr) {
  tap_buffer(handle, ptr);
  return Detour_Stub(&d_output.d, audio_out_fn, handle, ptr);
}

static int32_t hook_audio_outputs(OrbisAudioOutOutputParam *param, uint32_t num) {
  /* Bounded because the native call has not validated num yet. */
  if (param && num <= OUTPUTS_MAX) {
    for (uint32_t i = 0; i < num; i++) {
      tap_buffer(param[i].handle, param[i].pointer);
    }
  }
  return Detour_Stub(&d_outputs.d, audio_outs_fn, param, num);
}

static int find_loaded_symbol(const char *sym, void **out_addr) {
  OrbisKernelModule list[256];
  size_t count = 0;
  *out_addr = NULL;
  if (orbis_syscall(592, list, (size_t)256, &count) != 0 || count == 0) {
    if (sceKernelGetModuleList(list, 256, &count) != 0 || count == 0) {
      return 0;
    }
  }
  if (count > 256) {
    count = 256;
  }
  for (size_t i = 0; i < count; i++) {
    void *a = NULL;
    if (sceKernelDlsym(list[i], sym, &a) == 0 && a) {
      *out_addr = a;
      return 1;
    }
    a = NULL;
    if (sys_dynlib_dlsym((int)list[i], sym, &a) == 0 && a) {
      *out_addr = a;
      return 1;
    }
  }
  return 0;
}

static int install_detour(oc_detour_t *od, const char *name, void *target, void *hook) {
  if (!target) {
    return 0;
  }
  memset(od, 0, sizeof(*od));
  const uint8_t *fn = hook_follow_jumps((const uint8_t *)target);
  target = (void *)fn;
  /* Inspect instructions DetourMode_x32 will copy (>= 5 bytes). Detour.c copies them
   * verbatim into StubPtr (~6 GiB away) without relocating RIP-relative displacements:
   * - Tail-call E9 rel32 (sceAudioOutClose, scePadReadState, scePadRead): rewrite to jmp64.
   * - Single RIP-relative disp32 (sceAudioOutOutput): relocate into a heap stub (within +-2 GiB). */
  size_t off = 0;
  int has_tail_e9 = 0;
  size_t e9_off = 0;
  uint64_t e9_target = 0;
  int has_rip_rel = 0;
  size_t rip_disp_off = 0;
  size_t rip_insn_end_off = 0;
  uint64_t rip_abs_addr = 0;

  while (off < 5) {
    hde64s hs;
    memset(&hs, 0, sizeof(hs));
    unsigned int len = hde64_disasm(fn + off, &hs);
    if ((hs.flags & F_ERROR) || len == 0) {
      oc_plugin_log("hook: skip %s (disasm_err)\n", name);
      return 0;
    }
    if (hs.opcode == 0xE9 && len == 5 && off + len >= 5) {
      int32_t rel = 0;
      memcpy(&rel, fn + off + 1, sizeof(rel));
      has_tail_e9 = 1;
      e9_off = off;
      e9_target = (uint64_t)(uintptr_t)(fn + off + 5) + (int64_t)rel;
      off += len;
      break;
    }
    if ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5 && (hs.flags & F_DISP32) && !has_rip_rel) {
      unsigned int imm_bytes = (hs.flags & F_IMM64) ? 8u
                             : (hs.flags & F_IMM32) ? 4u
                             : (hs.flags & F_IMM16) ? 2u
                             : (hs.flags & F_IMM8)  ? 1u
                                                    : 0u;
      if (len >= 4u + imm_bytes) {
        has_rip_rel = 1;
        rip_disp_off = off + (len - 4u - imm_bytes);
        rip_insn_end_off = off + len;
        rip_abs_addr = (uint64_t)(uintptr_t)(fn + off + len) + (int64_t)(int32_t)hs.disp.disp32;
        off += len;
        continue;
      }
    }
    if ((hs.flags & F_RELATIVE) || ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5)) {
      oc_plugin_log("hook: skip %s (rel_insn op=%02x off=%u)\n", name, (unsigned)hs.opcode, (unsigned)off);
      return 0;
    }
    off += len;
  }

  if (off > sizeof(od->orig)) {
    oc_plugin_log("hook: skip %s (prologue %u > 16)\n", name, (unsigned)off);
    return 0;
  }
  memcpy(od->orig, fn, off);
  od->orig_len = off;

  void *near_stub = NULL;
  if (has_rip_rel) {
    near_stub = malloc(off + 14);
    if (!near_stub) {
      oc_plugin_log("hook: skip %s (stub malloc failed)\n", name);
      return 0;
    }
    uint64_t stub_insn_end = (uint64_t)(uintptr_t)near_stub + rip_insn_end_off;
    int64_t new_disp = (int64_t)(rip_abs_addr - stub_insn_end);
    if (new_disp < -2147483648LL || new_disp > 2147483647LL) {
      free(near_stub);
      oc_plugin_log("hook: skip %s (rip_rel out of range)\n", name);
      return 0;
    }
    memcpy(near_stub, fn, off);
    int32_t d32 = (int32_t)new_disp;
    memcpy((uint8_t *)near_stub + rip_disp_off, &d32, sizeof(d32));
    uint8_t j64[14] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0};
    uint64_t resume = (uint64_t)(uintptr_t)(fn + off);
    memcpy(j64 + 6, &resume, sizeof(resume));
    memcpy((uint8_t *)near_stub + off, j64, sizeof(j64));
    sceKernelMprotect(near_stub, off + 14, VM_PROT_ALL);
  }

  Detour_Construct(&od->d, DetourMode_x32);
  if (Detour_DetourFunction(&od->d, (uint64_t)target, hook) == NULL) {
    if (near_stub) free(near_stub);
    oc_plugin_log("hook: detour32 failed for %s (%p)\n", name, target);
    return 0;
  }
  if (!hook_rel32_reaches((uint64_t)(uintptr_t)od->d.FunctionPtr, (uint64_t)(uintptr_t)od->d.TrampolinePtr)) {
    sceKernelMprotect(od->d.FunctionPtr, od->orig_len, VM_PROT_ALL);
    memcpy(od->d.FunctionPtr, od->orig, od->orig_len);
    sceKernelMunmap(od->d.StubPtr, od->d.StubSize);
    free(od->d.TrampolinePtr);
    if (near_stub) free(near_stub);
    oc_plugin_log("hook: skip %s (trampoline out of range)\n", name);
    return 0;
  }
  if (near_stub) {
    sceKernelMunmap(od->d.StubPtr, od->d.StubSize);
    od->d.StubPtr = near_stub;
    od->custom_stub = near_stub;
  } else if (has_tail_e9 && od->d.StubPtr && e9_off + 14 <= od->d.StubSize) {
    uint8_t j64[14] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0};
    memcpy(j64 + 6, &e9_target, sizeof(e9_target));
    sceKernelMprotect(od->d.StubPtr, od->d.StubSize, VM_PROT_ALL);
    memcpy((uint8_t *)od->d.StubPtr + e9_off, j64, sizeof(j64));
  }
  od->active = 1;
  return 1;
}

static void remove_detour(oc_detour_t *od) {
  if (!od->active) {
    return;
  }
  if (od->d.FunctionPtr && od->orig_len > 0) {
    sceKernelMprotect(od->d.FunctionPtr, od->orig_len, VM_PROT_ALL);
    memcpy(od->d.FunctionPtr, od->orig, od->orig_len);
  }
  if (od->custom_stub) {
    free(od->custom_stub);
    od->custom_stub = NULL;
  } else if (od->d.StubPtr) {
    sceKernelMunmap(od->d.StubPtr, od->d.StubSize);
  }
  od->d.StubPtr = NULL;
  od->active = 0;
}

int32_t ATTR_PUBLIC plugin_load(int32_t argc, const char *argv[]) {
  (void)argc;
  (void)argv;
  static int s_loaded = 0;
  if (s_loaded) {
    return 0;
  }
  s_loaded = 1;
  if (!title_should_hook()) {
    return 0;
  }
  oc_plugin_log("load: title=%s installing hooks\n", g_title_id);
  void *fn_open = NULL, *fn_close = NULL, *fn_out = NULL, *fn_outs = NULL;
  void *fn_ps = NULL, *fn_pr = NULL;
  if (find_loaded_symbol("sceAudioOutOpen", &fn_open)) {
    install_detour(&d_open, "sceAudioOutOpen", fn_open, (void *)hook_audio_open);
  }
  if (find_loaded_symbol("sceAudioOutClose", &fn_close)) {
    install_detour(&d_close, "sceAudioOutClose", fn_close, (void *)hook_audio_close);
  }
  if (find_loaded_symbol("sceAudioOutOutput", &fn_out)) {
    install_detour(&d_output, "sceAudioOutOutput", fn_out, (void *)hook_audio_output);
  }
  if (find_loaded_symbol("sceAudioOutOutputs", &fn_outs)) {
    install_detour(&d_outputs, "sceAudioOutOutputs", fn_outs, (void *)hook_audio_outputs);
  }
  if (find_loaded_symbol("scePadReadState", &fn_ps)) {
    install_detour(&d_pad_state, "scePadReadState", fn_ps, (void *)hook_pad_read_state);
  }
  if (find_loaded_symbol("scePadRead", &fn_pr)) {
    install_detour(&d_pad_read, "scePadRead", fn_pr, (void *)hook_pad_read);
  }
  oc_plugin_log("load: title=%s audio=%d/%d/%d/%d pad=%d/%d\n",
                g_title_id, d_open.active, d_close.active, d_output.active, d_outputs.active,
                d_pad_state.active, d_pad_read.active);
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
  remove_detour(&d_pad_read);
  remove_detour(&d_pad_state);
  remove_detour(&d_outputs);
  remove_detour(&d_output);
  remove_detour(&d_close);
  remove_detour(&d_open);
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
