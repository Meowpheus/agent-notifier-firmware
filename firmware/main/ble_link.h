/*
 * BLE peripheral transport for the notifier.
 *
 * The board advertises a Nordic-UART-style GATT service: a central writes
 * newline-terminated JSON lines to the RX characteristic and receives every
 * line the firmware produces as a notification on TX. No pairing, no bonding:
 * the link carries nothing secret, and "just works" keeps reconnects instant.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

/** Called once per complete line received on the RX characteristic. */
typedef void (*ble_link_line_cb_t)(const char *line);

/** Called when a central subscribes to TX, i.e. when it can actually receive. */
typedef void (*ble_link_ready_cb_t)(void);

/**
 * Bring up the BLE stack and start advertising.
 *
 * @param on_line   handler for every complete command line (runs on the link's
 *                  own task, never inside the NimBLE host task)
 * @param on_ready  called after a central enables notifications, which is the
 *                  first moment a message can reach it
 */
esp_err_t ble_link_start(ble_link_line_cb_t on_line, ble_link_ready_cb_t on_ready);

/** True while a central is connected and has enabled TX notifications. */
bool ble_link_ready(void);

/**
 * Send one line to the connected central, appending the newline.
 *
 * @return false when nobody is subscribed or the stack refused the write; the
 *         caller treats silence as "nothing to do" rather than an error.
 */
bool ble_link_send_line(const char *line);
