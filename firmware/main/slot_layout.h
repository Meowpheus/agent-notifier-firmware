/*
 * Slot layout on the 8x8 canvas.
 *
 * Four agent slots share the matrix as 3x3 tiles separated by a 2-pixel gutter
 * (3 + 2 + 3).  How many slots are actually present decides where the tiles
 * go: one alone in the middle (grown to 4x4 so it is exactly centred), two on
 * a diagonal, three as a pyramid (one above, two below), four as a 2x2 grid.
 *
 * The function is pure and table-driven so the same rectangles can be
 * inspected through `status.pos` without a display attached.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "notifier_config.h"

typedef struct {
    int8_t x;
    int8_t y;
    int8_t w;
    int8_t h;
} slot_rect_t;

/**
 * Fill `out` with one rectangle per configured slot.
 *
 * Active slots are taken in ascending slot order and assigned to the canonical
 * position for that count.  Slots that are not active get a 0x0 rectangle at
 * (0,0).
 *
 * @return number of active slots (0..NOTIFIER_SLOT_COUNT)
 */
int slot_layout_compute(const bool used[NOTIFIER_MAX_SLOTS], int slot_count,
                        slot_rect_t out[NOTIFIER_MAX_SLOTS]);
