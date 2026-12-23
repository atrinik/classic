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
#include <connection.h>
#include <map.h>
#include <object.h>

static object *linked_object(mapstruct *map, int x, int connected) {
    object *op = arch_get("empty_archetype");
    ck_assert_ptr_nonnull(op);
    op->x = x;
    op->y = 0;
    op = object_insert_map(op, map, NULL, INS_NO_MERGE | INS_NO_WALK_ON);
    ck_assert_ptr_nonnull(op);
    connection_object_add(op, map, connected);
    return op;
}

static void destroy(object *op) {
    object_remove(op, 0);
    object_destroy(op);
}

/** Number of connections of a map. */
static size_t connection_count(const mapstruct *map) {
    size_t count = 0;
    for (const objectlink *ol = map->buttons; ol != NULL; ol = ol->next) {
        count++;
        ck_assert_uint_lt(count, 100);
    }
    return count;
}

/** Check that a connection holds exactly these objects, last added first. */
static void check_members(const mapstruct *map, int connected, object *const *expected,
                          size_t count) {
    const objectlink *ol = map->buttons;
    while (ol != NULL && ol->value != connected) {
        ol = ol->next;
    }
    ck_assert_ptr_nonnull(ol);
    const objectlink *member = ol->objlink.link;
    for (size_t i = 0; i < count; i++) {
        ck_assert_ptr_nonnull(member);
        ck_assert_ptr_eq(member->objlink.ob, expected[i]);
        ck_assert(QUERY_FLAG(expected[i], FLAG_IS_LINKED));
        ck_assert_int_eq(connection_object_get_value(expected[i]), connected);
        member = member->next;
    }
    ck_assert_ptr_null(member);
}

START_TEST(test_remove_keeps_the_other_objects_linked) {
    mapstruct *map = get_empty_map(8, 8);
    object *first = linked_object(map, 0, 5);
    object *second = linked_object(map, 1, 5);
    object *third = linked_object(map, 2, 5);
    object *other = linked_object(map, 3, 6);

    connection_object_remove(second);
    ck_assert(!QUERY_FLAG(second, FLAG_IS_LINKED));
    ck_assert_int_eq(connection_object_get_value(second), 0);
    check_members(map, 5, (object *const[]){third, first}, 2);

    /* Fresh links must not come from nodes that are still in use. */
    object *fourth = linked_object(map, 4, 5);
    object *fifth = linked_object(map, 5, 7);
    ck_assert_uint_eq(connection_count(map), 3);
    check_members(map, 5, (object *const[]){fourth, third, first}, 3);
    check_members(map, 6, (object *const[]){other}, 1);
    check_members(map, 7, (object *const[]){fifth}, 1);
}
END_TEST

START_TEST(test_destroy_every_object_of_a_connection) {
    mapstruct *map = get_empty_map(8, 8);
    object *first = linked_object(map, 0, 5);
    object *second = linked_object(map, 1, 5);
    destroy(first);
    destroy(second);
    ck_assert_uint_eq(connection_count(map), 1);
    check_members(map, 5, NULL, 0);

    object *third = linked_object(map, 2, 5);
    ck_assert_uint_eq(connection_count(map), 1);
    check_members(map, 5, (object *const[]){third}, 1);
}
END_TEST

START_TEST(test_add_again_moves_to_the_new_connection) {
    mapstruct *map = get_empty_map(8, 8);
    object *first = linked_object(map, 0, 5);
    object *second = linked_object(map, 1, 5);
    connection_object_add(first, map, 6);
    check_members(map, 5, (object *const[]){second}, 1);
    check_members(map, 6, (object *const[]){first}, 1);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("connection");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_remove_keeps_the_other_objects_linked);
    tcase_add_test(tc_core, test_destroy_every_object_of_a_connection);
    tcase_add_test(tc_core, test_add_again_moves_to_the_new_connection);
    return s;
}

void check_server_connection(void) {
    check_run_suite(suite(), __FILE__);
}
