#include "json.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64

typedef struct {
    const char *text;
    const char *p;
    char *err;
    size_t errlen;
    bool failed;
} Parser;

static void fail(Parser *ps, const char *fmt, ...)
{
    if (ps->failed)
        return;
    ps->failed = true;

    int line = 1;
    for (const char *c = ps->text; c < ps->p; c++)
        if (*c == '\n')
            line++;

    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    snprintf(ps->err, ps->errlen, "line %d: %s", line, msg);
}

static void skip_ws(Parser *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')
        ps->p++;
}

static JsonValue *new_value(JsonType type)
{
    JsonValue *v = calloc(1, sizeof *v);
    if (!v)
        abort();
    v->type = type;
    return v;
}

static void append(JsonValue *parent, char *key, JsonValue *item)
{
    size_t n = parent->count + 1;
    parent->items = realloc(parent->items, n * sizeof *parent->items);
    if (!parent->items)
        abort();
    parent->items[parent->count] = item;
    if (parent->type == JSON_OBJECT) {
        parent->keys = realloc(parent->keys, n * sizeof *parent->keys);
        if (!parent->keys)
            abort();
        parent->keys[parent->count] = key;
    }
    parent->count = n;
}

static int hex4(const char *p)
{
    int value = 0;
    for (int i = 0; i < 4; i++) {
        int c = (unsigned char)p[i];
        if (!isxdigit(c))
            return -1;
        value = value * 16 + (isdigit(c) ? c - '0' : tolower(c) - 'a' + 10);
    }
    return value;
}

static size_t put_utf8(char *out, unsigned cp)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static char *parse_string(Parser *ps)
{
    if (*ps->p != '"') {
        fail(ps, "expected a string");
        return NULL;
    }
    ps->p++;

    /* Escapes never expand, so the remaining input bounds the output. */
    char *out = malloc(strlen(ps->p) + 1);
    if (!out)
        abort();
    size_t n = 0;

    for (;;) {
        unsigned char c = (unsigned char)*ps->p;
        if (c == '"') {
            ps->p++;
            out[n] = '\0';
            return out;
        }
        if (c == '\0' || c < 0x20) {
            fail(ps, "unterminated string");
            break;
        }
        if (c != '\\') {
            out[n++] = (char)c;
            ps->p++;
            continue;
        }

        char e = ps->p[1];
        ps->p += 2;
        switch (e) {
        case '"': out[n++] = '"'; break;
        case '\\': out[n++] = '\\'; break;
        case '/': out[n++] = '/'; break;
        case 'b': out[n++] = '\b'; break;
        case 'f': out[n++] = '\f'; break;
        case 'n': out[n++] = '\n'; break;
        case 'r': out[n++] = '\r'; break;
        case 't': out[n++] = '\t'; break;
        case 'u': {
            int cp = hex4(ps->p);
            if (cp < 0) {
                fail(ps, "bad \\u escape");
                goto error;
            }
            ps->p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && ps->p[0] == '\\' && ps->p[1] == 'u') {
                int low = hex4(ps->p + 2);
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    ps->p += 6;
                }
            }
            if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF))
                cp = 0xFFFD;
            n += put_utf8(out + n, (unsigned)cp);
            break;
        }
        default:
            ps->p -= 1;
            fail(ps, "bad escape in string");
            goto error;
        }
    }

error:
    free(out);
    return NULL;
}

static JsonValue *parse_value(Parser *ps, int depth);

static JsonValue *parse_container(Parser *ps, int depth, JsonType type)
{
    char close = type == JSON_OBJECT ? '}' : ']';
    JsonValue *v = new_value(type);
    ps->p++;
    skip_ws(ps);
    if (*ps->p == close) {
        ps->p++;
        return v;
    }

    for (;;) {
        char *key = NULL;
        if (type == JSON_OBJECT) {
            skip_ws(ps);
            key = parse_string(ps);
            if (!key)
                break;
            skip_ws(ps);
            if (*ps->p != ':') {
                fail(ps, "expected ':' after \"%s\"", key);
                free(key);
                break;
            }
            ps->p++;
        }

        JsonValue *item = parse_value(ps, depth + 1);
        if (!item) {
            free(key);
            break;
        }
        append(v, key, item);

        skip_ws(ps);
        if (*ps->p == ',') {
            ps->p++;
            continue;
        }
        if (*ps->p == close) {
            ps->p++;
            return v;
        }
        fail(ps, "expected ',' or '%c'", close);
        break;
    }

    json_free(v);
    return NULL;
}

static JsonValue *parse_value(Parser *ps, int depth)
{
    if (depth > MAX_DEPTH) {
        fail(ps, "nested too deeply");
        return NULL;
    }

    skip_ws(ps);
    char c = *ps->p;

    if (c == '{')
        return parse_container(ps, depth, JSON_OBJECT);
    if (c == '[')
        return parse_container(ps, depth, JSON_ARRAY);

    if (c == '"') {
        char *s = parse_string(ps);
        if (!s)
            return NULL;
        JsonValue *v = new_value(JSON_STRING);
        v->string = s;
        return v;
    }

    if (c == '-' || isdigit((unsigned char)c)) {
        char *end;
        double number = strtod(ps->p, &end);
        if (end == ps->p) {
            fail(ps, "bad number");
            return NULL;
        }
        ps->p = end;
        JsonValue *v = new_value(JSON_NUMBER);
        v->number = number;
        return v;
    }

    if (strncmp(ps->p, "true", 4) == 0 || strncmp(ps->p, "false", 5) == 0) {
        JsonValue *v = new_value(JSON_BOOL);
        v->boolean = c == 't';
        ps->p += v->boolean ? 4 : 5;
        return v;
    }

    if (strncmp(ps->p, "null", 4) == 0) {
        ps->p += 4;
        return new_value(JSON_NULL);
    }

    fail(ps, c ? "unexpected character '%c'" : "unexpected end of input", c);
    return NULL;
}

JsonValue *json_parse(const char *text, char *err, size_t errlen)
{
    Parser ps = { .text = text, .p = text, .err = err, .errlen = errlen };

    JsonValue *v = parse_value(&ps, 0);
    if (!v)
        return NULL;

    skip_ws(&ps);
    if (*ps.p != '\0') {
        fail(&ps, "unexpected text after the document");
        json_free(v);
        return NULL;
    }
    return v;
}

void json_free(JsonValue *value)
{
    if (!value)
        return;
    for (size_t i = 0; i < value->count; i++) {
        json_free(value->items[i]);
        if (value->keys)
            free(value->keys[i]);
    }
    free(value->items);
    free(value->keys);
    free(value->string);
    free(value);
}

const JsonValue *json_get(const JsonValue *value, const char *key)
{
    if (!value || value->type != JSON_OBJECT)
        return NULL;
    for (size_t i = 0; i < value->count; i++)
        if (strcmp(value->keys[i], key) == 0)
            return value->items[i];
    return NULL;
}
