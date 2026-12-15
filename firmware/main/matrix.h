/*
 * Logical canvas for the WS2812 display: 8x8 on the ESP32-S3-Matrix,
 * 1x1 on the ESP32-C3 SuperMini.
 *
 * Drawing code works in logical coordinates with (0,0) at the top-left as the
 * board is normally viewed; matrix_show() translates the canvas into the
 * physical chain order.  The chain order is not documented by Waveshare, so
 * the mapping is compiled from four orientation switches and can be calibrated
 * with the `pattern` command (see docs/matrix-layout.md).
 */
#pragma once

#include <stdint.h>

#include "ws2812.h"

/** Clear the canvas to black (does not push a frame). */
void matrix_clear(void);

/** Set one logical pixel; out-of-range coordinates are ignored. */
void matrix_set(int x, int y, rgb_t color);

/** Fill an axis-aligned rectangle; clipped to the canvas. */
void matrix_fill_rect(int x, int y, int w, int h, rgb_t color);

/** Push the canvas to the chain. */
void matrix_show(void);

/**
 * Physical chain index for a logical pixel.
 *
 * Exposed for the bring-up `scan` pattern, which walks the chain in order and
 * prints the logical coordinate it lands on.
 */
int matrix_index(int x, int y);

/** Initialize the RMT output and the logical-to-chain map. */
int matrix_init(int gpio);
