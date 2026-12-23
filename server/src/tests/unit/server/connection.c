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
#include <object_methods.h>
#include <plugin.h>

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
static void
check_members(const mapstruct *map, int connected, object *const *expected, size_t count) {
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

/** Take an object off its map and put it on another one. */
static void move_to_map(object *op, mapstruct *map) {
    object_remove(op, 0);
    ck_assert_ptr_eq(object_insert_map(op, map, NULL, INS_NO_MERGE | INS_NO_WALK_ON), op);
}

START_TEST(test_destroy_on_another_map_unlinks) {
    mapstruct *map = get_empty_map(8, 8);
    mapstruct *elsewhere = get_empty_map(8, 8);
    object *first = linked_object(map, 0, 5);
    object *second = linked_object(map, 1, 5);

    /* The connection stays the one of the map it was made on. */
    move_to_map(second, elsewhere);
    check_members(map, 5, (object *const[]){second, first}, 2);

    destroy(second);
    check_members(map, 5, (object *const[]){first}, 1);
}
END_TEST

START_TEST(test_destroy_in_an_inventory_unlinks) {
    mapstruct *map = get_empty_map(8, 8);
    object *first = linked_object(map, 0, 5);
    object *second = linked_object(map, 1, 5);
    object *holder = linked_object(map, 2, 6);

    object_remove(second, 0);
    second = object_insert_into(second, holder, INS_NO_MERGE);
    ck_assert_ptr_null(second->map);
    destroy(holder);
    check_members(map, 5, (object *const[]){first}, 1);
    check_members(map, 6, NULL, 0);
}
END_TEST

START_TEST(test_add_on_another_map_leaves_the_first) {
    mapstruct *map = get_empty_map(8, 8);
    mapstruct *elsewhere = get_empty_map(8, 8);
    object *op = linked_object(map, 0, 5);
    move_to_map(op, elsewhere);
    connection_object_add(op, elsewhere, 6);
    check_members(map, 5, NULL, 0);
    check_members(elsewhere, 6, (object *const[]){op}, 1);
}
END_TEST

START_TEST(test_map_teardown_unlinks_an_object_that_left) {
    mapstruct *map = get_empty_map(8, 8);
    mapstruct *elsewhere = get_empty_map(8, 8);
    object *moved = linked_object(map, 0, 5);
    object *held = linked_object(map, 1, 5);
    move_to_map(moved, elsewhere);
    object_remove(held, 0);

    delete_map(map);
    ck_assert(!QUERY_FLAG(moved, FLAG_IS_LINKED));
    ck_assert(!QUERY_FLAG(held, FLAG_IS_LINKED));
    connection_object_add(moved, elsewhere, 6);
    check_members(elsewhere, 6, (object *const[]){moved}, 1);
    destroy(moved);
    check_members(elsewhere, 6, NULL, 0);
    object_destroy(held);
}
END_TEST

/** What the first triggered object does to the connection. */
typedef enum trigger_action {
    ACTION_NONE,
    ACTION_DESTROY_SELF,
    ACTION_DESTROY_NEXT,
    ACTION_RELINK_SELF,
    ACTION_RELINK_NEXT,
    ACTION_RELINK_BOTH_BACK,
    ACTION_PICK_UP_NEXT,
    ACTION_DESTROY_CAUSE,
    ACTION_DELETE_MAP,
    ACTION_REMOVE_CAUSE_DELETE_MAP,
    ACTION_PRESS_THEN_DESTROY_CAUSE,
    ACTION_SCRIPT_DESTROYS_SELF,
    ACTION_SCRIPT_DESTROYS_CAUSE,
} trigger_action_t;

static struct {
    trigger_action_t action;
    object *self;
    object *next;
    object *cause;
    object *holder;
    mapstruct *map;
    object *seen[16];
    size_t seen_num;
} trigger;

/** Record the object, and let the first one do its worst. */
static int record_trigger(object *op, object *cause, int state) {
    ck_assert_uint_lt(trigger.seen_num, 16);
    trigger.seen[trigger.seen_num++] = op;
    if (op != trigger.self) {
        return OBJECT_METHOD_OK;
    }
    switch (trigger.action) {
        case ACTION_NONE:
            break;
        case ACTION_DESTROY_SELF:
            destroy(op);
            break;
        case ACTION_DESTROY_NEXT:
            destroy(trigger.next);
            break;
        case ACTION_RELINK_SELF:
            connection_object_add(op, trigger.map, 6);
            break;
        case ACTION_RELINK_NEXT:
            connection_object_add(trigger.next, trigger.map, 6);
            break;
        case ACTION_RELINK_BOTH_BACK:
            connection_object_add(op, trigger.map, 5);
            connection_object_add(trigger.next, trigger.map, 5);
            break;
        case ACTION_PICK_UP_NEXT:
            object_remove(trigger.next, 0);
            object_insert_into(trigger.next, trigger.holder, INS_NO_MERGE);
            break;
        case ACTION_DESTROY_CAUSE:
            destroy(trigger.cause);
            break;
        case ACTION_DELETE_MAP:
            delete_map(trigger.map);
            break;
        case ACTION_REMOVE_CAUSE_DELETE_MAP:
            object_remove(trigger.cause, 0);
            delete_map(trigger.map);
            /* A new map in the same place, with a neighbour to go on to. */
            mapstruct *reused = get_empty_map(8, 8);
            ck_assert_ptr_eq(reused, trigger.map);
            FREE_AND_COPY_HASH(reused->tile_path[0], "/tests/connection-tile");
            break;
        case ACTION_PRESS_THEN_DESTROY_CAUSE:
            destroy(trigger.cause);
            break;
        case ACTION_SCRIPT_DESTROYS_SELF:
        case ACTION_SCRIPT_DESTROYS_CAUSE:
            /* Done by the script, before the object is triggered. */
            break;
    }
    return OBJECT_METHOD_OK;
}

static int record_trigger_button(object *op, object *cause, int state) {
    if (trigger.action == ACTION_PRESS_THEN_DESTROY_CAUSE) {
        /* Pressed, so that the button goes on to trigger the connection. */
        op->value = 1;
        return OBJECT_METHOD_OK;
    }
    return record_trigger(op, cause, state);
}

/** Have a script handle the trigger event of an object. */
static void add_trigger_script(object *op, const char *mode) {
    object *event = object_get();
    event->type = EVENT_OBJECT;
    event->sub_type = EVENT_TRIGGER;
    FREE_AND_COPY_HASH(event->name, "Python");
    FREE_AND_COPY_HASH(event->race, "events/python_unit_connection.py");
    FREE_AND_COPY_HASH(event->slaying, mode);
    object_insert_into(event, op, INS_NO_MERGE);
}

/**
 * Trigger connection 5, whose objects are, in walking order, self, next, last
 * and cause, while connection 6 of the same map holds the holder.
 */
static void run_trigger(trigger_action_t action, bool button, const char *expected) {
    object_methods_t *methods = OBJECT_METHODS(TYPE_HANDLE);
    object_methods_t saved = *methods;
    methods->trigger_func = record_trigger;
    methods->trigger_button_func = record_trigger_button;

    mapstruct *map = get_empty_map(8, 8);
    object *holder = linked_object(map, 0, 6);
    object *cause = linked_object(map, 1, 5);
    object *last = linked_object(map, 2, 5);
    object *next = linked_object(map, 3, 5);
    object *self = linked_object(map, 4, 5);
    object *all[] = {self, next, last, cause, holder};
    for (size_t i = 0; i < arraysize(all); i++) {
        all[i]->type = TYPE_HANDLE;
    }
    memset(&trigger, 0, sizeof(trigger));
    trigger.action = action;
    trigger.self = self;
    trigger.next = next;
    trigger.cause = cause;
    trigger.holder = holder;
    trigger.map = map;
    if (action == ACTION_REMOVE_CAUSE_DELETE_MAP) {
        mapstruct *neighbour = get_empty_map(8, 8);
        FREE_AND_COPY_HASH(neighbour->path, "/tests/connection-tile");
        linked_object(neighbour, 0, 5)->type = TYPE_HANDLE;
        cause->path_repelled = 1;
    } else if (action == ACTION_PRESS_THEN_DESTROY_CAUSE) {
        SET_FLAG(cause, FLAG_CONNECT_RESET);
    }
    if (action == ACTION_SCRIPT_DESTROYS_SELF || action == ACTION_SCRIPT_DESTROYS_CAUSE) {
        const char *mode =
            action == ACTION_SCRIPT_DESTROYS_SELF ? "destroy_member" : "destroy_cause";
        FREE_AND_COPY_HASH(map->path, "/python/connection-fixture");
        init_plugins();
        add_trigger_script(cause, mode);
        add_trigger_script(self, mode);
    }

    if (button) {
        connection_trigger_button(cause, 1);
    } else {
        connection_trigger(cause, 1);
    }

    /* One letter for each triggered object: s, n, l, c or h. */
    char seen[17] = "";
    for (size_t i = 0; i < trigger.seen_num; i++) {
        char letter = '?';
        for (size_t j = 0; j < arraysize(all); j++) {
            if (trigger.seen[i] == all[j]) {
                letter = "snlch"[j];
            }
        }
        seen[i] = letter;
    }
    *methods = saved;
    ck_assert_str_eq(seen, expected);
    if (action == ACTION_REMOVE_CAUSE_DELETE_MAP) {
        ck_assert(!QUERY_FLAG(cause, FLAG_IS_LINKED));
        ck_assert_ptr_null(cause->connection);
    }
}

START_TEST(test_trigger_script_may_destroy) {
    run_trigger(_i == 0 ? ACTION_SCRIPT_DESTROYS_SELF : ACTION_SCRIPT_DESTROYS_CAUSE,
                false,
                _i == 0 ? "nlc" : "");
}
END_TEST

START_TEST(test_pressed_button_survives_its_own_destruction) {
    run_trigger(ACTION_PRESS_THEN_DESTROY_CAUSE, true, "s");
    ck_assert(OBJECT_FREE(trigger.cause));
    /* Its freed storage must not have been reset. */
    ck_assert_int_eq(trigger.cause->value, 1);
}
END_TEST

START_TEST(test_trigger_reaches_the_neighbouring_map) {
    object_methods_t *methods = OBJECT_METHODS(TYPE_HANDLE);
    object_methods_t saved = *methods;
    methods->trigger_func = record_trigger;
    mapstruct *map = get_empty_map(8, 8);
    mapstruct *neighbour = get_empty_map(8, 8);
    FREE_AND_COPY_HASH(neighbour->path, "/tests/connection-neighbour");
    FREE_AND_COPY_HASH(map->tile_path[2], "/tests/connection-neighbour");
    object *far = linked_object(neighbour, 1, 5);
    object *near = linked_object(map, 1, 5);
    object *cause = linked_object(map, 2, 5);
    far->type = near->type = TYPE_HANDLE;
    cause->path_repelled = 1 << 2;

    memset(&trigger, 0, sizeof(trigger));
    trigger.cause = cause;
    /* The second time the object that started it goes before its map is left. */
    trigger.action = _i == 0 ? ACTION_NONE : ACTION_DESTROY_CAUSE;
    trigger.self = near;
    connection_trigger(cause, 1);
    *methods = saved;

    ck_assert_uint_eq(trigger.seen_num, _i == 0 ? 2 : 1);
    ck_assert_ptr_eq(trigger.seen[0], near);
    if (_i == 0) {
        ck_assert_ptr_eq(trigger.seen[1], far);
    }
}
END_TEST

static const struct {
    trigger_action_t action;
    const char *expected;
} trigger_cases[] = {
    {ACTION_NONE, "snlc"},
    {ACTION_DESTROY_SELF, "snlc"},
    {ACTION_DESTROY_NEXT, "slc"},
    {ACTION_RELINK_SELF, "snlc"},
    {ACTION_RELINK_NEXT, "slc"},
    {ACTION_RELINK_BOTH_BACK, "snlc"},
    {ACTION_PICK_UP_NEXT, "slc"},
    {ACTION_DESTROY_CAUSE, "s"},
    {ACTION_DELETE_MAP, "s"},
    {ACTION_REMOVE_CAUSE_DELETE_MAP, "s"},
};

START_TEST(test_trigger_survives_its_callbacks) {
    run_trigger(trigger_cases[_i].action, false, trigger_cases[_i].expected);
}
END_TEST

START_TEST(test_trigger_button_survives_its_callbacks) {
    run_trigger(trigger_cases[_i].action, true, trigger_cases[_i].expected);
}
END_TEST

/** The switch that starts a trigger must not touch what the trigger destroyed. */
START_TEST(test_handle_survives_its_own_destruction) {
    mapstruct *map = get_empty_map(8, 8);
    object *applier = linked_object(map, 0, 6);
    object *handle = arch_get("handle_lever");
    ck_assert_ptr_nonnull(handle);
    handle->x = 1;
    handle = object_insert_map(handle, map, NULL, INS_NO_MERGE | INS_NO_WALK_ON);
    ck_assert_ptr_nonnull(handle);
    handle->stats.exp = 2;
    connection_object_add(handle, map, 5);
    object *self = linked_object(map, 2, 5);
    self->type = GATE;

    object_methods_t *methods = OBJECT_METHODS(GATE);
    object_methods_t saved = *methods;
    methods->trigger_func = record_trigger;
    memset(&trigger, 0, sizeof(trigger));
    trigger.action = ACTION_DESTROY_CAUSE;
    trigger.self = self;
    trigger.cause = handle;
    ck_assert_int_eq(object_apply(handle, applier, 0), OBJECT_METHOD_OK);
    *methods = saved;

    ck_assert_uint_eq(trigger.seen_num, 1);
    /* Its freed storage must not have been set to run. */
    ck_assert(OBJECT_FREE(handle));
    for (const object *op = active_objects; op != NULL; op = op->active_next) {
        ck_assert_ptr_ne(op, handle);
    }
    ck_assert(DBL_EQUAL(handle->speed, 0.0));
}
END_TEST

START_TEST(test_detector_survives_its_own_destruction) {
    mapstruct *map = get_empty_map(8, 8);
    object *victim = linked_object(map, 0, 6);
    object *detector = linked_object(map, 1, 5);
    detector->type = DETECTOR;
    detector->last_heal = 1;
    object *self = linked_object(map, 2, 5);
    self->type = GATE;

    object_methods_t *methods = OBJECT_METHODS(GATE);
    object_methods_t saved = *methods;
    methods->trigger_func = record_trigger;
    memset(&trigger, 0, sizeof(trigger));
    trigger.action = ACTION_DESTROY_CAUSE;
    trigger.self = self;
    /* First what was detected goes, then the detector itself. */
    trigger.cause = _i == 0 ? victim : detector;
    ck_assert_int_eq(object_move_on(detector, victim, NULL, 1), OBJECT_METHOD_OK);
    *methods = saved;

    ck_assert_uint_eq(trigger.seen_num, 1);
    ck_assert(OBJECT_FREE(trigger.cause));
    ck_assert(!OBJECT_FREE(_i == 0 ? detector : victim));
}
END_TEST

START_TEST(test_copy_is_not_in_the_connection) {
    mapstruct *map = get_empty_map(8, 8);
    object *op = linked_object(map, 0, 5);
    object *copy = object_get();
    object_copy(copy, op, false);
    ck_assert_ptr_null(copy->connection);
    object_destroy(copy);
    check_members(map, 5, (object *const[]){op}, 1);

    /* Overwriting a connected object must not hide its link. */
    object_copy(op, &op->arch->clone, false);
    CLEAR_FLAG(op, FLAG_REMOVED);
    ck_assert(!QUERY_FLAG(op, FLAG_IS_LINKED));
    destroy(op);
    check_members(map, 5, NULL, 0);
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
    tcase_add_test(tc_core, test_destroy_on_another_map_unlinks);
    tcase_add_test(tc_core, test_destroy_in_an_inventory_unlinks);
    tcase_add_test(tc_core, test_add_on_another_map_leaves_the_first);
    tcase_add_test(tc_core, test_map_teardown_unlinks_an_object_that_left);
    tcase_add_loop_test(tc_core, test_trigger_script_may_destroy, 0, 2);
    tcase_add_test(tc_core, test_pressed_button_survives_its_own_destruction);
    tcase_add_loop_test(tc_core, test_trigger_reaches_the_neighbouring_map, 0, 2);
    tcase_add_test(tc_core, test_copy_is_not_in_the_connection);
    tcase_add_test(tc_core, test_handle_survives_its_own_destruction);
    tcase_add_loop_test(tc_core, test_detector_survives_its_own_destruction, 0, 2);
    tcase_add_loop_test(tc_core, test_trigger_survives_its_callbacks, 0, arraysize(trigger_cases));
    tcase_add_loop_test(tc_core,
                        test_trigger_button_survives_its_callbacks,
                        0,
                        arraysize(trigger_cases));
    return s;
}

void check_server_connection(void) {
    check_run_suite(suite(), __FILE__);
}
