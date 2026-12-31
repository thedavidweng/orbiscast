#ifndef PS4_STREAM_RTMP_BRIDGE_H
#define PS4_STREAM_RTMP_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifndef ORBISCAST_DIR
#define ORBISCAST_DIR "/data/orbiscast"
#endif

#define PS4_RTMP_RING_SLOTS 128
#define PS4_RTMP_RING_AUDIO_RESERVE 16
#define PS4_RTMP_RING_MAX_BYTES (4 * 1024 * 1024)

int ps4_rtmp_ring_video_full(size_t count, size_t ring_bytes, size_t len);
int ps4_rtmp_ring_audio_full(size_t count);

/* Fails only when url is not a stream address. One that can't be stored is used until the daemon stops. */
int ps4_rtmp_bridge_set_config(const char *url);
int ps4_rtmp_bridge_has_config(void);
/* Writes settings.json. A failure shows up as store_error in the status. */
int ps4_rtmp_bridge_store_settings(const char *json, size_t len);
/* service is "Twitch" or "YouTube". save and select also make the address the active destination. */
int ps4_rtmp_bridge_save_account(const char *service, const char *url);
int ps4_rtmp_bridge_select_account(const char *service);
int ps4_rtmp_bridge_forget_account(const char *service);
/* Stores the active address for a service signed in before addresses were kept per service. */
int ps4_rtmp_bridge_keep_account(const char *service);
/* Microphone in the broadcast: 0 off (the default), 1 automatic, otherwise a fixed gain
 * in percent, up to 1600 (+24 dB). */
int ps4_rtmp_bridge_set_mic(int percent);
void ps4_rtmp_bridge_set_bitrate_kbps(int kbps);
int ps4_rtmp_bridge_start(const char *url, int width, int height, int fps, int audio_rate, int audio_channels);
void ps4_rtmp_bridge_set_sps_pps(const uint8_t *sps, size_t sps_len, const uint8_t *pps, size_t pps_len);
void ps4_rtmp_bridge_stop(void);
void ps4_rtmp_bridge_release_ring(void);
void ps4_rtmp_bridge_feed_video(const uint8_t *annexb, size_t len, uint32_t pts90k, int is_key);
void ps4_rtmp_bridge_feed_aac(const uint8_t *aac_raw, size_t len);
/* Next media time: last_us plus the source's own step, kept close to the wall clock now_us. */
uint64_t ps4_rtmp_media_time(uint64_t last_us, int64_t step_us, uint64_t now_us);
void ps4_rtmp_bridge_set_standby(int standby);
int ps4_rtmp_bridge_is_standby(void);
typedef enum {
  OC_START_ERR_LAYOUT = 1,
  OC_START_ERR_OWNERSHIP = 2,
  OC_START_ERR_INIT = 3,
  OC_START_ERR_OPEN = 4,
  OC_START_ERR_HTTP = 5,
  OC_START_ERR_GENERIC = 6
} oc_startup_err_t;

void ps4_rtmp_bridge_notify(const char *msg);
/* Empty string when the console has no network address. */
void ps4_rtmp_bridge_lan_ip(char *out, size_t cap);
size_t ps4_rtmp_bridge_format_ready(char *out, size_t cap, int port, int default_port);
size_t ps4_rtmp_bridge_format_startup_error(char *out,
                                            size_t cap,
                                            oc_startup_err_t kind,
                                            uint32_t fw_version,
                                            int rc,
                                            int port_start,
                                            int port_end);
void ps4_rtmp_bridge_notify_ready(int port, int default_port);
void ps4_rtmp_bridge_notify_startup_error(oc_startup_err_t kind,
                                          uint32_t fw_version,
                                          int rc,
                                          int port_start,
                                          int port_end);
int ps4_rtmp_bridge_is_active(void);
size_t ps4_rtmp_bridge_status_json(char *out, size_t cap);

#endif
