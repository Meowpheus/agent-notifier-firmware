/*
 * WS2812 canvas and the physical chain mapping.
 *
 * On the ESP32-C3 the canvas is 1x1, so the mapping below reduces to pixel 0
 * and the matrix calibration switches have no effect.
 *
 * Waveshare's own demo drives the panel row-major, progressively, with
 * Adafruit_NeoPixel and NEO_RGB: logical (row, col) is pixel row * 8 + col.
 * The chain start is at the bottom-right corner when the board is viewed with
 * the USB port down, so the logical image is rotated 180 degrees by default
 * (FLIP_X + FLIP_Y). The switches below are calibration fallbacks for a
 * different panel batch, not the normal configuration:
 *
 *   COLUMN_MAJOR  columns are chained one after another (else rows)
 *   SERPENTINE    every other line runs in the opposite direction
 *   FLIP_X/FLIP_Y mirror logical coordinates before mapping
 */
#include "matrix.h"

#include <string.h>

#include "esp_log.h"
#include "notifier_config.h"
#include "sdkconfig.h"

#if defined(CONFIG_IDF_TARGET_ESP32C3)
static const char *TAG = "led";
#else
static const char *TAG = "matrix";
#endif

static rgb_t s_canvas[NOTIFIER_PIXELS];
static uint8_t s_map[NOTIFIER_PIXELS];

#if defined(CONFIG_NOTIFIER_MATRIX_COLUMN_MAJOR)
#define MATRIX_COLUMN_MAJOR 1
#else
#define MATRIX_COLUMN_MAJOR 0
#endif

#if defined(CONFIG_NOTIFIER_MATRIX_SERPENTINE)
#define MATRIX_SERPENTINE 1
#else
#define MATRIX_SERPENTINE 0
#endif

#if defined(CONFIG_NOTIFIER_MATRIX_FLIP_X)
#define MATRIX_FLIP_X 1
#else
#define MATRIX_FLIP_X 0
#endif

#if defined(CONFIG_NOTIFIER_MATRIX_FLIP_Y)
#define MATRIX_FLIP_Y 1
#else
#define MATRIX_FLIP_Y 0
#endif

int matrix_index(int x, int y)
{
    if (x < 0 || x >= NOTIFIER_MATRIX_W || y < 0 || y >= NOTIFIER_MATRIX_H) {
        return -1;
    }
#if MATRIX_FLIP_X
    x = NOTIFIER_MATRIX_W - 1 - x;
#endif
#if MATRIX_FLIP_Y
    y = NOTIFIER_MATRIX_H - 1 - y;
#endif

    /* Waveshare's own demo uses Adafruit_NeoPixel with NEO_RGB and drives
     * pixel (row, col) as row * 8 + col: row-major, progressive, index 0 at
     * the top-left. The column-major/serpentine variants are calibration
     * fallbacks, not the default. */
    if (MATRIX_COLUMN_MAJOR) {
#if MATRIX_SERPENTINE
        int line = (x & 1) ? (NOTIFIER_MATRIX_H - 1 - y) : y;
#else
        int line = y;
#endif
        return x * NOTIFIER_MATRIX_H + line;
    }

#if MATRIX_SERPENTINE
    int line = (y & 1) ? (NOTIFIER_MATRIX_W - 1 - x) : x;
#else
    int line = x;
#endif
    return y * NOTIFIER_MATRIX_W + line;
}

int matrix_init(int gpio)
{
    for (int y = 0; y < NOTIFIER_MATRIX_H; y++) {
        for (int x = 0; x < NOTIFIER_MATRIX_W; x++) {
            s_map[y * NOTIFIER_MATRIX_W + x] = (uint8_t)matrix_index(x, y);
        }
    }
    esp_err_t err = ws2812_init(gpio, NOTIFIER_PIXELS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "WS2812 init failed: %s", esp_err_to_name(err));
        return err;
    }
    matrix_clear();
    matrix_show();
    ESP_LOGI(TAG, "canvas %dx%d, %d pixels, column_major=%d serpentine=%d flip_x=%d flip_y=%d",
             NOTIFIER_MATRIX_W, NOTIFIER_MATRIX_H, NOTIFIER_PIXELS,
             MATRIX_COLUMN_MAJOR, MATRIX_SERPENTINE, MATRIX_FLIP_X, MATRIX_FLIP_Y);
    return ESP_OK;
}

void matrix_clear(void)
{
    memset(s_canvas, 0, sizeof(s_canvas));
}

void matrix_set(int x, int y, rgb_t color)
{
    if (x < 0 || x >= NOTIFIER_MATRIX_W || y < 0 || y >= NOTIFIER_MATRIX_H) {
        return;
    }
    s_canvas[y * NOTIFIER_MATRIX_W + x] = color;
}

void matrix_fill_rect(int x, int y, int w, int h, rgb_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    for (int dy = 0; dy < h; dy++) {
        for (int dx = 0; dx < w; dx++) {
            matrix_set(x + dx, y + dy, color);
        }
    }
}

void matrix_show(void)
{
    rgb_t frame[NOTIFIER_PIXELS];
    for (int i = 0; i < NOTIFIER_PIXELS; i++) {
        frame[s_map[i]] = s_canvas[i];
    }
    ws2812_show_frame(frame, NOTIFIER_PIXELS);
}
