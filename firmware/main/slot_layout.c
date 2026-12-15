/*
 * Canonical slot rectangles for the configured canvas.
 *
 * On the 8x8 matrix coordinates are top-left canvas corners.  The 3x3 grid
 * leaves 2 black columns and 2 black rows between tiles; the single-slot 4x4
 * tile fills the middle exactly (2-pixel margin on all four sides).
 *
 * On the ESP32-C3 the canvas is a single pixel: the one slot is the whole
 * 1x1 rectangle at (0,0).
 */
#include "slot_layout.h"

#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32C3)
static const slot_rect_t LAYOUTS[NOTIFIER_MAX_SLOTS + 1][NOTIFIER_MAX_SLOTS] = {
    /* 0 active: nothing. */
    { { 0, 0, 0, 0 } },
    /* 1 active: the only pixel. */
    { { 0, 0, NOTIFIER_SINGLE_W, NOTIFIER_SINGLE_H } },
};
#else
static const slot_rect_t LAYOUTS[NOTIFIER_MAX_SLOTS + 1][NOTIFIER_MAX_SLOTS] = {
    /* 0 active: nothing. */
    { { 0, 0, 0, 0 } },
    /* 1 active: 4x4, perfectly centred. */
    { { 2, 2, NOTIFIER_SINGLE_W, NOTIFIER_SINGLE_H } },
    /* 2 active: top-left and bottom-right. */
    { { 0, 0, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H },
      { 5, 5, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H } },
    /* 3 active: one above, two below. */
    { { 2, 0, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H },
      { 0, 5, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H },
      { 5, 5, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H } },
    /* 4 active: 2x2 grid. */
    { { 0, 0, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H },
      { 5, 0, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H },
      { 0, 5, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H },
      { 5, 5, NOTIFIER_SLOT_W, NOTIFIER_SLOT_H } },
};
#endif

int slot_layout_compute(const bool used[NOTIFIER_MAX_SLOTS], int slot_count,
                        slot_rect_t out[NOTIFIER_MAX_SLOTS])
{
    memset(out, 0, sizeof(slot_rect_t) * NOTIFIER_MAX_SLOTS);
    if (used == NULL || slot_count <= 0) {
        return 0;
    }
    if (slot_count > NOTIFIER_MAX_SLOTS) {
        slot_count = NOTIFIER_MAX_SLOTS;
    }

    int active = 0;
    for (int i = 0; i < slot_count; i++) {
        if (used[i]) {
            active++;
        }
    }
    if (active == 0) {
        return 0;
    }

    int next = 0;
    for (int i = 0; i < slot_count; i++) {
        if (used[i]) {
            out[i] = LAYOUTS[active][next++];
        }
    }
    return active;
}
