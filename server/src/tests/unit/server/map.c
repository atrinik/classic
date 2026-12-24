/*************************************************************************
 *           Atrinik, a Multiplayer Online Role Playing Game             *
 *                                                                       *
 *   Copyright 2026 The Atrinik Project                                  *
 *                                                                       *
 * This program is free software; you can redistribute it and/or modify  *
 * it under the terms of the GNU General Public License as published by  *
 * the Free Software Foundation; either version 2 of the License, or     *
 * (at your option) any later version.                                   *
 ************************************************************************/

#include <global.h>

#include <arch.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <map.h>
#include <object.h>
#include <object_methods.h>

/** The square in the middle of the walled-in area. */
#define MIDDLE 4
/** Indexes of squares next to the middle one, in freearr_x and freearr_y. */
#define DOOR_SPOT 3
#define OPEN_SPOT 7

static object *insert(const char *archname, mapstruct *map, int x, int y) {
    object *op = arch_get(archname);
    ck_assert_ptr_nonnull(op);
    op->x = x;
    op->y = y;
    op = object_insert_map(op, map, NULL, INS_NO_MERGE | INS_NO_WALK_ON);
    ck_assert_ptr_nonnull(op);
    return op;
}

/** A map where the squares around the middle one are a closed door and walls,
 * except possibly for one open square. */
static mapstruct *walled_map(bool open_spot) {
    mapstruct *map = get_empty_map(9, 9);
    for (int i = 1; i <= SIZEOFFREE1; i++) {
        if (open_spot && i == OPEN_SPOT) {
            continue;
        }
        insert(i == DOOR_SPOT ? "door_bar1" : "blocked",
               map,
               MIDDLE + freearr_x[i],
               MIDDLE + freearr_y[i]);
    }
    ck_assert(GET_MAP_FLAGS(map, MIDDLE + freearr_x[DOOR_SPOT], MIDDLE + freearr_y[DOOR_SPOT]) &
              P_DOOR_CLOSED);
    return map;
}

START_TEST(test_closed_door_blocks_without_an_object) {
    mapstruct *map = walled_map(true);
    archetype_t *at = arch_find("kobold");
    ck_assert_ptr_nonnull(at);
    int x = MIDDLE + freearr_x[DOOR_SPOT];
    int y = MIDDLE + freearr_y[DOOR_SPOT];

    ck_assert_int_ne(blocked(NULL, map, x, y, TERRAIN_ALL) & P_DOOR_CLOSED, 0);
    ck_assert_int_ne(arch_blocked(at, NULL, map, x, y) & P_DOOR_CLOSED, 0);
    ck_assert_int_ne(arch_blocked(NULL, NULL, map, x, y) & P_DOOR_CLOSED, 0);

    /* An open door is no obstacle. */
    object *door = GET_MAP_OB_LAYER(map, x, y, LAYER_WALL, 0);
    ck_assert_ptr_nonnull(door);
    CLEAR_FLAG(door, FLAG_DOOR_CLOSED);
    object_update(door, UP_OBJ_ALL);
    ck_assert_int_eq(blocked(NULL, map, x, y, TERRAIN_ALL), 0);
}
END_TEST

START_TEST(test_closed_door_depends_on_who_opens_it) {
    mapstruct *map = walled_map(true);
    int x = MIDDLE + freearr_x[DOOR_SPOT];
    int y = MIDDLE + freearr_y[DOOR_SPOT];
    object *kobold = insert("kobold", map, MIDDLE, MIDDLE);

    kobold->behavior |= BEHAVIOR_OPEN_DOORS;
    ck_assert_int_eq(blocked(kobold, map, x, y, TERRAIN_ALL), 0);
    kobold->behavior &= ~BEHAVIOR_OPEN_DOORS;
    ck_assert_int_ne(blocked(kobold, map, x, y, TERRAIN_ALL) & P_DOOR_CLOSED, 0);
}
END_TEST

START_TEST(test_free_spot_beside_a_closed_door) {
    archetype_t *at = arch_find("kobold");
    ck_assert_ptr_nonnull(at);

    mapstruct *map = walled_map(true);
    ck_assert_int_eq(map_free_spot(map, MIDDLE, MIDDLE, 1, SIZEOFFREE1, at, NULL), OPEN_SPOT);

    map = walled_map(false);
    ck_assert_int_eq(map_free_spot(map, MIDDLE, MIDDLE, 1, SIZEOFFREE1, at, NULL), -1);
}
END_TEST

START_TEST(test_exit_to_a_taken_square_beside_a_closed_door) {
    mapstruct *destination = walled_map(true);
    FREE_AND_COPY_HASH(destination->path, "/taken-landing");
    insert("kobold", destination, MIDDLE, MIDDLE);

    mapstruct *map = get_empty_map(9, 9);
    FREE_AND_COPY_HASH(map->path, "/taken-landing-source");
    object *exit = insert("exit", map, 1, 1);
    FREE_AND_COPY_HASH(EXIT_PATH(exit), "/taken-landing");
    EXIT_X(exit) = MIDDLE;
    EXIT_Y(exit) = MIDDLE;
    object *traveller = insert("kobold", map, 1, 1);

    ck_assert(object_enter_map(traveller, exit, NULL, 0, 0, false));
    ck_assert_ptr_eq(traveller->map, destination);
    ck_assert_int_eq(traveller->x, MIDDLE + freearr_x[OPEN_SPOT]);
    ck_assert_int_eq(traveller->y, MIDDLE + freearr_y[OPEN_SPOT]);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("map");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_closed_door_blocks_without_an_object);
    tcase_add_test(tc_core, test_closed_door_depends_on_who_opens_it);
    tcase_add_test(tc_core, test_free_spot_beside_a_closed_door);
    tcase_add_test(tc_core, test_exit_to_a_taken_square_beside_a_closed_door);

    return s;
}

void check_server_map(void) {
    check_run_suite(suite(), __FILE__);
}
