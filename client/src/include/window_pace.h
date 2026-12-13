/* Copyright 2026 The Atrinik Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef WINDOW_PACE_H
#define WINDOW_PACE_H
#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL_video.h>

/** How the main loop paces the client window. */
typedef enum window_pace {
    /** Hidden or minimized: nothing is presented. */
    WINDOW_PACE_SUSPENDED,
    /** Visible without input focus, for example behind a chat window. */
    WINDOW_PACE_BACKGROUND,
    /** Visible with input focus, or owned by a live movement diagnostic. */
    WINDOW_PACE_FOREGROUND,
} window_pace_t;

/** Frame cap for a visible window that does not have input focus. */
#define WINDOW_PACE_BACKGROUND_FPS 30
/** Main loop pass length while suspended. Each pass still drains the usual
 * bounded share of queued server commands, ten times a second. */
#define WINDOW_PACE_SUSPENDED_INTERVAL_MS 100

/**
 * A visible diagnostic owns its cadence without acquiring input focus.
 * SDL's Wayland driver does not report a minimize done by the compositor,
 * so such a window keeps presenting there: at the background pace, or at
 * full rate under a diagnostic.
 */
static inline window_pace_t window_pace_from_flags(SDL_WindowFlags flags, bool diagnostic) {
    if ((flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0) {
        return WINDOW_PACE_SUSPENDED;
    }
    if (diagnostic || (flags & SDL_WINDOW_INPUT_FOCUS) != 0) {
        return WINDOW_PACE_FOREGROUND;
    }
    return WINDOW_PACE_BACKGROUND;
}

/** Whether the window is visible, so the game animates and presents. */
static inline bool window_pace_presents(window_pace_t pace) {
    return pace != WINDOW_PACE_SUSPENDED;
}

/**
 * Shortest main loop pass in milliseconds; 0 does not wait.
 * @param pace
 * Current window pace.
 * @param fps_limit
 * The user's FPS limit, or 0 when it is unlimited.
 */
static inline uint32_t window_pace_frame_interval_ms(window_pace_t pace, int fps_limit) {
    uint32_t interval = fps_limit > 0 ? 1000U / (uint32_t)fps_limit : 0;

    switch (pace) {
        case WINDOW_PACE_SUSPENDED:
            return WINDOW_PACE_SUSPENDED_INTERVAL_MS;
        case WINDOW_PACE_BACKGROUND:
            return interval > 1000U / WINDOW_PACE_BACKGROUND_FPS
                       ? interval
                       : 1000U / WINDOW_PACE_BACKGROUND_FPS;
        case WINDOW_PACE_FOREGROUND:
        default:
            return interval;
    }
}

/**
 * How long to wait after a pass that took elapsed_ms; 0 does not wait.
 * @param pace
 * Current window pace.
 * @param fps_limit
 * The user's FPS limit, or 0 when it is unlimited.
 * @param elapsed_ms
 * Time the pass has taken so far.
 */
static inline uint32_t window_pace_wait_ms(window_pace_t pace, int fps_limit, uint32_t elapsed_ms) {
    uint32_t interval = window_pace_frame_interval_ms(pace, fps_limit);
    return elapsed_ms < interval ? interval - elapsed_ms : 0;
}
#endif
