/*************************************************************************
 * Atrinik server duplicator quantity-update regression tests.
 ************************************************************************/

#include <global.h>
#include <object_methods.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <arch.h>
#include <object.h>
#include <player.h>

static object *insert_spawn_point(mapstruct *map, int squares) {
    object *spawn = arch_get("spawn_point");
    spawn->x = 10;
    spawn->y = 10;
    spawn->last_heal = squares;
    spawn->last_grace = 0;
    object *monster = arch_get("kobold");
    monster->type = SPAWN_POINT_MOB;
    spawn = object_insert_map(spawn, map, NULL, 0);
    object_insert_into(monster, spawn, 0);
    return spawn;
}

static void block_square(mapstruct *map, int x, int y) {
    object *wall = arch_get("blocked");
    wall->x = x;
    wall->y = y;
    object_insert_map(wall, map, NULL, 0);
}

START_TEST(test_monster_appears_on_the_spawn_point) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    object *spawn = insert_spawn_point(map, 9);

    OBJECT_METHODS(SPAWN_POINT)->process_func(spawn);
    ck_assert_ptr_nonnull(spawn->enemy);
    ck_assert_int_eq(spawn->enemy->x, 10);
    ck_assert_int_eq(spawn->enemy->y, 10);
}
END_TEST

START_TEST(test_monster_appears_no_further_away_than_allowed) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    block_square(map, 10, 10);

    object *spawn = insert_spawn_point(map, 1);
    OBJECT_METHODS(SPAWN_POINT)->process_func(spawn);
    ck_assert_ptr_null(spawn->enemy);

    spawn->last_heal = 9;
    OBJECT_METHODS(SPAWN_POINT)->process_func(spawn);
    ck_assert_ptr_nonnull(spawn->enemy);
    ck_assert_int_le(abs(spawn->enemy->x - 10), 1);
    ck_assert_int_le(abs(spawn->enemy->y - 10), 1);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("spawn_point");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_monster_appears_on_the_spawn_point);
    tcase_add_test(tc_core, test_monster_appears_no_further_away_than_allowed);

    return s;
}

void check_types_spawn_point(void) {
    check_run_suite(suite(), __FILE__);
}
