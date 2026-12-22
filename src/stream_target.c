#include "stream_target.h"

#include <string.h>

int ps4_stream_target_supported(const char *url)
{
    if (url == 0) {
        return 0;
    }

    return strncmp(url, "rtmp://", 7) == 0 ||
           strncmp(url, "rtmps://", 8) == 0 ||
           strncmp(url, "http://", 7) == 0 ||
           strncmp(url, "https://", 8) == 0;
}

typedef struct {
    const char *s;
    size_t len;
    size_t pos;
    int depth;
} json_cursor_t;

static void json_skip_ws(json_cursor_t *c)
{
    while (c->pos < c->len) {
        char ch = c->s[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            c->pos++;
        } else {
            break;
        }
    }
}

static int json_is_hex(char ch)
{
    return (ch >= '0' && ch <= '9') ||
           (ch >= 'a' && ch <= 'f') ||
           (ch >= 'A' && ch <= 'F');
}

static int json_parse_string(json_cursor_t *c)
{
    if (c->pos >= c->len || c->s[c->pos] != '"') {
        return 0;
    }
    c->pos++;
    while (c->pos < c->len) {
        unsigned char ch = (unsigned char)c->s[c->pos++];
        if (ch == '"') {
            return 1;
        }
        if (ch < 0x20u) {
            return 0;
        }
        if (ch == '\\') {
            if (c->pos >= c->len) {
                return 0;
            }
            char esc = c->s[c->pos++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
            case 'b':
            case 'f':
            case 'n':
            case 'r':
            case 't':
                break;
            case 'u':
                if (c->pos + 4 > c->len) {
                    return 0;
                }
                for (int i = 0; i < 4; i++) {
                    if (!json_is_hex(c->s[c->pos++])) {
                        return 0;
                    }
                }
                break;
            default:
                return 0;
            }
        }
    }
    return 0;
}

static int json_parse_number(json_cursor_t *c)
{
    if (c->pos < c->len && c->s[c->pos] == '-') {
        c->pos++;
    }
    if (c->pos >= c->len) {
        return 0;
    }
    if (c->s[c->pos] == '0') {
        c->pos++;
    } else if (c->s[c->pos] >= '1' && c->s[c->pos] <= '9') {
        while (c->pos < c->len && c->s[c->pos] >= '0' && c->s[c->pos] <= '9') {
            c->pos++;
        }
    } else {
        return 0;
    }
    if (c->pos < c->len && c->s[c->pos] == '.') {
        c->pos++;
        if (c->pos >= c->len || c->s[c->pos] < '0' || c->s[c->pos] > '9') {
            return 0;
        }
        while (c->pos < c->len && c->s[c->pos] >= '0' && c->s[c->pos] <= '9') {
            c->pos++;
        }
    }
    if (c->pos < c->len && (c->s[c->pos] == 'e' || c->s[c->pos] == 'E')) {
        c->pos++;
        if (c->pos < c->len && (c->s[c->pos] == '+' || c->s[c->pos] == '-')) {
            c->pos++;
        }
        if (c->pos >= c->len || c->s[c->pos] < '0' || c->s[c->pos] > '9') {
            return 0;
        }
        while (c->pos < c->len && c->s[c->pos] >= '0' && c->s[c->pos] <= '9') {
            c->pos++;
        }
    }
    return 1;
}

static int json_parse_value(json_cursor_t *c);

static int json_parse_object(json_cursor_t *c)
{
    if (c->pos >= c->len || c->s[c->pos] != '{' || c->depth >= 16) {
        return 0;
    }
    c->pos++;
    c->depth++;
    json_skip_ws(c);
    if (c->pos < c->len && c->s[c->pos] == '}') {
        c->pos++;
        c->depth--;
        return 1;
    }
    for (;;) {
        json_skip_ws(c);
        if (!json_parse_string(c)) {
            return 0;
        }
        json_skip_ws(c);
        if (c->pos >= c->len || c->s[c->pos] != ':') {
            return 0;
        }
        c->pos++;
        if (!json_parse_value(c)) {
            return 0;
        }
        json_skip_ws(c);
        if (c->pos >= c->len) {
            return 0;
        }
        if (c->s[c->pos] == '}') {
            c->pos++;
            c->depth--;
            return 1;
        }
        if (c->s[c->pos] != ',') {
            return 0;
        }
        c->pos++;
    }
}

static int json_parse_array(json_cursor_t *c)
{
    if (c->pos >= c->len || c->s[c->pos] != '[' || c->depth >= 16) {
        return 0;
    }
    c->pos++;
    c->depth++;
    json_skip_ws(c);
    if (c->pos < c->len && c->s[c->pos] == ']') {
        c->pos++;
        c->depth--;
        return 1;
    }
    for (;;) {
        if (!json_parse_value(c)) {
            return 0;
        }
        json_skip_ws(c);
        if (c->pos >= c->len) {
            return 0;
        }
        if (c->s[c->pos] == ']') {
            c->pos++;
            c->depth--;
            return 1;
        }
        if (c->s[c->pos] != ',') {
            return 0;
        }
        c->pos++;
    }
}

static int json_parse_value(json_cursor_t *c)
{
    json_skip_ws(c);
    if (c->pos >= c->len) {
        return 0;
    }
    char ch = c->s[c->pos];
    if (ch == '{') {
        return json_parse_object(c);
    }
    if (ch == '[') {
        return json_parse_array(c);
    }
    if (ch == '"') {
        return json_parse_string(c);
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        return json_parse_number(c);
    }
    if (c->pos + 4 <= c->len && memcmp(c->s + c->pos, "true", 4) == 0) {
        c->pos += 4;
        return 1;
    }
    if (c->pos + 5 <= c->len && memcmp(c->s + c->pos, "false", 5) == 0) {
        c->pos += 5;
        return 1;
    }
    if (c->pos + 4 <= c->len && memcmp(c->s + c->pos, "null", 4) == 0) {
        c->pos += 4;
        return 1;
    }
    return 0;
}

int ps4_json_validate_object(const char *src, size_t len)
{
    if (!src || len == 0) {
        return 0;
    }
    json_cursor_t c = {src, len, 0, 0};
    json_skip_ws(&c);
    if (!json_parse_object(&c)) {
        return 0;
    }
    json_skip_ws(&c);
    return c.pos == c.len;
}
