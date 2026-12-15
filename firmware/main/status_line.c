/*
 * Flat field extraction for the notifier's one-line JSON commands.
 *
 * This is intentionally not a JSON library: every command is a single flat
 * object with scalar members (and, for `frame`, arrays of integers), so
 * searching for `"key":` and decoding the following token is sufficient and
 * keeps the firmware dependency-free. A malformed or unrelated line simply
 * yields no fields and is ignored.
 */
#include "status_line.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *find_value(const char *line, const char *key)
{
    char pattern[40];
    /* `"key"` plus the colon and any spaces. */
    int written = snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    if (written <= 0 || (size_t)written >= sizeof(pattern)) {
        return NULL;
    }
    const char *at = strstr(line, pattern);
    if (at == NULL) {
        return NULL;
    }
    at += written;
    while (*at == ' ' || *at == '\t') {
        at++;
    }
    return at;
}

static bool read_string(const char *line, const char *key, char *out, size_t out_size)
{
    const char *at = find_value(line, key);
    if (at == NULL || *at != '"' || out_size == 0) {
        return false;
    }
    at++;
    size_t i = 0;
    while (*at != '\0' && *at != '"' && i + 1 < out_size) {
        out[i++] = *at++;
    }
    out[i] = '\0';
    return i > 0;
}

static bool read_int(const char *line, const char *key, int32_t *out)
{
    const char *at = find_value(line, key);
    if (at == NULL) {
        return false;
    }
    char *end = NULL;
    long value = strtol(at, &end, 10);
    if (end == at) {
        return false;
    }
    *out = (int32_t)value;
    return true;
}

/**
 * Read `"key":[1,2,3]` into `out`.
 *
 * Values beyond `capacity` are skipped rather than truncating the array, so a
 * malformed sender cannot silently shift slots. Returns false when the key or
 * the opening bracket is missing.
 */
static bool read_int_array(const char *line, const char *key, int32_t *out,
                           size_t capacity, size_t *count)
{
    *count = 0;
    const char *at = find_value(line, key);
    if (at == NULL || *at != '[') {
        return false;
    }
    at++;
    size_t used = 0;
    while (*at != '\0') {
        while (*at == ' ' || *at == '\t') {
            at++;
        }
        if (*at == ']') {
            break;
        }
        char *end = NULL;
        long value = strtol(at, &end, 10);
        if (end == at) {
            return false;
        }
        if (used < capacity) {
            out[used++] = (int32_t)value;
        }
        at = end;
        while (*at == ' ' || *at == '\t') {
            at++;
        }
        if (*at == ',') {
            at++;
            continue;
        }
        if (*at != ']') {
            return false;
        }
        break;
    }
    *count = used;
    return used > 0;
}

bool notifier_line_parse(const char *line, notifier_line_t *out)
{
    if (line == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->count = 0;
    out->hold_ms = -1;
    out->color = -1;
    out->slot = -1;
    out->level = -1;
    out->r = out->g = out->b = 0;

    if (!read_string(line, "cmd", out->cmd, sizeof(out->cmd))) {
        return false;
    }
    /* Every field is optional; read them all and let the dispatcher decide. */
    read_string(line, "state", out->state, sizeof(out->state));
    read_string(line, "name", out->name, sizeof(out->name));
    read_string(line, "id", out->id, sizeof(out->id));
    if (!read_int(line, "count", &out->count)) {
        out->count = 0;
    }
    if (!read_int(line, "hold_ms", &out->hold_ms)) {
        out->hold_ms = -1;
    }
    if (!read_int(line, "color", &out->color)) {
        out->color = -1;
    }
    if (!read_int(line, "slot", &out->slot)) {
        out->slot = -1;
    }
    if (!read_int(line, "level", &out->level)) {
        out->level = -1;
    }
    if (!read_int(line, "r", &out->r)) {
        out->r = 0;
    }
    if (!read_int(line, "g", &out->g)) {
        out->g = 0;
    }
    if (!read_int(line, "b", &out->b)) {
        out->b = 0;
    }

    read_int_array(line, "m", out->modes, NOTIFIER_MAX_SLOTS, &out->mode_count);
    read_int_array(line, "c", out->colors, NOTIFIER_MAX_SLOTS, &out->color_count);
    read_int_array(line, "h", out->holds, NOTIFIER_MAX_SLOTS, &out->hold_count);
    read_int_array(line, "n", out->counts, NOTIFIER_MAX_SLOTS, &out->count_count);
    read_int_array(line, "a", out->actives, NOTIFIER_MAX_SLOTS, &out->active_count);
    return true;
}
