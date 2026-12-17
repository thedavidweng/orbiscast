#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <orbis/CommonDialog.h>
#include <orbis/MsgDialog.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>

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

int sceWebBrowserDialogInitialize(void);
int sceWebBrowserDialogOpen(oc_web_dialog_param_t *param);
int sceWebBrowserDialogUpdateStatus(void);
int sceWebBrowserDialogClose(void);
int sceWebBrowserDialogTerminate(void);

#define OC_VIDEO_WIDTH 1920
#define OC_VIDEO_HEIGHT 1080
#define OC_VIDEO_BYTES (OC_VIDEO_WIDTH * OC_VIDEO_HEIGHT * 4)
#define OC_VIDEO_ALIGN 0x200000

typedef struct {
  int handle;
  int frame;
  void *memory;
  off_t memory_off;
  size_t memory_size;
} oc_video_t;

static oc_video_t g_video = {.handle = -1};

static int video_init(void) {
  g_video.handle = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
  if (g_video.handle < 0) return -1;
  g_video.memory_size = (OC_VIDEO_BYTES * 2 + OC_VIDEO_ALIGN - 1) / OC_VIDEO_ALIGN * OC_VIDEO_ALIGN;
  if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), g_video.memory_size, OC_VIDEO_ALIGN, 3, &g_video.memory_off) < 0) return -1;
  if (sceKernelMapDirectMemory(&g_video.memory, g_video.memory_size, 0x33, 0, g_video.memory_off, OC_VIDEO_ALIGN) < 0) return -1;
  uint32_t *px = g_video.memory;
  for (size_t i = 0; i < OC_VIDEO_BYTES * 2 / 4; i++) px[i] = 0xFF08090A;
  OrbisVideoOutBufferAttribute attr;
  sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, OC_VIDEO_WIDTH, OC_VIDEO_HEIGHT, OC_VIDEO_WIDTH);
  void *buffers[] = {g_video.memory, (char *)g_video.memory + OC_VIDEO_BYTES};
  if (sceVideoOutRegisterBuffers(g_video.handle, 0, buffers, 2, &attr) < 0) return -1;
  sceVideoOutSetFlipRate(g_video.handle, ORBIS_VIDEO_OUT_FLIP_60HZ);
  return 0;
}

static void video_present(void) {
  sceVideoOutSubmitFlip(g_video.handle, g_video.frame % 2, ORBIS_VIDEO_OUT_FLIP_VSYNC, g_video.frame);
  g_video.frame++;
}

static int copy_file(const char *src, const char *dst) {
  int in = open(src, O_RDONLY);
  if (in < 0) return -1;
  int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
  if (out < 0) {
    close(in);
    return -1;
  }
  char buf[32768];
  ssize_t n;
  while ((n = read(in, buf, sizeof(buf))) > 0) {
    ssize_t off = 0;
    while (off < n) {
      ssize_t w = write(out, buf + off, (size_t)(n - off));
      if (w <= 0) {
        close(in);
        close(out);
        return -1;
      }
      off += w;
    }
  }
  close(in);
  close(out);
  return 0;
}

static void register_goldhen_plugin(void) {
  const char *ini = "/data/GoldHEN/plugins.ini";
  const char *entry = "/data/GoldHEN/plugins/orbiscast_audio_tap.prx";
  FILE *f = fopen(ini, "r");
  if (f) {
    char line[512];
    while (fgets(line, sizeof(line), f)) {
      if (strstr(line, "orbiscast_audio_tap.prx")) {
        fclose(f);
        return;
      }
    }
    fclose(f);
  }
  f = fopen(ini, "a");
  if (f) {
    fprintf(f, "\n[default]\n%s\n", entry);
    fclose(f);
  }
}

static int port_open_local(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return 0;
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  int ok = (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0);
  close(fd);
  return ok;
}

static int launch_daemon_via_binloader(const char *elf_path) {
  if (port_open_local(7520)) {
    return 1;
  }
  int in = open(elf_path, O_RDONLY);
  if (in < 0) return 0;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    close(in);
    return 0;
  }
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = htons(9090);
  inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
    char buf[32768];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
      ssize_t off = 0;
      while (off < n) {
        ssize_t w = send(fd, buf + off, (size_t)(n - off), 0);
        if (w <= 0) break;
        off += w;
      }
    }
  }
  close(fd);
  close(in);
  for (int i = 0; i < 20; i++) {
    if (port_open_local(7520)) return 1;
    usleep(250000);
  }
  return 0;
}

static void show_notice(int32_t user_id, const char *text) {
  sceSysmoduleLoadModule(ORBIS_SYSMODULE_MESSAGE_DIALOG);
  if (sceMsgDialogInitialize() < 0) return;
  OrbisMsgDialogUserMessageParam umsg;
  memset(&umsg, 0, sizeof(umsg));
  umsg.buttonType = ORBIS_MSG_DIALOG_BUTTON_TYPE_OK;
  umsg.msg = text;

  OrbisMsgDialogParam param;
  memset(&param, 0, sizeof(param));
  param.baseParam.size = (uint32_t)sizeof(param.baseParam);
  param.baseParam.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&param.baseParam);
  param.size = sizeof(param);
  param.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
  param.userMsgParam = &umsg;
  param.userId = user_id;

  if (sceMsgDialogOpen(&param) >= 0) {
    while (sceMsgDialogUpdateStatus() == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
      video_present();
      usleep(16667);
    }
    sceMsgDialogClose();
  }
  sceMsgDialogTerminate();
}

int main(void) {
  if (sceCommonDialogInitialize() < 0 || sceSysmoduleLoadModule(ORBIS_SYSMODULE_WEB_BROWSER_DIALOG) < 0) {
    return 0;
  }
  sceUserServiceInitialize(NULL);

  mkdir("/data/orbiscast", 0755);
  mkdir("/data/GoldHEN", 0755);
  mkdir("/data/GoldHEN/plugins", 0755);

  copy_file("/app0/orbiscast_audio_tap.prx", "/data/GoldHEN/plugins/orbiscast_audio_tap.prx");
  register_goldhen_plugin();
  copy_file("/app0/orbiscast-daemon.elf", "/data/orbiscast/orbiscast-daemon.elf");
  int daemon_up = launch_daemon_via_binloader("/data/orbiscast/orbiscast-daemon.elf");

  int32_t user_id = 0;
  sceUserServiceGetInitialUser(&user_id);
  if (video_init() < 0) {
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }
  video_present();
  // The splash screen stays above the browser dialog until the app hides it.
  sceSystemServiceHideSplashScreen();

  if (!daemon_up) {
    show_notice(user_id,
                "OrbisCast couldn't start.\nIf Remote Play is connected, disconnect it first. Otherwise turn on BinLoader Server in GoldHEN Settings. Then open OrbisCast again.");
    sceSystemServiceLoadExec("exit", NULL);
    return 0;
  }

  oc_web_dialog_param_t param;
  memset(&param, 0, sizeof(param));
  param.base.size = (uint32_t)sizeof(param.base);
  param.base.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uint64_t)(uintptr_t)&param.base);
  param.size = sizeof(param);
  // Custom mode with no parts: a full-screen page without the address bar or button guide.
  // Open rejects it (0x80b8000a) unless header_width is set.
  param.mode = 2;
  param.width = OC_VIDEO_WIDTH;
  param.height = OC_VIDEO_HEIGHT;
  param.header_width = OC_VIDEO_WIDTH;
  param.user_id = user_id;
  param.url = "http://127.0.0.1:7520/app";

  if (sceWebBrowserDialogInitialize() >= 0) {
    if (sceWebBrowserDialogOpen(&param) >= 0) {
      while (sceWebBrowserDialogUpdateStatus() == ORBIS_COMMON_DIALOG_STATUS_RUNNING) {
        video_present();
        usleep(16667);
      }
      sceWebBrowserDialogClose();
    }
    sceWebBrowserDialogTerminate();
  }

  sceSystemServiceLoadExec("exit", NULL);
  return 0;
}
