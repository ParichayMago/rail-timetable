#ifndef RAIL_JSON_H
#define RAIL_JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    JSON_NULL,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} JsonType;

typedef struct JsonValue JsonValue;

struct JsonValue {
    JsonType type;
    bool boolean;
    double number;
    char *string;
    /* Array items, or object members paired with keys. */
    JsonValue **items;
    char **keys;
    size_t count;
};

/* Returns NULL and fills err on malformed input. */
JsonValue *json_parse(const char *text, char *err, size_t errlen);
void json_free(JsonValue *value);

/* Member of an object by key, or NULL when absent or value is not an object. */
const JsonValue *json_get(const JsonValue *value, const char *key);

#endif
