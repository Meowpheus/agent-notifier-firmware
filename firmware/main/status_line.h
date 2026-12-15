/*
 * Minimal protocol for the one-line JSON commands the notifier accepts.
 *
 * The wire format is deliberately not a general JSON parser: commands are a
 * flat object of scalar members (plus integer arrays for the four-slot frame)
 * on a single line, which is all the host daemon sends. Anything that does not
 * parse is ignored so a boot log or a truncated line can never wedge the
 * firmware.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "notifier_config.h"

/** One accepted command. */
typedef struct {
    /** "state", "agent", "frame", "clear", "brightness", "color", "pattern", "ping" or "status". */
    char cmd[16];
    /** "state"/"agent": off/idle/busy/done/ask/auth/error. */
    char state[16];
    /** "pattern": corners/blocks/scan/slots/off. */
    char name[16];
    /** "state": number of outstanding attention items (approvals + questions). */
    int32_t count;
    /** "state"/"agent"/"frame": milliseconds the visual should hold, or -1. */
    int32_t hold_ms;
    /** "agent": MSB-first 0xRRGGBB agent theme colour, or -1 when unchanged. */
    int32_t color;
    /** "agent"/"clear": slot index 0..NOTIFIER_MAX_SLOTS-1, or -1 when absent. */
    int32_t slot;
    /** "brightness": 0..255. */
    int32_t level;
    /** "color": direct RGB values for diagnostics. */
    int32_t r;
    int32_t g;
    int32_t b;
    /** "ping"/"status": optional client id echoed back for latency measurement. */
    char id[24];

    /** "frame": per-slot mode numbers (0..6), colours (0xRRGGBB) and holds. */
    int32_t modes[NOTIFIER_MAX_SLOTS];
    size_t mode_count;
    int32_t colors[NOTIFIER_MAX_SLOTS];
    size_t color_count;
    int32_t holds[NOTIFIER_MAX_SLOTS];
    size_t hold_count;
    int32_t counts[NOTIFIER_MAX_SLOTS];
    size_t count_count;
    /** "frame": which slots are in use (1) or empty (0); optional. */
    int32_t actives[NOTIFIER_MAX_SLOTS];
    size_t active_count;
} notifier_line_t;

/**
 * Parse one NUL-terminated line.
 * @return true when the line is a command this firmware understands.
 */
bool notifier_line_parse(const char *line, notifier_line_t *out);
