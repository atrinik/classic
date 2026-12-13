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
    /* Hidden windows still pass often enough to keep draining commands. */
    CHECK(WINDOW_PACE_SUSPENDED_INTERVAL_MS > 1000U / WINDOW_PACE_BACKGROUND_FPS);
    CHECK(WINDOW_PACE_SUSPENDED_INTERVAL_MS <= 100U);
    return 0;
}
