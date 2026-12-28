#include "../src/audio/tap_ports.h"
#include "../src/capture_quality.h"
#include "../src/hook_jump.h"
#include "../src/stream_target.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int run_rtmp_tests(void);

static void test_capture_bitrate_presets(void)
{
    size_t count = 0;
    const int *presets = ps4_capture_bitrate_presets(&count);
    assert(presets != 0);
    assert(count == 8);
    const int expect[] = {1000, 1500, 2500, 3500, 4500, 6000, 8000, 10000};
    for (size_t i = 0; i < count; i++) {
        assert(presets[i] == expect[i]);
        assert(ps4_capture_bitrate_valid(presets[i], PS4_CAPTURE_BITRATE_MAX_PS4_KBPS));
    }

    assert(ps4_capture_bitrate_valid(1000, 15000));
    assert(ps4_capture_bitrate_valid(15000, 15000));
    assert(!ps4_capture_bitrate_valid(999, 15000));
    assert(!ps4_capture_bitrate_valid(15001, 15000));
    assert(!ps4_capture_bitrate_valid(0, 15000));
    assert(!ps4_capture_bitrate_valid(-1000, 15000));
    assert(ps4_capture_bitrate_valid(30000, 30000));
    assert(!ps4_capture_bitrate_valid(30001, 30000));

    assert(strcmp(ps4_capture_bitrate_label(1000), "Very low") == 0);
    assert(strcmp(ps4_capture_bitrate_label(1500), "Low") == 0);
    assert(strcmp(ps4_capture_bitrate_label(2500), "Standard") == 0);
    assert(strcmp(ps4_capture_bitrate_label(3500), "Medium") == 0);
    assert(strcmp(ps4_capture_bitrate_label(4500), "High") == 0);
    assert(strcmp(ps4_capture_bitrate_label(6000), "Best") == 0);
    assert(strcmp(ps4_capture_bitrate_label(8000), "Ultra") == 0);
    assert(strcmp(ps4_capture_bitrate_label(10000), "Max") == 0);
    assert(strcmp(ps4_capture_bitrate_label(4501), "Custom") == 0);
    assert(strcmp(ps4_capture_bitrate_label(12000), "Custom") == 0);
}

static void test_capture_parse_query_int(void)
{
    int v = 0;
    assert(ps4_capture_parse_query_int("height=720", "height", &v) == 0);
    assert(v == 720);
    assert(ps4_capture_parse_query_int("bitrate_kbps=4500&height=1080", "height", &v) == 0);
    assert(v == 1080);
    assert(ps4_capture_parse_query_int("height=720&bitrate_kbps=4500", "bitrate_kbps", &v) == 0);
    assert(v == 4500);
    assert(ps4_capture_parse_query_int("a=1&height=20&b=3", "height", &v) == 0);
    assert(v == 20);
    assert(ps4_capture_parse_query_int("height=0720", "height", &v) == 0);
    assert(v == 720);

    v = -7;
    const char *bad[] = {
        "height=",
        "height=-1",
        "height=+5",
        "height= 5",
        "height=5 ",
        "height=12x",
        "height=720junk",
        "height=99999999999999999999",
        "height=2147483648",
        "xheight=720",
        "heigh=720",
        "other=1",
        "",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        assert(ps4_capture_parse_query_int(bad[i], "height", &v) != 0);
        assert(v == -7);
    }
    assert(ps4_capture_parse_query_int(0, "height", &v) != 0);
    assert(ps4_capture_parse_query_int("height=720", 0, &v) != 0);
    assert(ps4_capture_parse_query_int("height=720", "height", 0) != 0);

    /* A key that is a strict prefix of another must not match. */
    assert(ps4_capture_parse_query_int("height2=720", "height", &v) != 0);
}

static void test_capture_cfg_parse_and_format(void)
{
    int height = 0;
    int kbps = 0;
    assert(ps4_capture_cfg_parse("height=720\nbitrate_kbps=4500\n", &height, &kbps) == 0);
    assert(height == 720);
    assert(kbps == 4500);

    height = 0;
    kbps = 0;
    assert(ps4_capture_cfg_parse("\n# comment-like\nfoo=bar\nheight=1080\n\nbitrate_kbps=6000\n", &height, &kbps) == 0);
    assert(height == 1080);
    assert(kbps == 6000);

    /* Missing newline at end still parses. */
    height = 0;
    kbps = 0;
    assert(ps4_capture_cfg_parse("height=720", &height, &kbps) == 0);
    assert(height == 720);
    assert(kbps == 0);

    /* Malformed values never touch the outputs. */
    height = 111;
    kbps = 222;
    assert(ps4_capture_cfg_parse("height=abc\nbitrate_kbps=-5\n", &height, &kbps) != 0);
    assert(height == 111);
    assert(kbps == 222);
    assert(ps4_capture_cfg_parse("height=0\nbitrate_kbps=0\n", &height, &kbps) != 0);
    assert(height == 111);
    assert(kbps == 222);
    assert(ps4_capture_cfg_parse("height=\nbitrate_kbps=4500x\n", &height, &kbps) != 0);
    assert(height == 111);
    assert(kbps == 222);
    assert(ps4_capture_cfg_parse("", &height, &kbps) != 0);
    assert(ps4_capture_cfg_parse(0, &height, &kbps) != 0);

    /* A valid line among junk still applies. */
    height = 0;
    kbps = 0;
    assert(ps4_capture_cfg_parse("height=garbage\nbitrate_kbps=3500\n", &height, &kbps) == 0);
    assert(height == 0);
    assert(kbps == 3500);

    char buf[64];
    size_t n = ps4_capture_cfg_format(buf, sizeof(buf), 720, 4500);
    assert(n == strlen("height=720\nbitrate_kbps=4500\n"));
    assert(strcmp(buf, "height=720\nbitrate_kbps=4500\n") == 0);
    assert(ps4_capture_cfg_format(buf, 4, 720, 4500) == 3);
    assert(ps4_capture_cfg_format(0, sizeof(buf), 720, 4500) == 0);
}

static void test_capture_cfg_load_save(void)
{
    const char *path = "build/test_capture.cfg";
    assert(ps4_capture_cfg_save(path, 1080, 6000) == 0);

    struct stat st;
    assert(stat(path, &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    int height = 0;
    int kbps = 0;
    assert(ps4_capture_cfg_load(path, &height, &kbps) == 0);
    assert(height == 1080);
    assert(kbps == 6000);

    /* Saving over an existing file replaces it atomically. */
    assert(ps4_capture_cfg_save(path, 720, 4500) == 0);
    height = 0;
    kbps = 0;
    assert(ps4_capture_cfg_load(path, &height, &kbps) == 0);
    assert(height == 720);
    assert(kbps == 4500);

    /* Corrupted content loads nothing and leaves outputs untouched. */
    FILE *f = fopen(path, "w");
    assert(f != 0);
    fputs("height=nope\nbitrate_kbps=\n", f);
    assert(fclose(f) == 0);
    height = 55;
    kbps = 66;
    assert(ps4_capture_cfg_load(path, &height, &kbps) != 0);
    assert(height == 55);
    assert(kbps == 66);

    assert(ps4_capture_cfg_load("build/test_capture_missing.cfg", &height, &kbps) != 0);
    assert(ps4_capture_cfg_save(path, 0, 4500) != 0);
    assert(ps4_capture_cfg_save(path, 720, 0) != 0);
    assert(ps4_capture_cfg_save(0, 720, 4500) != 0);

    remove(path);
}

static void test_capture_profile_and_width(void)
{
    assert(PS4_CAPTURE_FPS_DEFAULT == 60);
    assert(PS4_CAPTURE_VIDEO_REQUEST_WORDS == 66);
    assert(PS4_CAPTURE_BITRATE_SETINFO_WORDS == 11);

    const int heights[] = {360, 540, 720, 1080};
    const int widths[] = {640, 960, 1280, 1920};
    const int prof60[] = {17, 18, 19, 20};
    for (size_t i = 0; i < sizeof(heights) / sizeof(heights[0]); i++) {
        assert(ps4_capture_width_for_height(heights[i]) == widths[i]);
        assert(ps4_capture_avcap_profile_id(heights[i], 30) == -1);
        assert(ps4_capture_avcap_profile_id(heights[i], 60) == prof60[i]);
    }
    assert(ps4_capture_width_for_height(0) == 0);
    assert(ps4_capture_width_for_height(359) == 0);
    assert(ps4_capture_width_for_height(1440) == 0);
    assert(ps4_capture_width_for_height(-720) == 0);

    assert(ps4_capture_fps_valid(30));
    assert(ps4_capture_fps_valid(60));
    assert(!ps4_capture_fps_valid(0));
    assert(!ps4_capture_fps_valid(29));
    assert(!ps4_capture_fps_valid(31));
    assert(!ps4_capture_fps_valid(59));
    assert(!ps4_capture_fps_valid(61));
    assert(!ps4_capture_fps_valid(-30));

    assert(ps4_capture_avcap_profile_id(1440, 30) == -1);
    assert(ps4_capture_avcap_profile_id(0, 60) == -1);
    assert(ps4_capture_avcap_profile_id(720, 0) == -1);
    assert(ps4_capture_avcap_profile_id(720, 29) == -1);
    assert(ps4_capture_avcap_profile_id(720, 61) == -1);
    assert(ps4_capture_avcap_profile_id(-720, 30) == -1);
}

static void expect_request_case(int height, int fps, int profile_id,
                                uint32_t frame_bytes, uint32_t bits_per_frame,
                                uint32_t encoder_field)
{
    uint32_t req[PS4_CAPTURE_VIDEO_REQUEST_WORDS];
    memset(req, 0xa5, sizeof(req));
    assert(ps4_capture_build_ps4_request(req, height, fps, 4500, 0, 0) == 0);

    uint32_t expect[PS4_CAPTURE_VIDEO_REQUEST_WORDS] = {0};
    expect[0x08 / 4] = expect[0x0c / 4] = (uint32_t)profile_id;
    expect[0x10 / 4] = 4090909u;
    expect[0x14 / 4] = 4500000u;
    expect[0x18 / 4] = 0x44u;
    expect[0x1c / 4] = (uint32_t)fps;
    expect[0x24 / 4] = 1u;
    expect[0x30 / 4] = 9u;
    expect[0x34 / 4] = frame_bytes;
    expect[0x38 / 4] = 35u;
    expect[0x3c / 4] = 51u;
    expect[0x40 / 4] = 2308u;
    expect[0x44 / 4] = 1501u;
    expect[0x48 / 4] = frame_bytes;
    expect[0x4c / 4] = encoder_field;
    expect[0x50 / 4] = bits_per_frame;
    expect[0x54 / 4] = (uint32_t)fps;
    for (size_t i = 0; i < PS4_CAPTURE_VIDEO_REQUEST_WORDS; i++) {
        assert(req[i] == expect[i]);
    }
}

static void test_capture_build_ps4_request(void)
{
    expect_request_case(360, 60, 17, 9375u, 75000u, 25u);
    expect_request_case(540, 60, 18, 9375u, 75000u, 25u);
    expect_request_case(720, 60, 19, 9375u, 75000u, 25u);
    expect_request_case(1080, 60, 20, 9375u, 75000u, 20u);

    uint32_t req[PS4_CAPTURE_VIDEO_REQUEST_WORDS];
    memset(req, 0xa5, sizeof(req));
    assert(ps4_capture_build_ps4_request(req, 720, 60, 4500, 1, 1) == 0);
    assert(req[0x04 / 4] == 1u);
    assert(req[0x5c / 4] == 0x01800000u);
    assert(req[0x60 / 4] == 0x01600180u);
    assert(req[0x64 / 4] == 0x00034000u);
    assert(memcmp((unsigned char *)req + 0x68, "/SceRemotePlayImagePaste", 24) == 0);
    for (size_t i = 0x68 + 24; i < 0x88; i++) {
        assert(((unsigned char *)req)[i] == 0);
    }
    for (size_t i = 0x88 / 4; i < PS4_CAPTURE_VIDEO_REQUEST_WORDS; i++) {
        assert(req[i] == 0);
    }

    assert(ps4_capture_build_ps4_request(0, 720, 60, 4500, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 1440, 60, 4500, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 0, 60, 4500, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 720, 29, 4500, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 720, 61, 4500, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 720, 60, 999, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 720, 60, 15001, 0, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 720, 60, 4500, 2, 0) != 0);
    assert(ps4_capture_build_ps4_request(req, 720, 60, 4500, 0, 2) != 0);
}

static void expect_setinfo_case(int kbps, int fps, uint32_t rate_class,
                                uint32_t frame_bytes, uint32_t bits_per_frame)
{
    uint32_t payload[PS4_CAPTURE_BITRATE_SETINFO_WORDS];
    memset(payload, 0xa5, sizeof(payload));
    assert(ps4_capture_build_bitrate_setinfo(payload, kbps, fps) == 0);
    uint32_t expect[PS4_CAPTURE_BITRATE_SETINFO_WORDS] = {0};
    expect[0] = rate_class;
    expect[1] = (uint32_t)kbps * 1000u;
    expect[2] = frame_bytes;
    expect[7] = frame_bytes;
    expect[9] = bits_per_frame;
    expect[10] = (uint32_t)fps;
    for (size_t i = 0; i < PS4_CAPTURE_BITRATE_SETINFO_WORDS; i++) {
        assert(payload[i] == expect[i]);
    }
}

static void test_capture_build_bitrate_setinfo(void)
{
    expect_setinfo_case(2500, 30, 2272727u, 10416u, 83333u);
    expect_setinfo_case(4500, 60, 4090909u, 9375u, 75000u);

    uint32_t payload[PS4_CAPTURE_BITRATE_SETINFO_WORDS];
    assert(ps4_capture_build_bitrate_setinfo(0, 2500, 30) != 0);
    assert(ps4_capture_build_bitrate_setinfo(payload, 999, 30) != 0);
    assert(ps4_capture_build_bitrate_setinfo(payload, 15001, 30) != 0);
    assert(ps4_capture_build_bitrate_setinfo(payload, 2500, 29) != 0);
    assert(ps4_capture_build_bitrate_setinfo(payload, 2500, 61) != 0);
    assert(ps4_capture_build_bitrate_setinfo(payload, 2500, 0) != 0);
}

static void test_capture_cfg_ex(void)
{
    int height = 0;
    int fps = 0;
    int kbps = 0;
    assert(ps4_capture_cfg_parse_ex("height=540\nfps=30\nbitrate_kbps=2500\n", &height, &fps, &kbps) == 0);
    assert(height == 540);
    assert(fps == 30);
    assert(kbps == 2500);

    height = 0;
    fps = 60;
    kbps = 0;
    assert(ps4_capture_cfg_parse_ex("height=720\nbitrate_kbps=4500\n", &height, &fps, &kbps) == 0);
    assert(height == 720);
    assert(fps == 60);
    assert(kbps == 4500);

    height = 0;
    fps = 0;
    kbps = 0;
    assert(ps4_capture_cfg_parse_ex("bitrate_kbps=3500\nfps=60\nheight=360\n", &height, &fps, &kbps) == 0);
    assert(height == 360);
    assert(fps == 60);
    assert(kbps == 3500);

    char buf[96];
    size_t n = ps4_capture_cfg_format_ex(buf, sizeof(buf), 540, 30, 2500);
    assert(n == strlen("height=540\nfps=30\nbitrate_kbps=2500\n"));
    assert(strcmp(buf, "height=540\nfps=30\nbitrate_kbps=2500\n") == 0);
    assert(ps4_capture_cfg_format_ex(buf, 4, 540, 30, 2500) == 3);
    assert(ps4_capture_cfg_format_ex(0, sizeof(buf), 540, 30, 2500) == 0);

    const char *path = "build/test_capture_ex.cfg";
    assert(ps4_capture_cfg_save_ex(path, 540, 30, 2500) == 0);
    height = 0;
    fps = 0;
    kbps = 0;
    assert(ps4_capture_cfg_load_ex(path, &height, &fps, &kbps) == 0);
    assert(height == 540);
    assert(fps == 30);
    assert(kbps == 2500);

    FILE *f = fopen(path, "w");
    assert(f != 0);
    fputs("height=720\nbitrate_kbps=4500\n", f);
    assert(fclose(f) == 0);
    height = 0;
    fps = 60;
    kbps = 0;
    assert(ps4_capture_cfg_load_ex(path, &height, &fps, &kbps) == 0);
    assert(height == 720);
    assert(fps == 60);
    assert(kbps == 4500);

    assert(ps4_capture_cfg_save_ex(path, 540, 29, 2500) != 0);
    assert(ps4_capture_cfg_save_ex(path, 0, 30, 2500) != 0);
    assert(ps4_capture_cfg_save_ex(path, 540, 30, 0) != 0);
    assert(ps4_capture_cfg_save_ex(0, 540, 30, 2500) != 0);
    assert(ps4_capture_cfg_load_ex(path, 0, &fps, &kbps) != 0);
    assert(ps4_capture_cfg_load_ex(path, &height, 0, &kbps) != 0);
    assert(ps4_capture_cfg_load_ex(path, &height, &fps, 0) != 0);
    remove(path);
}

static void test_json_validate_object(void)
{
    const char *valid[] = {
        "{}",
        " { \"dest\" : \"Twitch\" } ",
        "{\"dest\":\"Twitch\",\"twitch\":{\"token\":\"abc\",\"id\":\"123\",\"login\":\"u\"},\"n\":-42.5e+2,\"ok\":true,\"no\":false,\"nil\":null,\"arr\":[1,\"a\\n\\u0041\",{}]}",
        "{\"a\":\"quote:\\\" slash:\\\\ solidus:\\/ controls:\\b\\f\\n\\r\\t\"}",
        "{\"zero\":0,\"neg\":-0,\"frac\":0.001,\"exp\":1E-3}",
    };
    for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
        assert(ps4_json_validate_object(valid[i], strlen(valid[i])));
    }

    const char *invalid[] = {
        "",
        "   ",
        "{",
        "{not-json",
        "[]",
        "\"str\"",
        "123",
        "{\"a\":1,}",
        "{\"a\":1} trailing",
        "{\"a\":}",
        "{\"a\" 1}",
        "{\"a\":\"unterminated}",
        "{\"a\":\"bad\\xescape\"}",
        "{\"a\":\"bad\\u123\"}",
        "{\"a\":\"bad\\u123g\"}",
        "{\"a\":\"raw\nnewline\"}",
        "{\"a\":01}",
        "{\"a\":1.}",
        "{\"a\":1e}",
        "{\"a\":tru}",
        "{\"a\":nul}",
        "[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]",
        "{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":1}}}}}}}}}}}}}}}}}",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        assert(!ps4_json_validate_object(invalid[i], strlen(invalid[i])));
    }
    assert(!ps4_json_validate_object(0, 2));
    assert(!ps4_json_validate_object("{}", 0));
}

static void tap_fill(int16_t *buf, size_t frames, int16_t value)
{
    for (size_t i = 0; i < frames * 2u; i++) buf[i] = value;
}

static void test_tap_ports(void)
{
    static tap_mixer_t m;
    assert(tap_type_supported(0) && tap_type_supported(1) && tap_type_supported(126));
    assert(!tap_type_supported(2) && !tap_type_supported(3) && !tap_type_supported(4));
    assert(!tap_type_supported(127));
    assert(!tap_register(&m, 1, 0, 1));
    assert(!tap_register(&m, 1, 256, 8));
    assert(!tap_register(&m, 1, TAP_MAX_GRAIN + 1u, 1));
    for (int i = 1; i <= TAP_SOURCES; i++)
        assert(tap_register(&m, i, 2048, 7));
    assert(!tap_register(&m, 99, 256, 1));
    int slot = tap_find(&m, 1);
    assert(slot >= 0);
    tap_unregister(&m, slot, 2); /* stale handle: keeps the current owner */
    assert(tap_find(&m, 1) == slot);
    tap_unregister(&m, slot, 1);
    assert(tap_find(&m, 1) < 0);
    assert(tap_register(&m, 1, 256, 1));
    assert(tap_find(&m, 1) == slot);
}

static void test_tap_mic_upsample(void)
{
    const int16_t first[2] = {3000, 6000}, second[1] = {-6000};
    int16_t out[6], prev = 0;
    tap_upsample3(first, 2, out, &prev);
    assert(out[0] == 1000 && out[1] == 2000 && out[2] == 3000);
    assert(out[3] == 4000 && out[5] == 6000 && prev == 6000);
    tap_upsample3(second, 1, out, &prev); /* continues from the last buffer */
    assert(out[0] == 2000 && out[1] == -2000 && out[2] == -6000);
}

/* Half a second of a 200 Hz square wave, then half a second of quiet noise, for 20 s. */
static float agc_speech_level(int amplitude, int setting, int *peak, tap_agc_t *s)
{
    float sum = 0;
    int blocks = 0;
    *peak = 0;
    memset(s, 0, sizeof(*s));
    for (int b = 0; b < 1250; b++) {
        int16_t pcm[256];
        int speaking = (b / 31) % 2 == 0;
        for (int i = 0; i < 256; i++) {
            int sign = ((b * 256 + i) / 40) % 2 ? 1 : -1;
            pcm[i] = (int16_t)(sign * (speaking ? amplitude : 5));
        }
        tap_mic_gain(s, pcm, 256, setting);
        if (b < 625 || !speaking) continue;
        for (int i = 0; i < 256; i++) {
            int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
            if (a > *peak) *peak = a;
            sum += (float)a * (float)a / 256.0f;
        }
        blocks++;
    }
    return sum / (float)blocks;
}

static void test_tap_agc(void)
{
    tap_agc_t s;
    int peak;
    const int amplitudes[] = {300, 1000, 3000, 10000};
    for (int i = 0; i < 4; i++) { /* quiet and loud headsets end up within 1.5 dB of the target */
        float level = agc_speech_level(amplitudes[i], TAP_MIC_AUTO, &peak, &s);
        assert(level > TAP_AGC_TARGET * 0.7f && level < TAP_AGC_TARGET * 1.4f);
    }
    /* A fixed gain only follows the setting: +6 dB doubles both a quiet and a loud voice. */
    (void)agc_speech_level(300, 200, &peak, &s);
    assert(peak == 600);
    (void)agc_speech_level(3000, 200, &peak, &s);
    assert(peak == 6000);
    (void)agc_speech_level(32767, 1600, &peak, &s);
    assert(peak < 29204); /* never clips */
    (void)agc_speech_level(5, TAP_MIC_AUTO, &peak, &s); /* only room noise: the gain stays put */
    assert(s.gain == 4.0f && s.speech == 0);
}

static void test_tap_mix_sums_ports(void)
{
    static tap_mixer_t m;
    static int16_t a[256 * 2], b[512 * 2], out[TAP_MIX_FRAMES * 2u];
    assert(tap_register(&m, 1, 256, 1));
    assert(tap_register(&m, 2, 512, 1));
    assert(tap_mix(&m, out) == 0);

    /* A port that has not delivered yet does not hold the mix back. */
    tap_fill(a, 256, 1000);
    tap_push(&m.src[0], a);
    assert(tap_mix(&m, out) == 256 && out[0] == 1000);
    assert(m.peak[0] == 1000 && m.peak[1] == 1000 && m.peak[2] == 0);
    memset(m.peak, 0, sizeof(m.peak));
    m.mic = 1; /* the same port as a microphone is metered apart from the game */

    tap_fill(b, 512, 30000);
    tap_push(&m.src[1], b);
    assert(tap_mix(&m, out) == 0); /* port 1 owes its next buffer */
    tap_fill(a, 256, 500);
    tap_push(&m.src[0], a);
    assert(tap_mix(&m, out) == 256 && out[0] == 30500 && out[511] == 30500);
    tap_fill(a, 256, 5000);
    tap_push(&m.src[0], a);
    assert(tap_mix(&m, out) == 256 && out[0] == 32767);
    assert(tap_mix(&m, out) == 0);
    assert(m.peak[0] == 30000 && m.peak[2] == 5000);
}

/* Two ports at different grains must produce one stream at the real-time rate,
 * not the sum of both lengths. */
static void test_tap_mix_keeps_rate(void)
{
    static tap_mixer_t m;
    static int16_t a[256 * 2], b[2048 * 2], out[TAP_MIX_FRAMES * 2u];
    uint32_t total = 0, n;
    assert(tap_register(&m, 1, 256, 1));
    assert(tap_register(&m, 2, 2048, 1));
    for (int tick = 0; tick < 64; tick++) {
        tap_push(&m.src[0], a);
        if (tick % 8 == 0) tap_push(&m.src[1], b);
        while ((n = tap_mix(&m, out)) != 0) total += n;
    }
    assert(total == 64u * 256u);
}

static void test_tap_mix_stalled_port(void)
{
    static tap_mixer_t m;
    static int16_t a[1024 * 2], out[TAP_MIX_FRAMES * 2u];
    assert(tap_register(&m, 1, 1024, 1));
    assert(tap_register(&m, 2, 1024, 1));
    tap_push(&m.src[0], a);
    tap_push(&m.src[1], a);
    assert(tap_mix(&m, out) == 1024);
    for (int i = 0; i < 3; i++) {
        tap_push(&m.src[0], a);
        assert(tap_mix(&m, out) == 0);
    }
    tap_push(&m.src[0], a);
    for (int i = 0; i < 4; i++) assert(tap_mix(&m, out) == 1024);
    tap_push(&m.src[0], a);
    assert(tap_mix(&m, out) == 1024); /* no further wait on the stalled port */

    /* A closed port never holds the mix back. */
    tap_push(&m.src[1], a);
    assert(tap_mix(&m, out) == 0); /* resumed: the two are mixed together again */
    tap_push(&m.src[0], a);
    assert(tap_mix(&m, out) == 1024);
    tap_unregister(&m, 1, 2);
    tap_push(&m.src[0], a);
    assert(tap_mix(&m, out) == 1024);
}

static void test_tap_push(void)
{
    static tap_mixer_t m;
    static int16_t out[TAP_MIX_FRAMES * 2u];
    static float f[256 * 8];
    assert(tap_register(&m, 1, 256, 5));
    f[0] = 0.5f;
    f[2] = 0.25f;
    for (int i = 0; i < 100; i++) tap_push(&m.src[0], f); /* overflow drops */
    uint32_t total = 0, n;
    while ((n = tap_mix(&m, out)) != 0) {
        if (!total) assert(out[0] == (int16_t)((0.5f + 0.707f * 0.25f) * 32767.0f));
        total += n;
    }
    assert(total == TAP_FIFO_FRAMES);

    static int16_t mono[256] = {7};
    tap_unregister(&m, 0, 1);
    assert(tap_register(&m, 2, 256, 0)); /* reuses the drained slot */
    tap_push(&m.src[0], mono);
    assert(tap_mix(&m, out) == 256 && out[0] == 7 && out[1] == 7);
}

static void test_tap_report(void)
{
    static tap_mixer_t m;
    static int16_t a[2048 * 2], out[TAP_MIX_FRAMES * 2u];
    assert(tap_register(&m, 1, 2048, 1));
    for (uint32_t fed = 0; fed < TAP_SILENT_FRAMES; fed += 2048) {
        assert(tap_report(&m.src[0]) == TAP_REPORT_NONE);
        tap_push(&m.src[0], a);
        while (tap_mix(&m, out)) {}
    }
    assert(tap_report(&m.src[0]) == TAP_REPORT_SILENT);
    assert(tap_report(&m.src[0]) == TAP_REPORT_NONE);
    a[5] = 1;
    tap_push(&m.src[0], a);
    assert(tap_report(&m.src[0]) == TAP_REPORT_SIGNAL);
    assert(tap_report(&m.src[0]) == TAP_REPORT_NONE);
}

static void test_hook_jump(void)
{
    /* jmp +3 -> jmp +0 -> push rbp */
    static const uint8_t thunk[] = {0xE9, 3, 0, 0, 0, 0xCC, 0xCC, 0xCC, 0xE9, 0, 0, 0, 0, 0x55};
    static const uint8_t plain[] = {0x55, 0xE9, 0, 0, 0, 0};
    assert(hook_follow_jumps(thunk) == thunk + 13);
    assert(hook_follow_jumps(plain) == plain);
    static const uint8_t self[] = {0xE9, 0xFB, 0xFF, 0xFF, 0xFF};
    assert(hook_follow_jumps(self) == self);

    const uint64_t at = 0x900000000u;
    assert(hook_rel32_reaches(at, at + 5u + INT32_MAX));
    assert(!hook_rel32_reaches(at, at + 6u + INT32_MAX));
    assert(hook_rel32_reaches(at, at + 5u - 0x80000000u));
    assert(!hook_rel32_reaches(at, at + 4u - 0x80000000u));
    assert(!hook_rel32_reaches(at, 0x200000000u));
}

int main(void)
{
    test_tap_ports();
    test_tap_mic_upsample();
    test_tap_agc();
    test_tap_mix_sums_ports();
    test_tap_mix_keeps_rate();
    test_tap_mix_stalled_port();
    test_tap_push();
    test_tap_report();
    test_hook_jump();
    assert(ps4_stream_target_supported("rtmp://<ingest-host>/live/<STREAM_KEY>"));
    assert(ps4_stream_target_supported("rtmps://live-api-s.facebook.com:443/rtmp/<STREAM_KEY>"));
    assert(ps4_stream_target_supported("http://<PS4_IP>:8080/stream"));
    assert(ps4_stream_target_supported("https://<ingest-host>/live"));
    assert(!ps4_stream_target_supported("file:///tmp/stream"));
    assert(!ps4_stream_target_supported(""));
    assert(!ps4_stream_target_supported(0));
    test_json_validate_object();
    test_capture_bitrate_presets();
    test_capture_parse_query_int();
    test_capture_cfg_parse_and_format();
    test_capture_cfg_load_save();
    test_capture_profile_and_width();
    test_capture_build_ps4_request();
    test_capture_build_bitrate_setinfo();
    test_capture_cfg_ex();
    assert(run_rtmp_tests() == 0);
    return 0;
}
