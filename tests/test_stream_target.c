#include "../src/stream_target.h"

#include <assert.h>
#include <string.h>

int run_rtmp_tests(void);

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
    assert(run_rtmp_tests() == 0);
    return 0;
}
