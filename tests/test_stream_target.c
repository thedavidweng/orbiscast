#include "../src/capture_quality.h"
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

int main(void)
{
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
    assert(run_rtmp_tests() == 0);
    return 0;
}
