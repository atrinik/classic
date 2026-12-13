/* Copyright 2026 The Atrinik Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <live_movement_input.h>
#include <window_pace.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            abort();                                                        \
        }                                                                   \
    } while (0)

int main(void) {
    for (unsigned int bits = 0; bits < 8; bits++) {
        SDL_WindowFlags flags = (bits & 1 ? SDL_WINDOW_INPUT_FOCUS : 0) |
                                (bits & 2 ? SDL_WINDOW_HIDDEN : 0) |
                                (bits & 4 ? SDL_WINDOW_MINIMIZED : 0);
        bool visible = (bits & 6) == 0;
        for (int diagnostic = 0; diagnostic <= 1; diagnostic++) {
            window_pace_t pace = window_pace_from_flags(flags, diagnostic);
            /* Losing focus never stops presentation; only hiding does. */
            CHECK(window_pace_presents(pace) == visible);
            if (!visible) {
                CHECK(pace == WINDOW_PACE_SUSPENDED);
            } else if (diagnostic || (bits & 1) != 0) {
                CHECK(pace == WINDOW_PACE_FOREGROUND);
            } else {
                CHECK(pace == WINDOW_PACE_BACKGROUND);
            }
            /* A live movement diagnostic keeps its full-rate cadence exactly
             * where its own window check accepts the window. */
            CHECK((pace == WINDOW_PACE_FOREGROUND) ==
                  live_movement_window_is_active(flags, diagnostic));
        }
    }

    /* The foreground honours the user's limit, including unlimited. */
    CHECK(window_pace_frame_interval_ms(WINDOW_PACE_FOREGROUND, 30) == 33);
    CHECK(window_pace_frame_interval_ms(WINDOW_PACE_FOREGROUND, 60) == 16);
    CHECK(window_pace_frame_interval_ms(WINDOW_PACE_FOREGROUND, 120) == 8);
    CHECK(window_pace_frame_interval_ms(WINDOW_PACE_FOREGROUND, 0) == 0);

    /* The background never runs faster than its cap, nor faster than the
     * user's own lower limit. */
    const int limits[] = {30, 60, 120, 0};
    for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
        CHECK(window_pace_frame_interval_ms(WINDOW_PACE_BACKGROUND, limits[i]) ==
              1000U / WINDOW_PACE_BACKGROUND_FPS);
        CHECK(window_pace_frame_interval_ms(WINDOW_PACE_SUSPENDED, limits[i]) ==
              WINDOW_PACE_SUSPENDED_INTERVAL_MS);
    }
    CHECK(window_pace_frame_interval_ms(WINDOW_PACE_BACKGROUND, 20) == 50);
    /* Hidden windows wait longer than background ones, but still pass often
     * enough to keep draining queued server commands. */
    CHECK(WINDOW_PACE_SUSPENDED_INTERVAL_MS > 1000U / WINDOW_PACE_BACKGROUND_FPS);
    CHECK(WINDOW_PACE_SUSPENDED_INTERVAL_MS <= 100U);

    /* Each pass waits only for the rest of its interval, measured from the
     * pass start, and never longer than one interval. */
    const window_pace_t paces[] = {WINDOW_PACE_SUSPENDED,
                                   WINDOW_PACE_BACKGROUND,
                                   WINDOW_PACE_FOREGROUND};
    for (size_t p = 0; p < sizeof(paces) / sizeof(paces[0]); p++) {
        for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
            uint32_t interval = window_pace_frame_interval_ms(paces[p], limits[i]);
            for (uint32_t elapsed = 0; elapsed <= interval + 2; elapsed++) {
                uint32_t wait = window_pace_wait_ms(paces[p], limits[i], elapsed);
                CHECK(wait == (elapsed < interval ? interval - elapsed : 0));
                CHECK(wait <= interval);
            }
            CHECK(window_pace_wait_ms(paces[p], limits[i], UINT32_MAX) == 0);
        }
    }
    CHECK(window_pace_wait_ms(WINDOW_PACE_FOREGROUND, 0, 0) == 0);
    CHECK(window_pace_wait_ms(WINDOW_PACE_FOREGROUND, 60, 15) == 1);
    CHECK(window_pace_wait_ms(WINDOW_PACE_BACKGROUND, 60, 10) == 23);
    CHECK(window_pace_wait_ms(WINDOW_PACE_SUSPENDED, 0, 30) == 70);
    return 0;
}
