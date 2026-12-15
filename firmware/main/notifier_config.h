/*
 * Shared hardware limits for the agent status notifier firmware.
 *
 * The same source builds two board families:
 *
 *   ESP32-S3-Matrix      8x8 WS2812B canvas (64 pixels), four slots as 3x3
 *                         tiles (a 4x4 tile when a slot is alone), GPIO14.
 *   ESP32-C3 SuperMini    one onboard WS2812B, one slot, GPIO8.
 *
 * Geometry is selected at compile time from the ESP-IDF target.  The daemon
 * discovers the result from `hello.slots` / `hello.pixels`; no host flag is
 * needed to choose the board.
 *
 * Keep NOTIFIER_MAX_SLOTS in sync with daemon/notifier_core.py MAX_SLOTS: the
 * daemon assigns agents to slots 0..MAX_SLOTS-1 and sends one `frame` for all
 * of them.
 */
#pragma once

#include "sdkconfig.h"

/**
 * Firmware identity reported in `hello` and `status`.
 *
 * `family` names the hardware family and `slots` the number of agent slots, so
 * a host can tell the matrix build (64 px, 4 slots by default), the single-LED
 * C3 build (1 px, 1 slot) and the 8-LED ring branch (`family:"ring"`, 8 slots)
 * without guessing from `leds`, which used to mean "pixels on the chain" there
 * and "slots" here.
 */
#if defined(CONFIG_IDF_TARGET_ESP32C3)
#define NOTIFIER_FAMILY "single"
#define NOTIFIER_BOARD_NAME "esp32c3-supermini"
#define NOTIFIER_FW_VERSION "agent-notifier/4.2.0-c3"
#define NOTIFIER_LAYOUT "1x1"

/** Physical geometry: one onboard WS2812B, one slot. */
#define NOTIFIER_MATRIX_W 1
#define NOTIFIER_MATRIX_H 1
#define NOTIFIER_PIXELS 1
#define NOTIFIER_MAX_SLOTS 1
#define NOTIFIER_SLOT_W 1
#define NOTIFIER_SLOT_H 1
#define NOTIFIER_SLOT_GAP 0
#define NOTIFIER_SINGLE_W 1
#define NOTIFIER_SINGLE_H 1
#else
#define NOTIFIER_FAMILY "matrix"
#define NOTIFIER_BOARD_NAME "matrix8x8"
#define NOTIFIER_FW_VERSION "agent-notifier/4.1.0"
#define NOTIFIER_LAYOUT "3x3+1x4x4/2"

/** Physical matrix geometry. */
#define NOTIFIER_MATRIX_W 8
#define NOTIFIER_MATRIX_H 8
#define NOTIFIER_PIXELS (NOTIFIER_MATRIX_W * NOTIFIER_MATRIX_H)

/** Hard ceiling for compile-time arrays; Kconfig can enable fewer slots. */
#define NOTIFIER_MAX_SLOTS 4

/** Tile used by every slot, and the 2-pixel gutter between rows/columns. */
#define NOTIFIER_SLOT_W 3
#define NOTIFIER_SLOT_H 3
#define NOTIFIER_SLOT_GAP 2

/** A single active slot gets a slightly larger tile so it can be centred. */
#define NOTIFIER_SINGLE_W 4
#define NOTIFIER_SINGLE_H 4
#endif

#if defined(CONFIG_NOTIFIER_SLOT_COUNT) && CONFIG_NOTIFIER_SLOT_COUNT > 0
#define NOTIFIER_SLOT_COUNT CONFIG_NOTIFIER_SLOT_COUNT
#else
#define NOTIFIER_SLOT_COUNT NOTIFIER_MAX_SLOTS
#endif

/** Protocol mode numbers, shared by status/heartbeat and the frame command. */
#define NOTIFIER_MODE_OFF 0
#define NOTIFIER_MODE_IDLE 1
#define NOTIFIER_MODE_BUSY 2
#define NOTIFIER_MODE_DONE 3
#define NOTIFIER_MODE_ASK 4
#define NOTIFIER_MODE_AUTH 5
#define NOTIFIER_MODE_ERROR 6
#define NOTIFIER_MODE_COUNT 7
