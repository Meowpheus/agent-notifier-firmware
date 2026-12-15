/*
 * WS2812B output for the configured canvas (800 kHz, 24 bits per pixel).
 *
 * The RMT channel is initialized once; each frame is one RMT write of the
 * chain's payload.  The transmitter blocks until the frame is on the wire,
 * which costs about 1.9 ms for the 64-pixel matrix and microseconds for the
 * single C3 pixel.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "notifier_config.h"

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} rgb_t;

/** Largest chain this build can drive (64 on the matrix, 1 on the C3). */
#define WS2812_MAX_PIXELS NOTIFIER_PIXELS

/**
 * Initialize the RMT transmitter on `gpio`.
 *
 * @param gpio   data pin of the LED chain
 * @param count  chain length (clamped to 1..WS2812_MAX_PIXELS)
 * @return ESP_OK on success
 */
esp_err_t ws2812_init(int gpio, int count);

/** Data pin currently in use, or -1 before init. */
int ws2812_gpio(void);

/** Number of pixels in the configured chain. */
int ws2812_count(void);

/**
 * Push one frame of `count` pixels (clamped to the configured chain length).
 * Pixels beyond `count` are not transmitted. Blocks for the RMT transfer.
 */
esp_err_t ws2812_show_frame(const rgb_t *pixels, size_t count);

/** Fill every configured pixel with one colour, then push a frame. */
esp_err_t ws2812_show(rgb_t color);

/** First pixel of the last frame accepted by the hardware layer. */
rgb_t ws2812_last(void);

/** Scale a colour by 0..255 with 8-bit fixed point. */
rgb_t rgb_scale(rgb_t c, uint8_t scale);

/** Linear blend a->b by 0..255. */
rgb_t rgb_lerp(rgb_t a, rgb_t b, uint8_t t);

/** Decode MSB-first 0xRRGGBB. */
rgb_t rgb_from_int(int32_t value);

extern const rgb_t RGB_BLACK;
