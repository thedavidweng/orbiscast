#ifndef ORBISCAST_XMB_UI_H
#define ORBISCAST_XMB_UI_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "xmb_gfx.h"

typedef struct {
  int active;
  int connected;
  int configured;
  int standby;
  uint64_t uptime_s;
  uint64_t kbps;
  uint64_t frames_sent;
  uint64_t audio_sent;
  uint64_t frames_dropped;
  uint64_t reconnects;
  char lan_ip[64];
  char live_service[64];
  char live_host[64];
  char dest[64];
  char twitch_login[64];
  char twitch_id[64];
  char youtube_name[96];
  int mic; /* 0 off, 1 automatic, else a fixed gain in percent; -1: this daemon has no microphone setting */
  int recording;
  uint64_t rec_seconds;
  int height;
  int fps;
  int profile_changing;
  int resolutions[6];
  int res_count;
  int bitrate_kbps;
  int bitrate_max_kbps;
  int bitrate_changing;
  int rec_count;
  uint64_t rec_bytes;
} oc_state_t;

typedef struct {
  char title[96];
  char sub[160];
  char val[64];
  int disabled;
  int action_id;
} oc_row_t;

enum {
  ACT_NONE = 0,
  ACT_TOGGLE_LIVE = 1,
  ACT_TOGGLE_REC = 2,
  ACT_SWITCH_RES = 3,
  ACT_SWITCH_BITRATE = 13,
  ACT_SIGNIN_TWITCH = 4,
  ACT_SIGNIN_YOUTUBE = 5,
  ACT_SIGNOUT_TWITCH = 6,
  ACT_KEY_BILIBILI = 7,
  ACT_KEY_CUSTOM = 8,
  ACT_KEY_TWITCH = 9,
  ACT_KEY_YOUTUBE = 10,
  ACT_KEY_FACEBOOK = 11,
  ACT_KEY_RESTREAM = 12,
  ACT_SIGNOUT_YOUTUBE = 15,
  ACT_SWITCH_MIC = 16,
  ACT_STAR = 14, /* focusing the row swaps the QR card to the repository */
};

#define OC_REPO_URL "https://github.com/thedavidweng/orbiscast" /* the QR encoder takes at most 42 bytes */

#define OC_CAT_COUNT 6
#define OC_MAX_ROWS 10
#define OC_MAX_OPTIONS 8

static const char *const k_oc_cats[OC_CAT_COUNT] = {
    "Broadcast", "Destination", "Stream info", "Capture", "Controls", "About"
};

static const int k_oc_bitrate_presets[] = {1000, 1500, 2500, 3500, 4500, 6000, 8000, 10000};
static const int k_oc_bitrate_preset_count = (int)(sizeof(k_oc_bitrate_presets) / sizeof(k_oc_bitrate_presets[0]));

static const int k_oc_mic_settings[] = {0, 1, 100, 200, 400, 800, 1600};
static const char *const k_oc_mic_names[] = {"Off", "Auto", "0 dB", "+6 dB", "+12 dB", "+18 dB", "+24 dB"};
#define OC_MIC_SETTINGS (int)(sizeof(k_oc_mic_settings) / sizeof(k_oc_mic_settings[0]))

static inline const char *oc_bitrate_tier(int kbps) {
  switch (kbps) {
    case 1000: return "Very low";
    case 1500: return "Low";
    case 2500: return "Standard";
    case 3500: return "Medium";
    case 4500: return "High";
    case 6000: return "Best";
    case 8000: return "Ultra";
    case 10000: return "Max";
    default: return "Custom";
  }
}

/* The values a row offers in the side panel; *current is the index in use. */
static inline int oc_options(const oc_state_t *st, int action_id, int *values, int *current) {
  int bitrate = action_id == ACT_SWITCH_BITRATE;
  if (action_id == ACT_SWITCH_MIC) {
    int n = OC_MIC_SETTINGS;
    *current = 0;
    for (int i = 0; i < n; i++) {
      values[i] = k_oc_mic_settings[i];
      if (values[i] == st->mic) *current = i;
    }
    return n;
  }
  const int *all = bitrate ? k_oc_bitrate_presets : st->resolutions;
  int count = bitrate ? k_oc_bitrate_preset_count : st->res_count;
  int in_use = bitrate ? st->bitrate_kbps : st->height;
  int n = 0;
  *current = 0;
  for (int i = 0; i < count && n < OC_MAX_OPTIONS; i++) {
    if (bitrate && all[i] > st->bitrate_max_kbps) continue;
    if (all[i] == in_use) *current = n;
    values[n++] = all[i];
  }
  return n;
}

static inline void oc_format_option(int action_id, int value, char *out, size_t cap) {
  if (action_id == ACT_SWITCH_BITRATE)
    snprintf(out, cap, "%s \xc2\xb7 %.1f Mbps", oc_bitrate_tier(value), (double)value / 1000.0);
  else if (action_id == ACT_SWITCH_MIC) {
    const char *name = "Custom";
    for (int i = 0; i < OC_MIC_SETTINGS; i++) {
      if (k_oc_mic_settings[i] == value) name = k_oc_mic_names[i];
    }
    snprintf(out, cap, "%s", name);
  } else
    snprintf(out, cap, "%dp", value);
}

static inline void oc_format_clock(uint64_t s, char *out, size_t cap) {
  snprintf(out, cap, "%llu:%02llu:%02llu",
           (unsigned long long)(s / 3600ULL),
           (unsigned long long)((s / 60ULL) % 60ULL),
           (unsigned long long)(s % 60ULL));
}

static int oc_build_rows(int cat, uint16_t port, const oc_state_t *st, oc_row_t *rows) {
  int n = 0;
  char clk[32];
  const char *dest = st->live_service[0] ? st->live_service
                                         : (st->dest[0] ? st->dest : (st->live_host[0] ? st->live_host : "your RTMP server"));
  int has_tw = (st->twitch_login[0] != '\0');
  int has_yt = (st->youtube_name[0] != '\0');
  int tw_on = has_tw && strcmp(st->dest, "Twitch") == 0;
  int yt_on = has_yt && strcmp(st->dest, "YouTube") == 0;

  if (cat == 0) { /* Broadcast */
    oc_format_clock(st->uptime_s, clk, sizeof(clk));
    snprintf(rows[n].title, sizeof(rows[n].title), "%s", st->active ? "End broadcast" : "Go live");
    if (st->active) {
      if (st->connected)
        snprintf(rows[n].sub, sizeof(rows[n].sub), "Live on %s for %s", dest, clk);
      else
        snprintf(rows[n].sub, sizeof(rows[n].sub), "Connecting\xe2\x80\xa6");
    } else if (st->standby) {
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Paused while Remote Play is connected");
    } else if (st->configured) {
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Streams to %s", dest);
    } else {
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Choose a destination first");
    }
    rows[n].val[0] = '\0';
    rows[n].disabled = (!st->active && (!st->configured || st->standby));
    rows[n].action_id = ACT_TOGGLE_LIVE;
    n++;

    int locked = st->active || st->recording || st->standby;
    int busy_q = st->bitrate_changing || st->profile_changing;
    snprintf(rows[n].title, sizeof(rows[n].title), "Resolution");
    if (st->standby)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Locked while Remote Play is connected");
    else if (locked)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Locked while %s", st->active ? "live" : "recording");
    else if (st->profile_changing)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Applying new resolution\xe2\x80\xa6");
    else if (st->res_count <= 1)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "%dp hardware capture", st->height > 0 ? st->height : 720);
    else
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Picture size for broadcasts and recordings");
    if (st->height > 0)
      oc_format_option(ACT_SWITCH_RES, st->height, rows[n].val, sizeof(rows[n].val));
    else
      snprintf(rows[n].val, sizeof(rows[n].val), "\xe2\x80\x94");
    rows[n].disabled = locked || st->res_count <= 1 || busy_q;
    rows[n].action_id = ACT_SWITCH_RES;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "Bitrate");
    if (st->standby)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Locked while Remote Play is connected");
    else if (locked)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Locked while %s", st->active ? "live" : "recording");
    else if (st->bitrate_changing)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Applying new bitrate\xe2\x80\xa6");
    else
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Lower for slower upload speeds");
    if (st->bitrate_kbps > 0)
      oc_format_option(ACT_SWITCH_BITRATE, st->bitrate_kbps, rows[n].val, sizeof(rows[n].val));
    else
      snprintf(rows[n].val, sizeof(rows[n].val), "\xe2\x80\x94");
    rows[n].disabled = locked || busy_q;
    rows[n].action_id = ACT_SWITCH_BITRATE;
    n++;

    if (st->mic >= 0) {
      snprintf(rows[n].title, sizeof(rows[n].title), "Microphone");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Adds your headset microphone to the broadcast");
      oc_format_option(ACT_SWITCH_MIC, st->mic, rows[n].val, sizeof(rows[n].val));
      rows[n].disabled = 0;
      rows[n].action_id = ACT_SWITCH_MIC;
      n++;
    }

    snprintf(rows[n].title, sizeof(rows[n].title), "Health");
    if (st->connected) {
      uint64_t total = st->frames_sent + st->frames_dropped;
      if (total > 0) {
        double pct = 100.0 * (double)st->frames_dropped / (double)total;
        snprintf(rows[n].sub, sizeof(rows[n].sub), "%.1f Mbps upload \xc2\xb7 %llu dropped frames (%.2f%%)",
                 (double)st->kbps / 1000.0, (unsigned long long)st->frames_dropped, pct);
      } else {
        snprintf(rows[n].sub, sizeof(rows[n].sub), "%.1f Mbps upload \xc2\xb7 %llu dropped frames",
                 (double)st->kbps / 1000.0, (unsigned long long)st->frames_dropped);
      }
    } else if (st->height > 0) {
      if (st->bitrate_kbps > 0)
        snprintf(rows[n].sub, sizeof(rows[n].sub), "%dp%d \xc2\xb7 %.1f Mbps ready",
                 st->height, st->fps ? st->fps : 60, (double)st->bitrate_kbps / 1000.0);
      else
        snprintf(rows[n].sub, sizeof(rows[n].sub), "%dp%d capture ready", st->height, st->fps ? st->fps : 60);
    } else {
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Waiting for capture");
    }
    rows[n].val[0] = '\0';
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "Reconnect automatically");
    snprintf(rows[n].sub, sizeof(rows[n].sub), "Retries when the network drops");
    if (st->reconnects > 0)
      snprintf(rows[n].val, sizeof(rows[n].val), "%llu so far", (unsigned long long)st->reconnects);
    else
      snprintf(rows[n].val, sizeof(rows[n].val), "On");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;
  } else if (cat == 1) { /* Destination */
    if (has_tw) {
      snprintf(rows[n].title, sizeof(rows[n].title), "Twitch \xc2\xb7 @%s", st->twitch_login);
      snprintf(rows[n].sub, sizeof(rows[n].sub), tw_on ? "Signed in \xc2\xb7 key synced to console" : "Signed in \xc2\xb7 select to stream here");
      snprintf(rows[n].val, sizeof(rows[n].val), "%s", tw_on ? "Selected" : "");
    } else {
      snprintf(rows[n].title, sizeof(rows[n].title), "Sign in with Twitch");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Gets your stream key from your Twitch account");
      rows[n].val[0] = '\0';
    }
    rows[n].disabled = 0;
    rows[n].action_id = ACT_SIGNIN_TWITCH;
    n++;

    if (has_yt) {
      snprintf(rows[n].title, sizeof(rows[n].title), "YouTube \xc2\xb7 %s", st->youtube_name);
      snprintf(rows[n].sub, sizeof(rows[n].sub), yt_on ? "Signed in \xc2\xb7 key synced to console" : "Signed in \xc2\xb7 select to stream here");
      snprintf(rows[n].val, sizeof(rows[n].val), "%s", yt_on ? "Selected" : "");
    } else {
      snprintf(rows[n].title, sizeof(rows[n].title), "Sign in with YouTube");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Gets your stream key from your YouTube account");
      rows[n].val[0] = '\0';
    }
    rows[n].disabled = 0;
    rows[n].action_id = ACT_SIGNIN_YOUTUBE;
    n++;

    if (has_tw) {
      snprintf(rows[n].title, sizeof(rows[n].title), "Sign out of Twitch");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Removes @%s from the console", st->twitch_login);
      rows[n].val[0] = '\0';
      rows[n].disabled = 0;
      rows[n].action_id = ACT_SIGNOUT_TWITCH;
      n++;
    }
    if (has_yt) {
      snprintf(rows[n].title, sizeof(rows[n].title), "Sign out of YouTube");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Removes %s from the console", st->youtube_name);
      rows[n].val[0] = '\0';
      rows[n].disabled = 0;
      rows[n].action_id = ACT_SIGNOUT_YOUTUBE;
      n++;
    }

    int fb_sel = (strcmp(st->dest, "Facebook Live") == 0);
    snprintf(rows[n].title, sizeof(rows[n].title), "Facebook Live");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             fb_sel ? "Selected \xc2\xb7 key saved on console" : "Enter your Facebook Live stream key");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", fb_sel ? "Selected" : "");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_KEY_FACEBOOK;
    n++;

    int rs_sel = (strcmp(st->dest, "Restream") == 0);
    snprintf(rows[n].title, sizeof(rows[n].title), "Restream");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             rs_sel ? "Selected \xc2\xb7 key saved on console" : "Enter your Restream stream key");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", rs_sel ? "Selected" : "");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_KEY_RESTREAM;
    n++;

    int bili_sel = (strcmp(st->dest, "Bilibili") == 0);
    snprintf(rows[n].title, sizeof(rows[n].title), "Bilibili");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             bili_sel ? "Selected \xc2\xb7 key saved on console" : "Enter your Bilibili stream key");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", bili_sel ? "Selected" : "");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_KEY_BILIBILI;
    n++;

    int cust_sel = (strcmp(st->dest, "Custom RTMP") == 0);
    snprintf(rows[n].title, sizeof(rows[n].title), "Custom RTMP");
    snprintf(rows[n].sub, sizeof(rows[n].sub), "Enter a full rtmp:// or rtmps:// address with the key");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", cust_sel ? "Selected" : "");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_KEY_CUSTOM;
    n++;

    int twk_sel = (!has_tw && strcmp(st->dest, "Twitch") == 0);
    snprintf(rows[n].title, sizeof(rows[n].title), "Twitch stream key");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             twk_sel ? "Selected \xc2\xb7 key saved on console" : "Enter your Twitch stream key");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", twk_sel ? "Selected" : "");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_KEY_TWITCH;
    n++;

    int ytk_sel = (!has_yt && strcmp(st->dest, "YouTube") == 0);
    snprintf(rows[n].title, sizeof(rows[n].title), "YouTube stream key");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             ytk_sel ? "Selected \xc2\xb7 key saved on console" : "Enter your YouTube stream key");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", ytk_sel ? "Selected" : "");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_KEY_YOUTUBE;
    n++;
  } else if (cat == 2) { /* Stream info */
    if (!has_tw) {
      snprintf(rows[n].title, sizeof(rows[n].title), "Sign in with Twitch");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Edit the title and category and save clips");
      rows[n].val[0] = '\0';
      rows[n].disabled = 0;
      rows[n].action_id = ACT_SIGNIN_TWITCH;
      n++;
    } else {
      snprintf(rows[n].title, sizeof(rows[n].title), "Title, category & clips");
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Signed in as @%s \xc2\xb7 edit title & clips in Web Studio", st->twitch_login);
      snprintf(rows[n].val, sizeof(rows[n].val), "Web Studio");
      rows[n].disabled = 0;
      rows[n].action_id = ACT_NONE;
      n++;
    }
  } else if (cat == 3) { /* Capture */
    oc_format_clock(st->rec_seconds, clk, sizeof(clk));
    snprintf(rows[n].title, sizeof(rows[n].title), "Record on console");
    if (st->recording)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Recording \xc2\xb7 %s", clk);
    else
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Saves MP4 files on the console");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", st->recording ? "On" : "Off");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_TOGGLE_REC;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "Recordings");
    if (st->rec_count > 0)
      snprintf(rows[n].sub, sizeof(rows[n].sub), "%d on console \xc2\xb7 %.1f GB",
               st->rec_count, (double)st->rec_bytes / 1073741824.0);
    else
      snprintf(rows[n].sub, sizeof(rows[n].sub), "None yet");
    snprintf(rows[n].val, sizeof(rows[n].val), "Manage in Web Studio");
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;
  } else if (cat == 4) { /* Controls */
    snprintf(rows[n].title, sizeof(rows[n].title), "Quick menu");
    snprintf(rows[n].sub, sizeof(rows[n].sub), "Hold L1 + R1 + Touchpad in a game");
    rows[n].val[0] = '\0';
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "Go live or end");
    snprintf(rows[n].sub, sizeof(rows[n].sub), "Hold L1 + R1 + L3 in a game");
    rows[n].val[0] = '\0';
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;
  } else { /* About */
    snprintf(rows[n].title, sizeof(rows[n].title), "Web Studio");
    if (st->lan_ip[0])
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Open http://%s:%u on a phone or laptop on the same network",
               st->lan_ip, (unsigned)port);
    else
      snprintf(rows[n].sub, sizeof(rows[n].sub), "Open http://<PS4 IP>:%u on a phone or laptop on the same network",
               (unsigned)port);
    rows[n].val[0] = '\0';
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "PS4 IP address");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             st->lan_ip[0] ? "Detected on your local network"
                           : "Settings \xe2\x80\xba Network \xe2\x80\xba View Connection Status");
    snprintf(rows[n].val, sizeof(rows[n].val), "%s", st->lan_ip);
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "Game audio");
    snprintf(rows[n].sub, sizeof(rows[n].sub),
             st->audio_sent > 0 ? "Connected" : "Starts with the first game you open");
    rows[n].val[0] = '\0';
    rows[n].disabled = 0;
    rows[n].action_id = ACT_NONE;
    n++;

    snprintf(rows[n].title, sizeof(rows[n].title), "Star OrbisCast on GitHub");
    snprintf(rows[n].sub, sizeof(rows[n].sub), "Scan the code with your phone to support the project");
    rows[n].val[0] = '\0';
    rows[n].disabled = 0;
    rows[n].action_id = ACT_STAR;
    n++;
  }
  return n;
}

typedef struct {
  int cat;
  int item;
  float cat_anim;
  float item_anim;
  float scroll_anim;
  float list_alpha;
  float list_shift_x;
  float toast_alpha;
  int enter_cross;
  uint16_t port;
  const char *toast;
  const xmb_qr_t *qr;
  const char *qr_url;
  const char *qr_label;
  int signing;
  const char *signin_title;
  const char *signin_url;
  const char *signin_code;
  const char *signin_wait;
  int menu_action; /* row whose options the side panel lists */
  float menu_item_anim;
  float menu_open; /* 0 hidden, 1 fully slid in */
} oc_render_params_t;

static void oc_render_menu(uint32_t *fb, const xmb_fonts_t *ft, const oc_state_t *st, const oc_render_params_t *p) {
  const float w = 640.0f;
  const float x = (float)XMB_W - w * p->menu_open;
  xmb_aa_rrect(fb, x, -2.0f, w + 2.0f, (float)XMB_H + 4.0f, 0.0f, xmb_argb(255, 20, 21, 23), 1.0f, xmb_argb(36, 255, 255, 255));
  xmb_draw_text(fb, ft, XMB_FONT_SB_36, x + 64.0f, 200.0f, xmb_argb(255, 247, 248, 248),
                p->menu_action == ACT_SWITCH_BITRATE ? "Bitrate" : p->menu_action == ACT_SWITCH_MIC ? "Microphone" : "Resolution", 0.0f);

  int values[OC_MAX_OPTIONS], current;
  int n = oc_options(st, p->menu_action, values, &current);
  const float top = 288.0f, stride = 76.0f, row_h = 68.0f;
  xmb_aa_rrect(fb, x + 36.0f, top + p->menu_item_anim * stride, w - 72.0f, row_h, 18.0f,
               xmb_argb(255, 38, 39, 43), 2.0f, xmb_argb(178, 255, 255, 255));
  for (int i = 0; i < n; i++) {
    char label[64];
    float y = top + (float)i * stride;
    oc_format_option(p->menu_action, values[i], label, sizeof(label));
    xmb_draw_text(fb, ft, XMB_FONT_SB_28, x + 112.0f, y + 18.0f, xmb_argb(255, 247, 248, 248), label, 0.0f);
    if (i == current) {
      xmb_aa_seg(fb, x + 64.0f, y + 35.0f, x + 72.0f, y + 43.0f, 3.0f, xmb_argb(255, 247, 248, 248));
      xmb_aa_seg(fb, x + 72.0f, y + 43.0f, x + 88.0f, y + 25.0f, 3.0f, xmb_argb(255, 247, 248, 248));
    }
  }
}

static void oc_render_frame(uint32_t *fb, const uint32_t *bg, const xmb_fonts_t *ft,
                            const oc_state_t *st, const oc_render_params_t *p) {
  /* 1. Fast cached-RAM copy of pre-rendered radial gradient + sphere + orbital arcs */
  memcpy(fb, bg, (size_t)XMB_W * XMB_H * 4u);

  /* 2. Top bar: left=96, right=1824, top=64 */
  xmb_draw_brand_logo(fb, 96.0f, 64.0f, 40.0f);
  xmb_draw_text(fb, ft, XMB_FONT_SB_28, 156.0f, 67.0f, xmb_argb(255, 247, 248, 248), "OrbisCast", 0.0f);

  char hint[128];
  if (st->lan_ip[0])
    snprintf(hint, sizeof(hint), "Web Studio: http://%s:%u", st->lan_ip, (unsigned)p->port);
  else
    snprintf(hint, sizeof(hint), "Web Studio: http://<PS4 IP>:%u", (unsigned)p->port);
  float hint_w = xmb_measure_text(ft, XMB_FONT_REG_22, hint);
  float hint_x = 1824.0f - hint_w;
  xmb_draw_text(fb, ft, XMB_FONT_REG_22, hint_x, 71.0f, xmb_argb(255, 138, 143, 152), hint, 0.0f);

  /* Status pill to the left of hint (24px gap) */
  char pill_txt[96];
  uint32_t pill_bg = xmb_argb(255, 23, 24, 27);
  uint32_t pill_fg = xmb_argb(255, 208, 214, 224);
  uint32_t dot_col = xmb_argb(255, 98, 102, 109);
  if (st->standby) {
    snprintf(pill_txt, sizeof(pill_txt), "Paused \xc2\xb7 Remote Play");
    dot_col = xmb_argb(255, 242, 201, 76);
  } else if (st->connected) {
    char clk[32];
    oc_format_clock(st->uptime_s, clk, sizeof(clk));
    snprintf(pill_txt, sizeof(pill_txt), "Live \xc2\xb7 %s", clk);
    pill_bg = xmb_argb(31, 235, 87, 87);
    pill_fg = xmb_argb(255, 255, 155, 155);
    dot_col = xmb_argb(255, 235, 87, 87);
  } else if (st->active) {
    snprintf(pill_txt, sizeof(pill_txt), "Connecting\xe2\x80\xa6");
    dot_col = xmb_argb(255, 242, 201, 76);
  } else if (st->configured) {
    snprintf(pill_txt, sizeof(pill_txt), "Ready \xc2\xb7 %s", st->dest[0] ? st->dest : "RTMP");
    dot_col = xmb_argb(255, 76, 183, 130);
  } else {
    snprintf(pill_txt, sizeof(pill_txt), "Not set up");
  }
  float ptxt_w = xmb_measure_text(ft, XMB_FONT_REG_22, pill_txt);
  float pill_w = 20.0f + 12.0f + 12.0f + ptxt_w + 20.0f;
  float pill_h = 44.0f;
  float pill_x = hint_x - 24.0f - pill_w;
  float pill_y = 62.0f;
  xmb_aa_rrect(fb, pill_x, pill_y, pill_w, pill_h, 22.0f, pill_bg, 1.0f, xmb_argb(20, 255, 255, 255));
  xmb_aa_disc(fb, pill_x + 26.0f, pill_y + pill_h * 0.5f, 6.0f, dot_col);
  xmb_draw_text(fb, ft, XMB_FONT_REG_22, pill_x + 44.0f, pill_y + 9.0f, pill_fg, pill_txt, 0.0f);

  if (p->signing) {
    /* Exact 1:1 web/app.html .signin view: left=560 (35rem), top=344 (21.5rem) */
    const float sx = 560.0f;
    float sy = 344.0f;
    if (p->signin_title && p->signin_title[0]) {
      xmb_draw_text(fb, ft, XMB_FONT_SB_40, sx, sy, xmb_argb(255, 247, 248, 248), p->signin_title, 0.0f);
    }
    sy += 84.0f;
    xmb_draw_text(fb, ft, XMB_FONT_REG_22, sx, sy, xmb_argb(255, 138, 143, 152),
                  "On your phone or computer, go to", 0.0f);
    sy += 34.0f;
    if (p->signin_url && p->signin_url[0]) {
      xmb_draw_text(fb, ft, XMB_FONT_SB_36, sx, sy, xmb_argb(255, 247, 248, 248), p->signin_url, 0.0f);
    }
    sy += 82.0f;
    xmb_draw_text(fb, ft, XMB_FONT_REG_22, sx, sy, xmb_argb(255, 138, 143, 152),
                  "and enter this code", 0.0f);
    sy += 38.0f;
    float wait_x = sx;
    if (p->signin_code && p->signin_code[0]) {
      float cw = xmb_measure_text_tracked(ft, XMB_FONT_SB_64, p->signin_code, 12.8f);
      float bw = cw + 56.0f;
      float bh = 96.0f;
      xmb_aa_rrect(fb, sx, sy, bw, bh, 18.0f, xmb_argb(255, 31, 32, 35), 1.0f, xmb_argb(36, 255, 255, 255));
      xmb_draw_text_tracked(fb, ft, XMB_FONT_SB_64, sx + 28.0f, sy + 14.0f,
                            xmb_argb(255, 247, 248, 248), p->signin_code, 0.0f, 12.8f);
      wait_x = sx + bw + 40.0f;
    }
    if (p->signin_wait && p->signin_wait[0]) {
      xmb_draw_text(fb, ft, XMB_FONT_REG_22, wait_x, sy + 36.0f,
                    xmb_argb(255, 138, 143, 152), p->signin_wait, 0.0f);
    }
  } else {
    /* 3. XMB Category ribbon: top=240, active tile left edge aligned to x=560 (center=608), spacing=220 */
    const float base_cx = 608.0f;
    const float cat_top = 240.0f;
    const float cat_step = 220.0f;
    for (int i = 0; i < OC_CAT_COUNT; i++) {
      float cx = base_cx + ((float)i - p->cat_anim) * cat_step;
      if (cx < -120.0f || cx > XMB_W + 120.0f) continue;
      float dist = fabsf((float)i - p->cat_anim);
      float focus = xmb_clampf(1.0f - dist, 0.0f, 1.0f);
      float scale = 0.80f + 0.20f * focus;
      float alpha = 0.50f + 0.50f * focus;
      float tile = 96.0f * scale;
      float tx = cx - tile * 0.5f;
      float ty = cat_top;
      float rad = 28.0f * scale;

      uint8_t br = (uint8_t)(20.0f + (38.0f - 20.0f) * focus + 0.5f);
      uint8_t bg_c = (uint8_t)(21.0f + (39.0f - 21.0f) * focus + 0.5f);
      uint8_t bb = (uint8_t)(23.0f + (43.0f - 23.0f) * focus + 0.5f);
      uint8_t ba = (uint8_t)(255.0f * alpha + 0.5f);
      uint32_t border_col = focus > 0.05f ? xmb_argb((uint8_t)(178.0f * focus + 0.5f), 255, 255, 255) : 0;
      xmb_aa_rrect(fb, tx, ty, tile, tile, rad, xmb_argb(ba, br, bg_c, bb),
                   focus > 0.05f ? 2.0f : 0.0f, border_col);
      xmb_draw_cat_icon(fb, i, cx, ty + tile * 0.5f, 48.0f * scale, alpha);

      if (focus > 0.25f) {
        float la = xmb_clampf((focus - 0.25f) / 0.75f, 0.0f, 1.0f);
        float lw = xmb_measure_text(ft, XMB_FONT_SB_24, k_oc_cats[i]);
        xmb_draw_text(fb, ft, XMB_FONT_SB_24, cx - lw * 0.5f, cat_top + 110.0f,
                      xmb_argb((uint8_t)(255.0f * la + 0.5f), 247, 248, 248), k_oc_cats[i], 0.0f);
      }
    }

    /* 4. Item list: left=560, top=440, bottom=940 (max 5 visible rows with smooth scroll) */
    oc_row_t rows[OC_MAX_ROWS];
    int nrows = oc_build_rows(p->cat, p->port, st, rows);
    const float list_x = 560.0f + p->list_shift_x;
    const float list_y = 440.0f;
    const float list_w = 896.0f;
    const float row_h = 92.0f;
    const float row_stride = 100.0f;
    const float list_bottom = 944.0f;
    float la = xmb_clampf(p->list_alpha, 0.0f, 1.0f) * (1.0f - 0.6f * p->menu_open);

    if (nrows > 0) {
      float fy = list_y + (p->item_anim - p->scroll_anim) * row_stride;
      if (fy >= list_y - 20.0f && fy + row_h <= list_bottom + 20.0f) {
        xmb_aa_rrect(fb, list_x, fy, list_w, row_h, 18.0f,
                     xmb_argb((uint8_t)(255.0f * la + 0.5f), 31, 32, 35),
                     2.0f, xmb_argb((uint8_t)(178.0f * la + 0.5f), 255, 255, 255));
      }
    }

    for (int i = 0; i < nrows; i++) {
      float ry = list_y + ((float)i - p->scroll_anim) * row_stride;
      if (ry + row_h < list_y || ry > list_bottom) continue;
      float edge_fade = 1.0f;
      if (ry < list_y) edge_fade = xmb_clampf(1.0f - (list_y - ry) / row_h, 0.0f, 1.0f);
      if (ry + row_h > list_bottom - 30.0f)
        edge_fade *= xmb_clampf((list_bottom - ry) / (row_h + 30.0f), 0.0f, 1.0f);
      float ra = la * edge_fade;
      if (ra < 0.03f) continue;

      float focus = xmb_clampf(1.0f - fabsf((float)i - p->item_anim), 0.0f, 1.0f);
      uint8_t ta = (uint8_t)(255.0f * ra + 0.5f);

      uint32_t title_col = rows[i].disabled ? xmb_argb(ta, 138, 143, 152) : xmb_argb(ta, 247, 248, 248);
      uint8_t sr = (uint8_t)(138.0f + (208.0f - 138.0f) * focus + 0.5f);
      uint8_t sg = (uint8_t)(143.0f + (214.0f - 143.0f) * focus + 0.5f);
      uint8_t sb = (uint8_t)(152.0f + (224.0f - 152.0f) * focus + 0.5f);
      uint32_t sub_col = xmb_argb(ta, sr, sg, sb);

      float vw = rows[i].val[0] ? xmb_measure_text(ft, XMB_FONT_REG_22, rows[i].val) : 0.0f;
      float text_max_w = list_w - 56.0f - (vw > 0.0f ? vw + 24.0f : 0.0f);

      xmb_draw_text(fb, ft, XMB_FONT_SB_28, list_x + 28.0f, ry + 18.0f, title_col, rows[i].title, text_max_w);
      xmb_draw_text(fb, ft, XMB_FONT_REG_20, list_x + 28.0f, ry + 54.0f, sub_col, rows[i].sub, text_max_w);
      if (rows[i].val[0]) {
        xmb_draw_text(fb, ft, XMB_FONT_REG_22, list_x + list_w - 28.0f - vw, ry + 34.0f, sub_col, rows[i].val, 0.0f);
      }
    }

    /* 5. Bottom-left QR code card (Web Studio, or the repository from its About row): left=96, bottom=144, width=304 */
    if (p->qr && p->qr->size > 0 && p->qr_url && p->qr_url[0]) {
      float qx = 96.0f;
      float qw = 304.0f;
      float qh = 330.0f;
      float qy = (float)XMB_H - 144.0f - qh;
      xmb_aa_rrect(fb, qx, qy, qw, qh, 20.0f, xmb_argb(235, 20, 21, 23), 1.0f, xmb_argb(20, 255, 255, 255));
      float bx = qx + (qw - 232.0f) * 0.5f;
      float by = qy + 20.0f;
      xmb_aa_rrect(fb, bx, by, 232.0f, 232.0f, 14.0f, xmb_argb(255, 255, 255, 255), 0.0f, 0);
      xmb_draw_qr(fb, p->qr, (int)bx, (int)by, 232);
      const char *ql = p->qr_label;
      float qlw = xmb_measure_text(ft, XMB_FONT_SB_20, ql);
      xmb_draw_text(fb, ft, XMB_FONT_SB_20, qx + (qw - qlw) * 0.5f, by + 246.0f,
                    xmb_argb(255, 247, 248, 248), ql, 0.0f);
      float quw = xmb_measure_text(ft, XMB_FONT_REG_16, p->qr_url);
      xmb_draw_text(fb, ft, XMB_FONT_REG_16, qx + (qw - quw) * 0.5f, by + 276.0f,
                    xmb_argb(255, 138, 143, 152), p->qr_url, qw - 24.0f);
    }
  }

  /* 6. Toast note: left=560, bottom=96 (y=956) */
  if (p->toast && p->toast[0] && p->toast_alpha > 0.02f) {
    uint8_t ta = (uint8_t)(255.0f * xmb_clampf(p->toast_alpha, 0.0f, 1.0f) + 0.5f);
    xmb_draw_text(fb, ft, XMB_FONT_REG_22, 560.0f, 956.0f, xmb_argb(ta, 247, 248, 248), p->toast, 960.0f);
  }

  if (p->menu_open > 0.0f) oc_render_menu(fb, ft, st, p);

  /* 7. Footer: left=96, right=1824, bottom=56 */
  const float foot_y = 994.0f;
  xmb_draw_text(fb, ft, XMB_FONT_REG_22, 96.0f, foot_y + 4.0f, xmb_argb(255, 138, 143, 152),
                "Hold L1 + R1 + Touchpad in a game to open the quick menu", 0.0f);

  if (p->signing) {
    float cancel_w = xmb_measure_text(ft, XMB_FONT_REG_22, "Cancel");
    float cancel_txt_x = 1824.0f - cancel_w;
    float cancel_ico_x = cancel_txt_x - 12.0f - 34.0f;
    xmb_draw_ps_btn(fb, cancel_ico_x, foot_y, !p->enter_cross);
    xmb_draw_text(fb, ft, XMB_FONT_REG_22, cancel_txt_x, foot_y + 4.0f, xmb_argb(255, 138, 143, 152), "Cancel", 0.0f);
  } else {
    const char *close = p->menu_open > 0.5f ? "Back" : "Close";
    float close_w = xmb_measure_text(ft, XMB_FONT_REG_22, close);
    float sel_w = xmb_measure_text(ft, XMB_FONT_REG_22, "Select");
    float close_txt_x = 1824.0f - close_w;
    float close_ico_x = close_txt_x - 12.0f - 34.0f;
    float sel_txt_x = close_ico_x - 40.0f - sel_w;
    float sel_ico_x = sel_txt_x - 12.0f - 34.0f;

    xmb_draw_ps_btn(fb, sel_ico_x, foot_y, p->enter_cross);
    xmb_draw_text(fb, ft, XMB_FONT_REG_22, sel_txt_x, foot_y + 4.0f, xmb_argb(255, 138, 143, 152), "Select", 0.0f);
    xmb_draw_ps_btn(fb, close_ico_x, foot_y, !p->enter_cross);
    xmb_draw_text(fb, ft, XMB_FONT_REG_22, close_txt_x, foot_y + 4.0f, xmb_argb(255, 138, 143, 152), close, 0.0f);
  }
}

#endif
