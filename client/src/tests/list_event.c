/* Copyright 2026 The Atrinik Project
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Headless tests of toolkit list mouse routing through the real list and
 * scrollbar handlers; fonts and UI ticks are stubbed. */
#include "../gui/toolkit/list.c"
#include "../gui/toolkit/scrollbar.c"
#include <stdio.h>

#define TEST_CHECK(condition)                                                               \
    do {                                                                                    \
        if (!(condition)) {                                                                 \
            fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            abort();                                                                        \
        }                                                                                   \
    } while (0)

enum {
    TEST_ROWS = 10,
    TEST_VISIBLE_ROWS = 4,
    TEST_ROW_HEIGHT = 10,
    TEST_COLUMN_WIDTH = 100
};

SDL_Surface *OfflineRenderSurface;

static font_struct test_font = {.height = TEST_ROW_HEIGHT - 1, .ref = 1};
static unsigned int row_callbacks;

font_struct *font_get_weak(const char *name, uint8_t size) {
    (void)name;
    (void)size;
    return &test_font;
}

void font_free(font_struct *font) {
    TEST_CHECK(font == &test_font && font->ref > 0);
    font->ref--;
}

uint32_t client_ui_ticks(void) {
    return 0;
}

/* The list and scrollbar install these renderers; input tests never draw. */
void draw_frame(SDL_Surface *surface, int x, int y, int w, int h) {
    (void)surface;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    TEST_CHECK(false);
}

Uint32 surface_map_rgb(SDL_Surface *surface, Uint8 red, Uint8 green, Uint8 blue) {
    (void)surface;
    (void)red;
    (void)green;
    (void)blue;
    TEST_CHECK(false);
    return 0;
}

bool surface_fill_rect(SDL_Surface *surface, const SDL_Rect *rectangle, Uint32 color) {
    (void)surface;
    (void)rectangle;
    (void)color;
    TEST_CHECK(false);
    return false;
}

void border_create_sdl_color(SDL_Surface *surface,
                             SDL_Rect *coords,
                             int thickness,
                             SDL_Color *color) {
    (void)surface;
    (void)coords;
    (void)thickness;
    (void)color;
    TEST_CHECK(false);
}

int lineRGBA(SDL_Surface *surface,
             Sint16 x1,
             Sint16 y1,
             Sint16 x2,
             Sint16 y2,
             Uint8 red,
             Uint8 green,
             Uint8 blue,
             Uint8 alpha) {
    (void)surface;
    (void)x1;
    (void)y1;
    (void)x2;
    (void)y2;
    (void)red;
    (void)green;
    (void)blue;
    (void)alpha;
    TEST_CHECK(false);
    return -1;
}

static void count_row_callback(list_struct *list, uint32_t row, SDL_Event *event) {
    (void)list;
    (void)row;
    (void)event;
    row_callbacks++;
}

/** Build a shown, scrollable list placed at (20, 30) inside a parent at (5, 7). */
static list_struct *test_list_create(void) {
    list_struct *list = list_create(TEST_VISIBLE_ROWS, 1, 0);
    list->row_height_adjust = 1;
    list_set_column(list, 0, TEST_COLUMN_WIDTH, 0, NULL, -1);
    for (uint32_t row = 0; row < TEST_ROWS; row++) {
        list_add(list, row, 0, "row");
    }
    list_scrollbar_enable(list);
    list_set_parent(list, 5, 7);
    list->x = 20;
    list->y = 30;
    list->handle_mouse_row_func = count_row_callback;
    TEST_CHECK(LIST_ROW_HEIGHT(list) == TEST_ROW_HEIGHT);
    return list;
}

/** Screen coordinates of the middle of a visible row (0-based) in column 0. */
static void test_row_point(const list_struct *list, uint32_t visible_row, float *x, float *y) {
    *x = (float)(list->px + list->x + TEST_COLUMN_WIDTH / 2);
    *y = (float)(list->py + LIST_ROWS_START(list) + (int)visible_row * TEST_ROW_HEIGHT +
                 TEST_ROW_HEIGHT / 2);
}

static SDL_Event test_wheel(float x, float y, float amount, SDL_MouseWheelDirection direction) {
    SDL_Event event = {0};
    event.type = SDL_EVENT_MOUSE_WHEEL;
    event.wheel.mouse_x = x;
    event.wheel.mouse_y = y;
    event.wheel.y = amount;
    event.wheel.direction = direction;
    return event;
}

static void test_wheel_scrolls_one_row_per_notch(void) {
    list_struct *list = test_list_create();
    float x, y;
    test_row_point(list, 0, &x, &y);

    SDL_Event down = test_wheel(x, y, -1.0f, SDL_MOUSEWHEEL_NORMAL);
    TEST_CHECK(list_handle_mouse(list, &down) == 1);
    TEST_CHECK(list->row_selected == 2 && list->row_offset == 0);
    /* The row callback observes wheel input as it did before SDL3. */
    TEST_CHECK(row_callbacks == 1);

    SDL_Event up = test_wheel(x, y, 1.0f, SDL_MOUSEWHEEL_NORMAL);
    TEST_CHECK(list_handle_mouse(list, &up) == 1);
    TEST_CHECK(list->row_selected == 1 && list->row_offset == 0);

    /* A flipped (natural scrolling) device reports the same physical motion
     * with the opposite sign. */
    SDL_Event flipped_down = test_wheel(x, y, 1.0f, SDL_MOUSEWHEEL_FLIPPED);
    TEST_CHECK(list_handle_mouse(list, &flipped_down) == 1);
    TEST_CHECK(list->row_selected == 2);

    /* Fractional high-resolution deltas still move by whole rows. */
    SDL_Event fine_up = test_wheel(x, y, 0.25f, SDL_MOUSEWHEEL_NORMAL);
    TEST_CHECK(list_handle_mouse(list, &fine_up) == 1);
    TEST_CHECK(list->row_selected == 1);

    list_remove(list);
    row_callbacks = 0;
}

static void test_wheel_keeps_selection_visible_and_bounded(void) {
    list_struct *list = test_list_create();
    float x, y;
    test_row_point(list, 1, &x, &y);

    SDL_Event down = test_wheel(x, y, -1.0f, SDL_MOUSEWHEEL_NORMAL);
    for (int notch = 0; notch < TEST_ROWS + 5; notch++) {
        TEST_CHECK(list_handle_mouse(list, &down) == 1);
        TEST_CHECK(list->row_selected > list->row_offset);
        TEST_CHECK(list->row_selected <= list->row_offset + TEST_VISIBLE_ROWS);
    }
    TEST_CHECK(list->row_selected == TEST_ROWS);
    TEST_CHECK(list->row_offset == TEST_ROWS - TEST_VISIBLE_ROWS);
    /* The scrollbar shares the list's offset, so it follows the wheel. */
    TEST_CHECK(*list->scrollbar.scroll_offset == list->row_offset);

    SDL_Event up = test_wheel(x, y, 1.0f, SDL_MOUSEWHEEL_NORMAL);
    for (int notch = 0; notch < TEST_ROWS + 5; notch++) {
        TEST_CHECK(list_handle_mouse(list, &up) == 1);
    }
    TEST_CHECK(list->row_selected == 1 && list->row_offset == 0);

    list_remove(list);
    row_callbacks = 0;
}

static void test_wheel_over_scrollbar_scrolls_once(void) {
    list_struct *list = test_list_create();
    float x, y;
    test_row_point(list, 1, &x, &y);
    /* The scrollbar column is inside the list's hit box, right of the rows. */
    x = (float)(list->px + list->x + list->width + list->scrollbar.background.w / 2);

    SDL_Event down = test_wheel(x, y, -1.0f, SDL_MOUSEWHEEL_NORMAL);
    TEST_CHECK(scrollbar_event(&list->scrollbar, &down) == 0);
    TEST_CHECK(list_handle_mouse(list, &down) == 1);
    TEST_CHECK(list->row_selected == 2);
    TEST_CHECK(row_callbacks == 0);

    list_remove(list);
    row_callbacks = 0;
}

static void test_wheel_outside_or_sideways_is_ignored(void) {
    list_struct *list = test_list_create();
    float x, y;
    test_row_point(list, 0, &x, &y);

    SDL_Event outside =
        test_wheel(x, (float)(list->py + list->y - 5), -1.0f, SDL_MOUSEWHEEL_NORMAL);
    TEST_CHECK(list_handle_mouse(list, &outside) == 0);
    TEST_CHECK(list->row_selected == 1 && list->row_offset == 0);

    /* A purely horizontal wheel only refreshes the hovered row. */
    SDL_Event sideways = test_wheel(x, y, 0.0f, SDL_MOUSEWHEEL_NORMAL);
    sideways.wheel.x = 1.0f;
    TEST_CHECK(list_handle_mouse(list, &sideways) == 1);
    TEST_CHECK(list->row_selected == 1 && list->row_highlighted == 1);
    TEST_CHECK(list_handle_mouse(list, &sideways) == 0);

    SDL_Event key = {.type = SDL_EVENT_KEY_DOWN};
    TEST_CHECK(list_handle_mouse(list, &key) == 0);
    TEST_CHECK(list_handle_mouse(NULL, &outside) == 0);

    list_remove(list);
    row_callbacks = 0;
}

int main(void) {
    test_wheel_scrolls_one_row_per_notch();
    test_wheel_keeps_selection_visible_and_bounded();
    test_wheel_over_scrollbar_scrolls_once();
    test_wheel_outside_or_sideways_is_ignored();
    TEST_CHECK(test_font.ref == 1);
    return 0;
}
