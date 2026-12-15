/*
 * Agent status notifier firmware for the ESP32-S3-Matrix and ESP32-C3 SuperMini.
 *
 * The S3-Matrix carries an 8x8 WS2812B matrix (64 pixels on GPIO14).  Up to
 * four agents share it: each agent owns one 3x3 tile, arranged as
 *
 *   1 agent   4x4 tile in the middle
 *   2 agents  top-left + bottom-right
 *   3 agents  one above, two below
 *   4 agents  2x2 grid
 *
 * with a 2-pixel black gutter between tiles (3 + 2 + 3).
 *
 * The C3 SuperMini carries one onboard WS2812B (GPIO8) and therefore one
 * 1x1 slot.  The host picks which active agent that single slot summarises;
 * the firmware state machine, effects and BLE protocol are otherwise shared.
 *
 * Each slot has its own theme colour and one of these states:
 *
 *   off     tile dark                       slot unused
 *   idle    dim theme breathing              agent connected, nothing pending
 *   busy    theme travelling pulse           a turn is running
 *   done    theme pulse, held briefly        a turn just finished
 *   ask     theme double-blink               the agent asked a question
 *   auth    theme urgent triple-flash        a tool waits for approval
 *   error   red double-blink                 the last turn failed
 *
 * The theme colour is the agent's identity; error is deliberately always red so
 * a failure is recognisable regardless of the agent's colour.  Commands arrive
 * as flat JSON lines over BLE:
 *
 *   {"cmd":"frame","a":[1,1,0,0],"m":[2,5,0,0],"c":[...],"h":[...],"n":[...]}
 *   {"cmd":"agent","slot":0,"state":"busy","color":48860}
 *   {"cmd":"state","state":"busy"}          legacy: every slot, keeps themes
 *   {"cmd":"clear","slot":-1}                reset one/all slots
 *   {"cmd":"pattern","name":"corners"}       hardware bring-up overlay
 *
 * Every command is acknowledged on the same characteristic so the daemon can
 * prove the board received it instead of only that bytes left the PC.  The USB
 * serial port is left to the ESP-IDF console: logs only, no protocol.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "ble_link.h"
#include "matrix.h"
#include "notifier_config.h"
#include "slot_layout.h"
#include "status_line.h"
#include "ws2812.h"

static const char *TAG = "notifier";

#define FRAME_MS 25
#define HOLD_DEFAULT_MS 15000
#define HEARTBEAT_MS 10000
#define STATUS_BUF 768
#define PATTERN_TIMEOUT_MS (30 * 60 * 1000)
#define PATTERN_SCAN_STEP_MS 200
#define PATTERN_SLOTS_STEP_MS 2500

typedef enum {
    MODE_OFF = NOTIFIER_MODE_OFF,
    MODE_IDLE = NOTIFIER_MODE_IDLE,
    MODE_BUSY = NOTIFIER_MODE_BUSY,
    MODE_DONE = NOTIFIER_MODE_DONE,
    MODE_ASK = NOTIFIER_MODE_ASK,
    MODE_AUTH = NOTIFIER_MODE_AUTH,
    MODE_ERROR = NOTIFIER_MODE_ERROR,
} mode_t;

typedef enum {
    PATTERN_NONE = 0,
    PATTERN_CORNERS,
    PATTERN_BLOCKS,
    PATTERN_SCAN,
    PATTERN_SLOTS,
    PATTERN_RED,
    PATTERN_GREEN,
    PATTERN_BLUE,
    PATTERN_RGB,
    PATTERN_CYAN,
    PATTERN_DOT,
    PATTERN_DOT_BR,
    PATTERN_IDLE,
} pattern_t;

typedef struct {
    mode_t mode;
    rgb_t theme;
    bool used;
    int32_t count;
    int32_t hold_ms;
    uint32_t since_ms;
} slot_t;

/* Canvas colours in 8.8 fixed point.  Effects are computed at this resolution
 * so a dim idle breath has many more than the 6-8 levels an 8-bit target would
 * leave after the global brightness ceiling. */
typedef struct {
    uint16_t r;
    uint16_t g;
    uint16_t b;
} rgb16_t;

#define RGB16(r, g, b) ((rgb16_t){ (uint16_t)(r) << 8, (uint16_t)(g) << 8, (uint16_t)(b) << 8 })

/* One slot per agent; the daemon assigns slots 0..NOTIFIER_SLOT_COUNT-1. */
static slot_t s_slots[NOTIFIER_MAX_SLOTS];
static portMUX_TYPE s_slots_mux = portMUX_INITIALIZER_UNLOCKED;

static volatile pattern_t s_pattern = PATTERN_NONE;
static uint32_t s_pattern_since_ms = 0;
static int s_scan_last = -1;

static volatile uint8_t s_brightness = 255;
static uint32_t s_boot_id = 0;
static uint32_t s_last_heartbeat_ms = 0;
static uint8_t s_seq_ack = 0;

/* Per-pixel smoothing across frames in 8.8 fixed point; also makes layout
 * changes cross-fade.  Keeping the fraction (instead of an 8-bit rgb_t) is
 * what removes the visible 1-LSB steps at dim idle levels. */
static uint16_t s_shown[NOTIFIER_PIXELS][3];

static const rgb_t C_ERROR = { 255, 30, 30 };
/* "Turn finished" green, same as the boot success blink; ignores theme. */
static const rgb_t C_DONE = { 0, 220, 60 };

/* Identity colours used until a host assigns a theme. Keep in sync with
 * daemon/notifier_core.py DEFAULT_THEMES. */
static const rgb_t DEFAULT_THEMES[4] = {
    { 0, 190, 220 },   /* 0 cyan */
    { 0, 220, 120 },   /* 1 mint */
    { 255, 140, 0 },   /* 2 orange */
    { 60, 120, 255 },  /* 3 blue */
};

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/** Triangle wave over one phase byte: 0 -> 255 -> 0, cheap on a 240 MHz core. */
static uint8_t tri8(uint8_t phase)
{
    if (phase < 128) {
        return (uint8_t)(phase * 2);
    }
    return (uint8_t)((255 - phase) * 2);
}

/** Cubic-ish gamma: low levels stay soft instead of reading as harsh dots. */
static uint8_t gamma8(uint8_t value)
{
    uint32_t v = value;
    return (uint8_t)((v * v * (uint32_t)value) / (255u * 255u));
}

static void slots_reset_locked(void)
{
    uint32_t now = now_ms();
    for (int i = 0; i < NOTIFIER_MAX_SLOTS; i++) {
        s_slots[i].mode = MODE_OFF;
        s_slots[i].theme = DEFAULT_THEMES[i];
        s_slots[i].used = false;
        s_slots[i].count = 0;
        s_slots[i].hold_ms = 0;
        s_slots[i].since_ms = now;
    }
}

static void slots_init(void)
{
    taskENTER_CRITICAL(&s_slots_mux);
    slots_reset_locked();
    taskEXIT_CRITICAL(&s_slots_mux);
}

static void slots_copy(slot_t *out)
{
    taskENTER_CRITICAL(&s_slots_mux);
    memcpy(out, s_slots, sizeof(s_slots));
    taskEXIT_CRITICAL(&s_slots_mux);
}

static void pattern_stop(void)
{
    if (s_pattern != PATTERN_NONE) {
        s_pattern = PATTERN_NONE;
        s_scan_last = -1;
        ESP_LOGI(TAG, "pattern cleared");
    }
}

static bool pattern_start(const char *name)
{
    pattern_t next;
    if (strcmp(name, "corners") == 0) {
        next = PATTERN_CORNERS;
    } else if (strcmp(name, "blocks") == 0) {
        next = PATTERN_BLOCKS;
    } else if (strcmp(name, "scan") == 0) {
        next = PATTERN_SCAN;
    } else if (strcmp(name, "slots") == 0) {
        next = PATTERN_SLOTS;
    } else if (strcmp(name, "red") == 0) {
        next = PATTERN_RED;
    } else if (strcmp(name, "green") == 0) {
        next = PATTERN_GREEN;
    } else if (strcmp(name, "blue") == 0) {
        next = PATTERN_BLUE;
    } else if (strcmp(name, "rgb") == 0) {
        next = PATTERN_RGB;
    } else if (strcmp(name, "cyan") == 0) {
        next = PATTERN_CYAN;
    } else if (strcmp(name, "dot") == 0) {
        next = PATTERN_DOT;
    } else if (strcmp(name, "dot2") == 0) {
        next = PATTERN_DOT_BR;
    } else if (strcmp(name, "idle") == 0) {
        next = PATTERN_IDLE;
    } else if (strcmp(name, "off") == 0) {
        pattern_stop();
        return true;
    } else {
        return false;
    }
    s_pattern_since_ms = now_ms();
    s_scan_last = -1;
    s_pattern = next;
    ESP_LOGI(TAG, "pattern %s", name);
    return true;
}

static const char *pattern_name(void)
{
    switch (s_pattern) {
    case PATTERN_CORNERS: return "corners";
    case PATTERN_BLOCKS: return "blocks";
    case PATTERN_SCAN: return "scan";
    case PATTERN_SLOTS: return "slots";
    case PATTERN_RED: return "red";
    case PATTERN_GREEN: return "green";
    case PATTERN_BLUE: return "blue";
    case PATTERN_RGB: return "rgb";
    case PATTERN_CYAN: return "cyan";
    case PATTERN_DOT: return "dot";
    case PATTERN_DOT_BR: return "dot2";
    case PATTERN_IDLE: return "idle";
    case PATTERN_NONE:
    default: return "none";
    }
}

/** Queue one protocol line for the connected central; silent when nobody listens. */
static void send_line(const char *line)
{
    if (!ble_link_send_line(line)) {
        ESP_LOGW(TAG, "dropped (no subscriber): %s", line);
    }
}

static void send_ack(const char *cmd, bool ok, const char *detail)
{
    char buf[192];
    snprintf(buf, sizeof(buf),
             "{\"ack\":\"%s\",\"ok\":%s,\"seq\":%u,\"t\":%u%s%s%s}",
             cmd, ok ? "true" : "false", (unsigned)s_seq_ack, (unsigned)now_ms(),
             detail != NULL ? ",\"detail\":\"" : "",
             detail != NULL ? detail : "",
             detail != NULL ? "\"" : "");
    send_line(buf);
    s_seq_ack++;
}

static int mode_priority(mode_t mode)
{
    switch (mode) {
    case MODE_AUTH: return 0;
    case MODE_ASK: return 1;
    case MODE_BUSY: return 2;
    case MODE_ERROR: return 3;
    case MODE_DONE: return 4;
    case MODE_IDLE: return 5;
    case MODE_OFF: return 6;
    }
    return 6;
}

/** Highest-priority slot state, for status/heartbeat/legacy clients. */
static mode_t aggregate_mode(void)
{
    slot_t snapshot[NOTIFIER_MAX_SLOTS];
    slots_copy(snapshot);
    mode_t best = MODE_OFF;
    for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
        if (mode_priority(snapshot[i].mode) < mode_priority(best)) {
            best = snapshot[i].mode;
        }
    }
    return best;
}

static void aggregate_counts(int32_t *count, int32_t *hold_ms)
{
    slot_t snapshot[NOTIFIER_MAX_SLOTS];
    slots_copy(snapshot);
    uint32_t now = now_ms();
    int32_t total = 0;
    int32_t hold = 0;
    for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
        if (snapshot[i].mode == MODE_AUTH || snapshot[i].mode == MODE_ASK) {
            total += snapshot[i].count;
        }
        if (snapshot[i].mode == MODE_DONE || snapshot[i].mode == MODE_ERROR) {
            if (snapshot[i].hold_ms > 0) {
                uint32_t elapsed = now - snapshot[i].since_ms;
                int32_t left = snapshot[i].hold_ms - (int32_t)elapsed;
                if (left > hold) {
                    hold = left;
                }
            }
        }
    }
    *count = total;
    *hold_ms = hold;
}

/** Append with bounds checking; returns the new length or -1 on overflow. */
static int append(char *buf, size_t size, int used, const char *fmt, ...)
{
    if (used < 0 || (size_t)used >= size) {
        return -1;
    }
    va_list args;
    va_start(args, fmt);
    int written = vsnprintf(buf + used, size - (size_t)used, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)written >= size - (size_t)used) {
        return -1;
    }
    return used + written;
}

static void send_status(void)
{
    slot_t snapshot[NOTIFIER_MAX_SLOTS];
    slots_copy(snapshot);

    bool used[NOTIFIER_MAX_SLOTS] = { false };
    for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
        used[i] = snapshot[i].used;
    }
    slot_rect_t rect[NOTIFIER_MAX_SLOTS];
    slot_layout_compute(used, NOTIFIER_SLOT_COUNT, rect);

    int32_t count = 0;
    int32_t hold = 0;
    aggregate_counts(&count, &hold);
    uint32_t now = now_ms();

    /* The JSON is built on the heap on purpose: send_status() runs on the
     * NimBLE host task (right after announce) and on the BLE command task, both
     * of which have a 4 KB stack.  A 768-byte buffer here plus send_line()'s
     * own buffer overflowed the host task once the status line grew. */
    char *buf = malloc(STATUS_BUF);
    if (buf == NULL) {
        return;
    }
    int n = snprintf(buf, STATUS_BUF,
                     "{\"status\":{\"mode\":%d,\"count\":%d,\"hold_ms\":%d,"
                     "\"brightness\":%u,\"gpio\":%d,\"boot\":%u,\"uptime_ms\":%u,"
                     "\"leds\":%d,\"pixels\":%d,\"slots\":%d,\"family\":\"%s\","
                     "\"pat\":\"%s\",\"a\":[",
                     (int)aggregate_mode(), (int)count, (int)hold,
                     (unsigned)s_brightness, ws2812_gpio(), (unsigned)s_boot_id,
                     (unsigned)now, NOTIFIER_SLOT_COUNT, NOTIFIER_PIXELS,
                     NOTIFIER_SLOT_COUNT, NOTIFIER_FAMILY, pattern_name());
    if (n < 0) {
        free(buf);
        return;
    }
    for (int i = 0; i < NOTIFIER_SLOT_COUNT && n > 0; i++) {
        n = append(buf, STATUS_BUF, n, "%s%d", i ? "," : "", used[i] ? 1 : 0);
    }
    n = append(buf, STATUS_BUF, n, "],\"pos\":[");
    for (int i = 0; i < NOTIFIER_SLOT_COUNT && n > 0; i++) {
        if (used[i]) {
            n = append(buf, STATUS_BUF, n, "%s[%d,%d]", i ? "," : "",
                       (int)rect[i].x, (int)rect[i].y);
        } else {
            n = append(buf, STATUS_BUF, n, "%s[-1,-1]", i ? "," : "");
        }
    }
    n = append(buf, STATUS_BUF, n, "],\"m\":[");
    for (int i = 0; i < NOTIFIER_SLOT_COUNT && n > 0; i++) {
        n = append(buf, STATUS_BUF, n, "%s%d", i ? "," : "", (int)snapshot[i].mode);
    }
    n = append(buf, STATUS_BUF, n, "],\"c\":[");
    for (int i = 0; i < NOTIFIER_SLOT_COUNT && n > 0; i++) {
        rgb_t c = snapshot[i].theme;
        n = append(buf, STATUS_BUF, n, "%s%u", i ? "," : "",
                   (unsigned)(((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b));
    }
    n = append(buf, STATUS_BUF, n, "],\"h\":[");
    for (int i = 0; i < NOTIFIER_SLOT_COUNT && n > 0; i++) {
        int32_t left = 0;
        if ((snapshot[i].mode == MODE_DONE || snapshot[i].mode == MODE_ERROR) &&
            snapshot[i].hold_ms > 0) {
            uint32_t elapsed = now - snapshot[i].since_ms;
            left = snapshot[i].hold_ms - (int32_t)elapsed;
            if (left < 0) {
                left = 0;
            }
        }
        n = append(buf, STATUS_BUF, n, "%s%d", i ? "," : "", (int)left);
    }
    n = append(buf, STATUS_BUF, n, "],\"n\":[");
    for (int i = 0; i < NOTIFIER_SLOT_COUNT && n > 0; i++) {
        n = append(buf, STATUS_BUF, n, "%s%d", i ? "," : "", (int)snapshot[i].count);
    }
    n = append(buf, STATUS_BUF, n, "]}}");
    if (n > 0) {
        send_line(buf);
    }
    free(buf);
}

static const char *mode_name(mode_t mode)
{
    switch (mode) {
    case MODE_OFF: return "off";
    case MODE_IDLE: return "idle";
    case MODE_BUSY: return "busy";
    case MODE_DONE: return "done";
    case MODE_ASK: return "ask";
    case MODE_AUTH: return "auth";
    case MODE_ERROR: return "error";
    }
    return "?";
}

static mode_t mode_from_name(const char *name)
{
    if (strcmp(name, "off") == 0) return MODE_OFF;
    if (strcmp(name, "busy") == 0) return MODE_BUSY;
    if (strcmp(name, "done") == 0) return MODE_DONE;
    if (strcmp(name, "ask") == 0) return MODE_ASK;
    if (strcmp(name, "auth") == 0) return MODE_AUTH;
    if (strcmp(name, "error") == 0) return MODE_ERROR;
    return MODE_IDLE;
}

/** Legacy `state`: apply one mode to every slot, keeping each slot's theme. */
static void apply_state(const notifier_line_t *line)
{
    if (line->state[0] == '\0') {
        send_ack("state", false, "missing state");
        return;
    }
    mode_t mode = mode_from_name(line->state);
    int32_t hold = line->hold_ms >= 0 ? line->hold_ms : HOLD_DEFAULT_MS;
    int32_t count = line->count > 0 ? line->count : 0;
    uint32_t now = now_ms();

    taskENTER_CRITICAL(&s_slots_mux);
    for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
        if (s_slots[i].mode != mode || !s_slots[i].used) {
            s_slots[i].since_ms = now;
        }
        s_slots[i].mode = mode;
        s_slots[i].used = true;
        s_slots[i].count = count;
        s_slots[i].hold_ms = hold;
    }
    taskEXIT_CRITICAL(&s_slots_mux);

    ESP_LOGD(TAG, "state=%s count=%d hold=%d", mode_name(mode), (int)count, (int)hold);
    send_ack("state", true, mode_name(mode));
}

/** `agent`: update one slot (manual control / older multi-agent hosts). */
static void apply_agent(const notifier_line_t *line)
{
    if (line->slot < 0 || line->slot >= NOTIFIER_SLOT_COUNT) {
        send_ack("agent", false, "slot");
        return;
    }
    if (line->state[0] == '\0') {
        send_ack("agent", false, "missing state");
        return;
    }
    mode_t mode = mode_from_name(line->state);
    int32_t hold = line->hold_ms >= 0 ? line->hold_ms : HOLD_DEFAULT_MS;
    int32_t count = line->count > 0 ? line->count : 0;
    uint32_t now = now_ms();

    taskENTER_CRITICAL(&s_slots_mux);
    slot_t *slot = &s_slots[line->slot];
    if (slot->mode != mode || !slot->used) {
        slot->since_ms = now;
    }
    slot->mode = mode;
    slot->used = true;
    slot->count = count;
    slot->hold_ms = hold;
    if (line->color >= 0) {
        slot->theme = rgb_from_int(line->color);
    }
    taskEXIT_CRITICAL(&s_slots_mux);

    send_ack("agent", true, mode_name(mode));
}

/** `frame`: one shot for the whole matrix, what the daemon normally sends. */
static void apply_frame(const notifier_line_t *line)
{
    if (line->mode_count == 0) {
        send_ack("frame", false, "missing modes");
        return;
    }
    size_t n = line->mode_count;
    if (n > (size_t)NOTIFIER_SLOT_COUNT) {
        n = (size_t)NOTIFIER_SLOT_COUNT;
    }
    uint32_t now = now_ms();

    taskENTER_CRITICAL(&s_slots_mux);
    for (size_t i = 0; i < n; i++) {
        int32_t raw = line->modes[i];
        mode_t mode = (raw >= 0 && raw < NOTIFIER_MODE_COUNT) ? (mode_t)raw : MODE_IDLE;
        bool used = (i < line->active_count)
                        ? (line->actives[i] != 0)
                        : (mode != MODE_OFF);
        slot_t *slot = &s_slots[i];
        if (slot->mode != mode || slot->used != used) {
            slot->since_ms = now;
        }
        slot->mode = mode;
        slot->used = used;
        slot->hold_ms = (i < line->hold_count && line->holds[i] >= 0)
                            ? line->holds[i]
                            : HOLD_DEFAULT_MS;
        slot->count = (i < line->count_count && line->counts[i] > 0)
                          ? line->counts[i]
                          : 0;
        if (i < line->color_count) {
            slot->theme = rgb_from_int(line->colors[i]);
        }
    }
    taskEXIT_CRITICAL(&s_slots_mux);

    send_ack("frame", true, NULL);
}

static void apply_clear(const notifier_line_t *line)
{
    taskENTER_CRITICAL(&s_slots_mux);
    if (line->slot >= 0 && line->slot < NOTIFIER_SLOT_COUNT) {
        s_slots[line->slot].mode = MODE_OFF;
        s_slots[line->slot].theme = DEFAULT_THEMES[line->slot];
        s_slots[line->slot].used = false;
        s_slots[line->slot].count = 0;
        s_slots[line->slot].hold_ms = 0;
        s_slots[line->slot].since_ms = now_ms();
        taskEXIT_CRITICAL(&s_slots_mux);
        send_ack("clear", true, "slot");
        return;
    }
    slots_reset_locked();
    taskEXIT_CRITICAL(&s_slots_mux);
    send_ack("clear", true, "all");
}

static void handle_line(const char *line)
{
    notifier_line_t parsed;
    if (!notifier_line_parse(line, &parsed)) {
        return;
    }
    if (strcmp(parsed.cmd, "state") == 0) {
        apply_state(&parsed);
    } else if (strcmp(parsed.cmd, "agent") == 0) {
        apply_agent(&parsed);
    } else if (strcmp(parsed.cmd, "frame") == 0) {
        apply_frame(&parsed);
    } else if (strcmp(parsed.cmd, "clear") == 0) {
        apply_clear(&parsed);
    } else if (strcmp(parsed.cmd, "pattern") == 0) {
        bool ok = pattern_start(parsed.name);
        send_ack("pattern", ok, ok ? parsed.name : "name");
    } else if (strcmp(parsed.cmd, "brightness") == 0) {
        if (parsed.level < 0 || parsed.level > 255) {
            send_ack("brightness", false, "range");
            return;
        }
        s_brightness = (uint8_t)parsed.level;
        send_ack("brightness", true, NULL);
    } else if (strcmp(parsed.cmd, "color") == 0) {
        rgb_t direct = {
            (uint8_t)(parsed.r < 0 ? 0 : (parsed.r > 255 ? 255 : parsed.r)),
            (uint8_t)(parsed.g < 0 ? 0 : (parsed.g > 255 ? 255 : parsed.g)),
            (uint8_t)(parsed.b < 0 ? 0 : (parsed.b > 255 ? 255 : parsed.b)),
        };
        pattern_stop();
        for (int i = 0; i < NOTIFIER_PIXELS; i++) {
            s_shown[i][0] = (uint16_t)direct.r << 8;
            s_shown[i][1] = (uint16_t)direct.g << 8;
            s_shown[i][2] = (uint16_t)direct.b << 8;
            matrix_set(i % NOTIFIER_MATRIX_W, i / NOTIFIER_MATRIX_W, direct);
        }
        matrix_show();
        taskENTER_CRITICAL(&s_slots_mux);
        for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
            s_slots[i].mode = MODE_OFF;
            s_slots[i].used = false;
        }
        taskEXIT_CRITICAL(&s_slots_mux);
        send_ack("color", true, NULL);
    } else if (strcmp(parsed.cmd, "ping") == 0) {
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"pong\":\"%s\",\"t\":%u,\"boot\":%u}",
                 parsed.id, (unsigned)now_ms(), (unsigned)s_boot_id);
        send_line(buf);
    } else if (strcmp(parsed.cmd, "status") == 0) {
        send_status();
    } else {
        send_ack(parsed.cmd, false, "unknown cmd");
    }
}

/* FastLED-style per-channel balance, applied to every theme before any effect
 * scales it.  Strips read greenest at full white, so the preset dulls green
 * (and a touch of blue) to make white look neutral; values start from FastLED's
 * TypicalSMD5050 (255, 176, 240).  Tune once per board by eye: show a white
 * theme, lower whichever channel reads hot.  Rounding with /255 keeps a full
 * channel at 255.  Balance only attenuates -- it cannot lift a theme that is
 * already dark in a channel, which is what the done trough's floor is for. */
static rgb_t theme_balance(rgb_t c)
{
    static const rgb_t BALANCE = { 255, 176, 240 };
    return (rgb_t){
        (uint8_t)(((uint16_t)c.r * BALANCE.r + 127u) / 255u),
        (uint8_t)(((uint16_t)c.g * BALANCE.g + 127u) / 255u),
        (uint8_t)(((uint16_t)c.b * BALANCE.b + 127u) / 255u),
    };
}

/* The single brightness pipeline every effect goes through.  An effect names a
 * perceptual level range (0..255 = "how bright it should look") and a triangle
 * phase; gamma8 maps perception to LED code and ONE scale multiplies all three
 * channels, so channel ratios -- the hue -- stay exact at every level.  Two
 * rules belong to this pipeline rather than to any single effect, learned the
 * hard way on this board: dimming must stay equal-ratio, and the floor must
 * stay above the eye's visibility threshold, because a colour whose weakest
 * channel drops out of sight retints warm (idle's old "jumps green" and done's
 * old "orange reads red" were both that; cf. Bezold-Brueckel).  The 8.8 fixed
 * point keeps sub-LSB steps that the renderer's smoothing buffer turns into a
 * visible ramp. */
static rgb16_t theme_dim(rgb_t theme, uint16_t scale88)
{
    return (rgb16_t){
        (uint16_t)(((uint32_t)theme.r * scale88) >> 8),
        (uint16_t)(((uint32_t)theme.g * scale88) >> 8),
        (uint16_t)(((uint32_t)theme.b * scale88) >> 8),
    };
}

/* Steady colour at one perceptual level. */
static rgb16_t theme_level(rgb_t theme, uint8_t level)
{
    return theme_dim(theme, (uint16_t)gamma8(level) * 256u);
}

/* Colour on a triangle between perceptual levels lo <= hi.  gamma8 is applied
 * to the ENDPOINTS once, and the ramp interpolates between them at 8.8
 * resolution: running every frame's level through the 8-bit gamma table
 * instead makes a slow breath advance in uneven whole-code jumps (visible
 * "twitching" at the dark end -- an idle regression caught on the board). */
static rgb16_t theme_ramp(rgb_t theme, uint8_t lo, uint8_t hi, uint8_t wave)
{
    uint16_t lo88 = (uint16_t)gamma8(lo) * 256u;
    uint16_t hi88 = (uint16_t)gamma8(hi) * 256u;
    return theme_dim(theme, (uint16_t)(lo88 + (uint32_t)(hi88 - lo88) * wave / 255u));
}

/**
 * Colour for one slot in `mode` with the agent's `theme`, `elapsed` ms after the
 * state started.  Two states ignore the theme: `done` is forced green so a
 * finished turn reads the same for every agent, and `error` is forced red so a
 * failure is unmistakable.
 */
static rgb16_t effect_color(mode_t mode, rgb_t theme, uint32_t elapsed)
{
    theme = theme_balance(theme);
    switch (mode) {
    case MODE_OFF:
        return RGB16(0, 0, 0);

    case MODE_IDLE: {
        /* 4.8 s breath.  The level range maps to LED code 32..128
         * (12.5%..50%), the window this board's dim blocks are legible in:
         * under it a small dark square vanishes into reflections, over it
         * the slot starts reading busy. */
        uint8_t wave = tri8((uint8_t)((elapsed / 19) & 0xFF));
        return theme_ramp(theme, 128, 203, wave);
    }

    case MODE_BUSY: {
        /* Travel pulse: 1.5 s per cycle, never fully dark. */
        uint8_t wave = tri8((uint8_t)((elapsed / 6) & 0xFF));
        return theme_ramp(theme, 115, 255, wave);
    }

    case MODE_DONE: {
        /* Forced green (boot-success colour), theme deliberately ignored so
         * "finished" never depends on the agent's palette.  Two soft pulses,
         * then a steady reminder; level 203 floors both at half LED code,
         * far enough above the visibility threshold to stay unmistakably
         * green. */
        theme = theme_balance(C_DONE);
        if (elapsed < 1600) {
            uint8_t wave = tri8((uint8_t)((elapsed / 7) & 0xFF));
            return theme_ramp(theme, 203, 255, wave);
        }
        return theme_level(theme, 203);
    }

    case MODE_ASK: {
        /* Two deliberate theme flashes, 1.44 s cycle. */
        uint32_t within = elapsed % 1440;
        if (within < 180 || (within >= 540 && within < 720)) {
            return theme_level(theme, 230);
        }
        if (within < 360 || (within >= 720 && within < 900)) {
            return theme_level(theme, 80);
        }
        return theme_level(theme, 18);
    }

    case MODE_AUTH: {
        /* Urgent: three fast flashes then a pause, 1.4 s cycle. */
        uint32_t slot = (elapsed % 1400) / 140;
        if (slot == 0 || slot == 2 || slot == 4) {
            return theme_level(theme, 255);
        }
        return theme_level(theme, 14);
    }

    case MODE_ERROR: {
        /* Red double-blink, 1.2 s cycle. Theme is ignored on purpose. */
        uint32_t slot = (elapsed % 1200) / 120;
        if (slot == 0 || slot == 2) {
            return theme_level(theme_balance(C_ERROR), 230);
        }
        return RGB16(0, 0, 0);
    }
    }
    return RGB16(0, 0, 0);
}

static void target_fill_rect(rgb16_t *target, int x, int y, int w, int h, rgb16_t color)
{
    for (int dy = 0; dy < h; dy++) {
        for (int dx = 0; dx < w; dx++) {
            int px = x + dx;
            int py = y + dy;
            if (px >= 0 && px < NOTIFIER_MATRIX_W && py >= 0 && py < NOTIFIER_MATRIX_H) {
                target[py * NOTIFIER_MATRIX_W + px] = color;
            }
        }
    }
}

/** Build the canvas for the active bring-up pattern. */
static void build_pattern(rgb16_t *target, uint32_t now)
{
    static const rgb16_t COLORS[4] = {
        RGB16(220, 0, 0),    /* red */
        RGB16(0, 220, 0),    /* green */
        RGB16(0, 80, 220),   /* blue */
        RGB16(220, 180, 0),  /* amber */
    };

    switch (s_pattern) {
    case PATTERN_CORNERS:
        /* 2x2 corners: TL red, TR green, BL blue, BR white. */
        target_fill_rect(target, 0, 0, 2, 2, COLORS[0]);
        target_fill_rect(target, 6, 0, 2, 2, COLORS[1]);
        target_fill_rect(target, 0, 6, 2, 2, COLORS[2]);
        target_fill_rect(target, 6, 6, 2, 2, RGB16(200, 200, 200));
        break;

    case PATTERN_BLOCKS: {
        bool used[NOTIFIER_MAX_SLOTS] = { false };
        for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
            used[i] = true;
        }
        slot_rect_t rect[NOTIFIER_MAX_SLOTS];
        slot_layout_compute(used, NOTIFIER_SLOT_COUNT, rect);
        for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
            target_fill_rect(target, rect[i].x, rect[i].y, rect[i].w, rect[i].h,
                             COLORS[i % 4]);
        }
        break;
    }

    case PATTERN_SCAN: {
        int step = (int)(((now - s_pattern_since_ms) / PATTERN_SCAN_STEP_MS) % NOTIFIER_PIXELS);
        if (step != s_scan_last) {
            s_scan_last = step;
            for (int y = 0; y < NOTIFIER_MATRIX_H; y++) {
                for (int x = 0; x < NOTIFIER_MATRIX_W; x++) {
                    if (matrix_index(x, y) == step) {
                        ESP_LOGI(TAG, "scan pixel %d -> logical (%d,%d)", step, x, y);
                    }
                }
            }
        }
        for (int y = 0; y < NOTIFIER_MATRIX_H; y++) {
            for (int x = 0; x < NOTIFIER_MATRIX_W; x++) {
                if (matrix_index(x, y) == step) {
                    target[y * NOTIFIER_MATRIX_W + x] = RGB16(220, 220, 220);
                }
            }
        }
        break;
    }

    case PATTERN_SLOTS: {
        int active = 1 + (int)(((now - s_pattern_since_ms) / PATTERN_SLOTS_STEP_MS) %
                               NOTIFIER_SLOT_COUNT);
        bool used[NOTIFIER_MAX_SLOTS] = { false };
        for (int i = 0; i < active; i++) {
            used[i] = true;
        }
        slot_rect_t rect[NOTIFIER_MAX_SLOTS];
        slot_layout_compute(used, NOTIFIER_SLOT_COUNT, rect);
        for (int i = 0; i < active; i++) {
            target_fill_rect(target, rect[i].x, rect[i].y, rect[i].w, rect[i].h, COLORS[i]);
        }
        break;
    }

    case PATTERN_RED:
        target_fill_rect(target, 0, 0, NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H,
                         RGB16(220, 0, 0));
        break;

    case PATTERN_GREEN:
        target_fill_rect(target, 0, 0, NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H,
                         RGB16(0, 220, 0));
        break;

    case PATTERN_BLUE:
        target_fill_rect(target, 0, 0, NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H,
                         RGB16(0, 0, 220));
        break;

    case PATTERN_RGB:
        /* Three horizontal bands: top red, middle green, bottom blue. */
        target_fill_rect(target, 0, 0, NOTIFIER_MATRIX_W, 3, RGB16(220, 0, 0));
        target_fill_rect(target, 0, 3, NOTIFIER_MATRIX_W, 3, RGB16(0, 220, 0));
        target_fill_rect(target, 0, 6, NOTIFIER_MATRIX_W, 2, RGB16(0, 0, 220));
        break;

    case PATTERN_CYAN:
        target_fill_rect(target, 0, 0, NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H,
                         RGB16(0, 190, 220));
        break;

    case PATTERN_DOT:
        target[0] = RGB16(255, 255, 255);
        break;

    case PATTERN_DOT_BR:
        target[(NOTIFIER_MATRIX_H - 1) * NOTIFIER_MATRIX_W + (NOTIFIER_MATRIX_W - 1)] =
            RGB16(255, 255, 255);
        break;

    case PATTERN_IDLE:
#if NOTIFIER_PIXELS == 1
        /* One physical slot: the whole "tile" is this single pixel. */
        target[0] = effect_color(MODE_IDLE, (rgb_t){ 0, 190, 220 },
                                 now - s_pattern_since_ms);
#else
        /* Isolated idle breathing on a centred 4x4, for tuning the fade
         * without waiting for a real agent to go idle. */
        target_fill_rect(target, 2, 2, NOTIFIER_SINGLE_W, NOTIFIER_SINGLE_H,
                         effect_color(MODE_IDLE, (rgb_t){ 0, 190, 220 },
                                      now - s_pattern_since_ms));
#endif
        break;

    case PATTERN_NONE:
    default:
        break;
    }
}

/** Build the canvas for the slots' current states. */
static void build_slots(rgb16_t *target, uint32_t now)
{
    slot_t snapshot[NOTIFIER_MAX_SLOTS];
    slots_copy(snapshot);

    bool used[NOTIFIER_MAX_SLOTS] = { false };
    for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
        used[i] = snapshot[i].used;
    }
    slot_rect_t rect[NOTIFIER_MAX_SLOTS];
    slot_layout_compute(used, NOTIFIER_SLOT_COUNT, rect);

    for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
        if (!used[i]) {
            continue;
        }
        uint32_t elapsed = now - snapshot[i].since_ms;
        rgb16_t color = effect_color(snapshot[i].mode, snapshot[i].theme, elapsed);
        target_fill_rect(target, rect[i].x, rect[i].y, rect[i].w, rect[i].h, color);
    }
}

/** Smoothly push a target canvas to the matrix; the ceiling caps brightness. */
static void present(const rgb16_t *target)
{
    uint8_t ceiling = s_brightness < CONFIG_NOTIFIER_MAX_BRIGHTNESS
                          ? s_brightness
                          : CONFIG_NOTIFIER_MAX_BRIGHTNESS;
    for (int i = 0; i < NOTIFIER_PIXELS; i++) {
        /* target is 8.8; applying the ceiling keeps the fraction. */
        uint16_t want[3] = {
            (uint16_t)(((uint32_t)target[i].r * (uint16_t)(ceiling + 1)) >> 8),
            (uint16_t)(((uint32_t)target[i].g * (uint16_t)(ceiling + 1)) >> 8),
            (uint16_t)(((uint32_t)target[i].b * (uint16_t)(ceiling + 1)) >> 8),
        };
        rgb_t out;
        for (int c = 0; c < 3; c++) {
            int32_t delta = (int32_t)want[c] - (int32_t)s_shown[i][c];
            s_shown[i][c] = (uint16_t)((int32_t)s_shown[i][c] + delta * 128 / 255);
        }
        out.r = (uint8_t)((s_shown[i][0] + 128) >> 8);
        out.g = (uint8_t)((s_shown[i][1] + 128) >> 8);
        out.b = (uint8_t)((s_shown[i][2] + 128) >> 8);
        matrix_set(i % NOTIFIER_MATRIX_W, i / NOTIFIER_MATRIX_W, out);
    }
    matrix_show();
}

static void render_task(void *arg)
{
    (void)arg;

    while (true) {
        uint32_t now = now_ms();
        rgb16_t target[NOTIFIER_PIXELS] = { { 0, 0, 0 } };

        if (s_pattern != PATTERN_NONE) {
            if (now - s_pattern_since_ms > PATTERN_TIMEOUT_MS) {
                pattern_stop();
            } else {
                build_pattern(target, now);
            }
        }
        if (s_pattern == PATTERN_NONE) {
            build_slots(target, now);
        }
        present(target);

        /* A held done/error decays back to idle. The daemon also sends idle,
         * but a direct client gets the same behaviour without one. */
        taskENTER_CRITICAL(&s_slots_mux);
        for (int i = 0; i < NOTIFIER_SLOT_COUNT; i++) {
            slot_t *slot = &s_slots[i];
            if ((slot->mode == MODE_DONE || slot->mode == MODE_ERROR) &&
                slot->hold_ms > 0) {
                if (now - slot->since_ms > (uint32_t)slot->hold_ms) {
                    slot->mode = MODE_IDLE;
                    slot->count = 0;
                    slot->since_ms = now;
                }
            }
        }
        taskEXIT_CRITICAL(&s_slots_mux);

        if (ble_link_ready() && now - s_last_heartbeat_ms > HEARTBEAT_MS) {
            s_last_heartbeat_ms = now;
            char buf[96];
            snprintf(buf, sizeof(buf), "{\"heartbeat\":%u,\"mode\":%d,\"boot\":%u}",
                     (unsigned)now, (int)aggregate_mode(), (unsigned)s_boot_id);
            send_line(buf);
        }
        vTaskDelay(pdMS_TO_TICKS(FRAME_MS));
    }
}

static void boot_flash(void)
{
#if defined(CONFIG_NOTIFIER_BOOT_DEMO)
    /* Green -> dim white -> four corners, so a reset is visible and the chain
     * orientation can be checked without a host. */
    matrix_clear();
    matrix_fill_rect(0, 0, NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H,
                     rgb_scale((rgb_t){ 0, 220, 60 }, 30));
    matrix_show();
    vTaskDelay(pdMS_TO_TICKS(160));

    matrix_clear();
    matrix_fill_rect(0, 0, NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H,
                     rgb_scale((rgb_t){ 90, 90, 90 }, 40));
    matrix_show();
    vTaskDelay(pdMS_TO_TICKS(120));

    matrix_clear();
#if NOTIFIER_PIXELS == 1
    /* Single LED: blue is the quick colour-order / DIN check. */
    matrix_fill_rect(0, 0, 1, 1, (rgb_t){ 0, 0, 200 });
#else
    matrix_fill_rect(0, 0, 2, 2, (rgb_t){ 200, 0, 0 });
    matrix_fill_rect(6, 0, 2, 2, (rgb_t){ 0, 200, 0 });
    matrix_fill_rect(0, 6, 2, 2, (rgb_t){ 0, 0, 200 });
    matrix_fill_rect(6, 6, 2, 2, (rgb_t){ 200, 200, 200 });
#endif
    matrix_show();
    vTaskDelay(pdMS_TO_TICKS(700));

    matrix_clear();
    matrix_show();
#endif
}

/**
 * Announce the board. Sent whenever a central subscribes: that is the first
 * moment a message can reach it, and a reconnect (PC slept, daemon restarted,
 * board rebooted) must produce a fresh hello instead of a silent link.
 */
static void announce(void)
{
    char hello[320];
    snprintf(hello, sizeof(hello),
             "{\"hello\":1,\"fw\":\"%s\",\"transport\":\"ble\","
             "\"name\":\"%s\",\"board\":\"%s\",\"family\":\"%s\",\"gpio\":%d,"
             "\"pixels\":%d,\"slots\":%d,\"leds\":%d,"
             "\"layout\":\"%s\",\"boot\":%u,"
             "\"max_brightness\":%d}",
             NOTIFIER_FW_VERSION, CONFIG_NOTIFIER_BLE_NAME, NOTIFIER_BOARD_NAME,
             NOTIFIER_FAMILY, ws2812_gpio(), NOTIFIER_PIXELS, NOTIFIER_SLOT_COUNT,
             NOTIFIER_SLOT_COUNT, NOTIFIER_LAYOUT, (unsigned)s_boot_id,
             CONFIG_NOTIFIER_MAX_BRIGHTNESS);
    send_line(hello);
    ESP_LOGI(TAG, "%s", hello);

    /* Republish the states the board is already showing, so a host that missed
     * transitions (or reconnected late) starts from the truth. */
    send_status();
}

void app_main(void)
{
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    s_boot_id = ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
                ((uint32_t)mac[4] << 8) | (uint32_t)mac[5];

    slots_init();

    int err = matrix_init(CONFIG_NOTIFIER_RGB_GPIO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "matrix init failed: %s", esp_err_to_name(err));
    }
    boot_flash();

    s_last_heartbeat_ms = now_ms();

    esp_err_t ble_err = ble_link_start(handle_line, announce);
    if (ble_err != ESP_OK) {
        ESP_LOGE(TAG, "BLE link failed: %s", esp_err_to_name(ble_err));
    }

    xTaskCreate(render_task, "render", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "ready (%d slot(s), %d pixels on GPIO%d)", NOTIFIER_SLOT_COUNT,
             NOTIFIER_PIXELS, CONFIG_NOTIFIER_RGB_GPIO);
}
