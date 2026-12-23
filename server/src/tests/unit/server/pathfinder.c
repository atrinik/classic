/*************************************************************************
 * Atrinik server pathfinding adapter tests.
 ************************************************************************/

#include <global.h>
#include <server_main.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <toolkit/clioptions.h>
#include <arch.h>
#include <object.h>
#include <pathfinder.h>
#include <waypoint.h>

static path_node_t *path_last(path_node_t *path) {
    while (path != NULL && path->next != NULL) {
        path = path->next;
    }
    return path;
}

START_TEST(test_exact_search_returns_owned_route_and_metrics) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t result = path_search(pl, map, 1, 1, map, 8, 1, &options, NULL);

    ck_assert_int_eq(result.status, PATH_STATUS_FOUND);
    ck_assert_ptr_nonnull(result.path);
    ck_assert_int_eq(result.path->x, 1);
    ck_assert_int_eq(result.path->y, 1);
    path_node_t *last = path_last(result.path);
    ck_assert_ptr_nonnull(last);
    ck_assert_int_eq(last->x, 7);
    ck_assert_int_eq(last->y, 1);
    ck_assert_uint_gt(result.generated, 1);
    ck_assert_uint_gt(result.examined_transitions, 0);
    ck_assert_uint_gt(result.total_cost, 0);

    path_result_free(&result);
    ck_assert_ptr_null(result.path);
}
END_TEST

START_TEST(test_waypoint_retains_explicit_partial_path_and_best_effort_failures) {
    mapstruct *map;
    object *npc;
    check_setup_env_pl(&map, &npc);
    FREE_AND_COPY_HASH(map->path, "/unit/pathfinder");
    object *waypoint = arch_get("waypoint");
    ck_assert_ptr_nonnull(waypoint);
    waypoint = object_insert_into(waypoint, npc, 0);
    ck_assert_ptr_nonnull(waypoint);
    waypoint->stats.hp = 20;
    waypoint->stats.sp = 20;
    waypoint->stats.Int = 7;
    waypoint->stats.Str = 4;
    waypoint->stats.dam = 9;
    SET_FLAG(waypoint, FLAG_NO_ATTACK);
    char *errmsg = NULL;
    ck_assert_msg(clioptions_load_str("pathfinder_max_nodes = 8", &errmsg),
                  "%s",
                  errmsg != NULL ? errmsg : "");
    free(errmsg);

    waypoint_compute_path(waypoint);

    ck_assert_ptr_nonnull(waypoint->msg);
    ck_assert_uint_gt(strlen(waypoint->msg), 0);
    ck_assert_int_eq(waypoint->stats.Int, 7);
    ck_assert_int_eq(waypoint->stats.Str, 4);
    ck_assert_int_eq(waypoint->stats.dam, 9);
    errmsg = NULL;
    ck_assert_msg(clioptions_load_str("pathfinder_max_nodes = 10000", &errmsg),
                  "%s",
                  errmsg != NULL ? errmsg : "");
    free(errmsg);
}
END_TEST

static void check_waypoint_abandons_stuck_cross_map_best_effort_target(bool cross_depth) {
    mapstruct *source;
    object *npc;
    check_setup_env_pl(&source, &npc);
    FREE_AND_COPY_HASH(source->path, "/unit/waypoint-source");

    mapstruct *destination = get_empty_map(24, 24);
    FREE_AND_COPY_HASH(destination->path, "/unit/waypoint-destination");
    int source_tile = cross_depth ? TILED_UP : TILED_EAST;
    int destination_tile = cross_depth ? TILED_DOWN : TILED_WEST;
    source->tile_map[source_tile] = destination;
    destination->tile_map[destination_tile] = source;

    object *waypoint = arch_get("waypoint");
    ck_assert_ptr_nonnull(waypoint);
    waypoint = object_insert_into(waypoint, npc, 0);
    ck_assert_ptr_nonnull(waypoint);
    FREE_AND_COPY_HASH(waypoint->name, "home");
    FREE_AND_ADD_REF_HASH(waypoint->slaying, destination->path);
    waypoint->stats.hp = 8;
    waypoint->stats.sp = 9;
    waypoint->stats.Int = 11;
    waypoint->stats.Str = 5;
    SET_FLAG(waypoint, FLAG_CURSED);
    SET_FLAG(waypoint, FLAG_NO_ATTACK);
    SET_FLAG(waypoint, FLAG_WP_PATH_REQUESTED);

    path_node_t local_step = {
        .map = source,
        .x = npc->x + 1,
        .y = npc->y,
    };
    waypoint->msg = path_encode(&local_step);
    waypoint->attacked_by_distance = strlen(waypoint->msg);

    rv_vector rv;
    ck_assert(get_rangevector_from_mapcoords(source,
                                             npc->x,
                                             npc->y,
                                             destination,
                                             waypoint->stats.hp,
                                             waypoint->stats.sp,
                                             &rv,
                                             RV_RECURSIVE_SEARCH | RV_DIAGONAL_DISTANCE));
    ck_assert_int_eq(rv.distance_z != 0, cross_depth);
    waypoint->stats.dam = 1;

    waypoint_move(waypoint, npc);

    ck_assert_ptr_eq(waypoint->slaying, source->path);
    ck_assert_int_eq(waypoint->stats.hp, npc->x);
    ck_assert_int_eq(waypoint->stats.sp, npc->y);
    ck_assert_int_eq(waypoint->stats.Int, 12);

    CLEAR_FLAG(waypoint, FLAG_WP_PATH_REQUESTED);
    waypoint_move(waypoint, npc);
    ck_assert(!QUERY_FLAG(waypoint, FLAG_CURSED));
}

START_TEST(test_waypoint_abandons_stuck_cross_depth_best_effort_target) {
    check_waypoint_abandons_stuck_cross_map_best_effort_target(true);
}
END_TEST

START_TEST(test_waypoint_abandons_stuck_cross_map_best_effort_target) {
    check_waypoint_abandons_stuck_cross_map_best_effort_target(false);
}
END_TEST

START_TEST(test_budget_partial_is_explicit_and_exact_search_stays_empty) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);

    path_search_options_t options;
    path_search_options_init(&options);
    options.max_generated = 2;
    path_result_t exact = path_search(pl, map, 1, 1, map, 20, 20, &options, NULL);
    ck_assert_int_eq(exact.status, PATH_STATUS_LIMIT_REACHED);
    ck_assert_ptr_null(exact.path);
    ck_assert_uint_eq(exact.generated, 2);

    options.return_partial = true;
    path_result_t partial = path_search(pl, map, 1, 1, map, 20, 20, &options, NULL);
    ck_assert_int_eq(partial.status, PATH_STATUS_PARTIAL);
    ck_assert_ptr_nonnull(partial.path);
    ck_assert_uint_eq(partial.generated, 2);

    path_result_free(&exact);
    path_result_free(&partial);
}
END_TEST

START_TEST(test_no_path_is_distinct_from_budget_exhaustion) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    for (int direction = 1; direction <= SIZEOFFREE1; direction++) {
        int x = 12 + freearr_x[direction];
        int y = 12 + freearr_y[direction];
        SET_MAP_FLAGS(map, x, y, P_NO_PASS);
    }

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t result = path_search(pl, map, 12, 12, map, 20, 20, &options, NULL);
    ck_assert_int_eq(result.status, PATH_STATUS_NO_PATH);
    ck_assert_ptr_null(result.path);
    ck_assert_uint_eq(result.generated, 1);
    path_result_free(&result);
}
END_TEST

START_TEST(test_tiled_border_uses_alternate_open_crossing) {
    mapstruct *source;
    object *pl;
    check_setup_env_pl(&source, &pl);
    mapstruct *destination = get_empty_map(24, 24);
    source->tile_map[TILED_EAST] = destination;
    destination->tile_map[TILED_WEST] = source;

    for (int y = 0; y < 23; y++) {
        SET_MAP_FLAGS(source, 23, y, P_NO_PASS);
        SET_MAP_FLAGS(destination, 0, y, P_NO_PASS);
    }

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t result = path_search(pl, source, 2, 2, destination, 8, 23, &options, NULL);
    ck_assert_int_eq(result.status, PATH_STATUS_FOUND);
    ck_assert_ptr_nonnull(result.path);
    bool crossed = false;
    for (path_node_t *node = result.path; node != NULL; node = node->next) {
        if (node->map == destination) {
            crossed = true;
            ck_assert_int_eq(node->y, 23);
            break;
        }
    }
    ck_assert(crossed);
    path_result_free(&result);
}
END_TEST

START_TEST(test_resident_tiled_crossings_spend_no_map_load_budget) {
    mapstruct *source;
    object *pl;
    check_setup_env_pl(&source, &pl);
    mapstruct *destination = get_empty_map(24, 24);
    source->tile_map[TILED_EAST] = destination;
    destination->tile_map[TILED_WEST] = source;

    path_search_options_t options;
    path_search_options_init(&options);
    ck_assert_uint_eq(options.max_map_loads, 2);
    options.max_map_loads = 1;
    path_result_t result = path_search(pl, source, 2, 2, destination, 8, 8, &options, NULL);
    ck_assert_int_eq(result.status, PATH_STATUS_FOUND);
    ck_assert_uint_eq(result.map_loads, 0);
    path_result_free(&result);
}
END_TEST

START_TEST(test_non_resident_tiled_maps_respect_map_load_budget) {
    mapstruct *source;
    object *pl;
    check_setup_env_pl(&source, &pl);
    mapstruct *unloaded = get_empty_map(24, 24);
    source->tile_map[TILED_EAST] = unloaded;
    unloaded->tile_map[TILED_WEST] = source;
    unloaded->in_memory = MAP_SWAPPED;

    /* The goal lies on the non-resident eastern neighbour. Its load fails here
     * (no tile path), so an unlimited search retries the synchronous load from
     * every border cell; a bounded search attempts it exactly once. */
    path_search_options_t options;
    path_search_options_init(&options);
    options.max_map_loads = 0;
    path_result_t unlimited = path_search(pl, source, 2, 12, unloaded, 4, 12, &options, NULL);
    ck_assert_int_ne(unlimited.status, PATH_STATUS_FOUND);
    ck_assert_uint_gt(unlimited.map_loads, 1);

    options.max_map_loads = 1;
    path_result_t bounded = path_search(pl, source, 2, 12, unloaded, 4, 12, &options, NULL);
    ck_assert_int_ne(bounded.status, PATH_STATUS_FOUND);
    ck_assert_uint_eq(bounded.map_loads, 1);
    ck_assert_uint_le(bounded.generated, unlimited.generated);

    path_result_free(&unlimited);
    path_result_free(&bounded);
    unloaded->in_memory = MAP_IN_MEMORY;
}
END_TEST

static int count_resident_maps(void) {
    int count = 0;
    mapstruct *map;
    DL_FOREACH(first_map, map) {
        if (map->in_memory == MAP_IN_MEMORY) {
            count++;
        }
    }
    return count;
}

static mapstruct *load_test_map(const char *path) {
    mapstruct *map = ready_map_name(path, NULL, 0);
    ck_assert_msg(map != NULL, "could not load %s", path);
    return map;
}

static object *insert_test_monster(mapstruct *map, int x, int y) {
    object *monster = arch_get("orc_outlaw");
    ck_assert_ptr_nonnull(monster);
    monster->x = x;
    monster->y = y;
    monster = object_insert_map(monster, map, NULL, INS_NO_MERGE | INS_NO_WALK_ON);
    ck_assert_ptr_nonnull(monster);
    return monster;
}

/* Fort Ghzal, where production searches loaded up to about 200 maps each. */
START_TEST(test_distance_measurement_loads_no_extra_maps) {
    static const char *const goals[] = {
        "/shattered_islands/world_5_67",
        "/shattered_islands/world_4_66",
        "/shattered_islands/world_7_68",
    };
    mapstruct *source = load_test_map("/shattered_islands/world_5_66");
    mapstruct *goal = load_test_map(goals[_i]);
    object *monster = insert_test_monster(source, 6, 10);

    path_search_options_t options;
    path_search_options_init(&options);
    options.return_partial = true;
    int before = count_resident_maps();
    path_result_t result = path_search(monster, source, 6, 10, goal, 2, 2, &options, NULL);
    int loaded = count_resident_maps() - before;

    ck_assert_ptr_nonnull(result.path);
    ck_assert_uint_le(result.map_loads, options.max_map_loads);
    /* Relating the start to the goal may load the maps around the start; the
     * search itself adds only its budget. */
    ck_assert_msg(loaded <= TILED_NUM + (int)options.max_map_loads, "loaded %d maps", loaded);
    path_result_free(&result);
}
END_TEST

/* An exit that leads nowhere can never load a map, so it must not use up the
 * budget that every later search needs to make progress. */
START_TEST(test_exits_without_destination_spend_no_map_load_budget) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    object *monster = insert_test_monster(map, 10, 10);
    monster->behavior |= BEHAVIOR_EXITS;

    /* Keep the search away from the map's edges, which also spend budget. */
    for (int i = 7; i <= 13; i++) {
        SET_MAP_FLAGS(map, i, 7, P_NO_PASS);
        SET_MAP_FLAGS(map, i, 13, P_NO_PASS);
        SET_MAP_FLAGS(map, 7, i, P_NO_PASS);
        SET_MAP_FLAGS(map, 13, i, P_NO_PASS);
    }
    for (int x = 9; x <= 11; x += 2) {
        object *exit = arch_get("ladder_up");
        ck_assert_ptr_nonnull(exit);
        FREE_AND_CLEAR_HASH(EXIT_PATH(exit));
        exit->sub_type = 0;
        exit->x = x;
        exit->y = 10;
        ck_assert_ptr_nonnull(
            object_insert_map(exit, map, NULL, INS_NO_MERGE | INS_NO_WALK_ON));
        ck_assert(GET_MAP_FLAGS(map, x, 10) & P_IS_EXIT);
    }

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t result = path_search(monster, map, 10, 10, map, 20, 20, &options, NULL);
    ck_assert_int_eq(result.status, PATH_STATUS_NO_PATH);
    ck_assert_uint_gt(result.generated, 2);
    ck_assert_uint_eq(result.map_loads, 0);
    path_result_free(&result);
}
END_TEST

/* A budget-limited search may return part of a route, or none beyond its start
 * until later searches have loaded more maps. Following the parts and searching
 * again must still reach a target several maps away. */
START_TEST(test_repeated_partial_routes_reach_distant_target) {
    static const char *const goals[] = {
        "/shattered_islands/world_3_66",
        "/shattered_islands/world_7_66",
        "/shattered_islands/world_3_64",
        "/shattered_islands/world_5_68",
    };
    mapstruct *map = load_test_map("/shattered_islands/world_5_66");
    mapstruct *goal = load_test_map(goals[_i]);
    object *monster = insert_test_monster(map, 6, 10);
    int x = 6;
    int y = 10;

    bool found = false;
    int searches = 0;
    while (!found && searches < 30) {
        path_search_options_t options;
        path_search_options_init(&options);
        options.return_partial = true;
        path_result_t result = path_search(monster, map, x, y, goal, 12, 12, &options, NULL);
        path_node_t *last = path_last(result.path);
        ck_assert_msg(last != NULL, "search %d has no route", searches);
        found = result.status == PATH_STATUS_FOUND;
        map = last->map;
        x = last->x;
        y = last->y;
        path_result_free(&result);
        searches++;
    }
    ck_assert_msg(found, "not reached after %d searches", searches);
}
END_TEST

START_TEST(test_click_to_move_search_is_view_bounded) {
    path_search_options_t click;
    path_search_options_init_click(&click);
    ck_assert_uint_eq(click.max_generated, (size_t)MAP_CLIENT_X * MAP_CLIENT_Y * 4U);
    ck_assert_uint_eq(click.max_map_loads, 1);

    char *errmsg = NULL;
    ck_assert_msg(clioptions_load_str("pathfinder_max_nodes = 8", &errmsg),
                  "%s", errmsg != NULL ? errmsg : "");
    path_search_options_init_click(&click);
    ck_assert_uint_eq(click.max_generated, 8);
    ck_assert_msg(clioptions_load_str("pathfinder_max_nodes = 0", &errmsg),
                  "%s", errmsg != NULL ? errmsg : "");
    path_search_options_init_click(&click);
    ck_assert_uint_eq(click.max_generated, (size_t)MAP_CLIENT_X * MAP_CLIENT_Y * 4U);
    ck_assert_msg(clioptions_load_str("pathfinder_max_nodes = 10000", &errmsg),
                  "%s", errmsg != NULL ? errmsg : "");

    /* An unreachable click target in open terrain stops at the cap. */
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    for (int direction = 1; direction <= SIZEOFFREE1; direction++) {
        SET_MAP_FLAGS(map, 20 + freearr_x[direction], 20 + freearr_y[direction], P_NO_PASS);
    }
    path_search_options_init_click(&click);
    path_result_t result = path_search(pl, map, 1, 1, map, 20, 20, &click, NULL);
    ck_assert_int_ne(result.status, PATH_STATUS_FOUND);
    ck_assert_uint_le(result.generated, click.max_generated);
    path_result_free(&result);
}
END_TEST

START_TEST(test_results_remain_isolated_across_searches) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t first = path_search(pl, map, 1, 1, map, 8, 1, &options, NULL);
    ck_assert_int_eq(first.status, PATH_STATUS_FOUND);
    path_node_t *first_last = path_last(first.path);
    ck_assert_ptr_nonnull(first_last);
    ck_assert_int_eq(first_last->x, 7);

    path_result_t second = path_search(pl, map, 2, 2, map, 2, 9, &options, NULL);
    ck_assert_int_eq(second.status, PATH_STATUS_FOUND);
    ck_assert_int_eq(first_last->x, 7);
    ck_assert_int_eq(first_last->y, 1);

    path_result_free(&second);
    path_result_free(&first);
}
END_TEST

START_TEST(test_weighted_terrain_is_avoided) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    SET_MAP_MOVE_FLAGS(map, 4, 1, UINT16_MAX);

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t result = path_search(pl, map, 1, 1, map, 8, 1, &options, NULL);

    ck_assert_int_eq(result.status, PATH_STATUS_FOUND);
    for (path_node_t *node = result.path; node != NULL; node = node->next) {
        ck_assert(!(node->x == 4 && node->y == 1));
    }
    ck_assert_uint_lt(result.total_cost, UINT16_MAX);
    path_result_free(&result);
}
END_TEST

START_TEST(test_representative_barrier_search_stays_bounded) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    for (int y = 0; y < 23; y++) {
        SET_MAP_FLAGS(map, 12, y, P_NO_PASS);
    }

    path_search_options_t options;
    path_search_options_init(&options);
    path_result_t result = path_search(pl, map, 1, 1, map, 22, 22, &options, NULL);

    ck_assert_int_eq(result.status, PATH_STATUS_FOUND);
    ck_assert_ptr_nonnull(result.path);
    ck_assert_uint_lt(result.generated, 24U * 24U);
    ck_assert_uint_gt(result.examined_transitions, result.generated);
    path_result_free(&result);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("pathfinder");
    TCase *tc_core = tcase_create("Core");
    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_exact_search_returns_owned_route_and_metrics);
    tcase_add_test(tc_core, test_budget_partial_is_explicit_and_exact_search_stays_empty);
    tcase_add_test(tc_core, test_waypoint_retains_explicit_partial_path_and_best_effort_failures);
    tcase_add_test(tc_core, test_waypoint_abandons_stuck_cross_depth_best_effort_target);
    tcase_add_test(tc_core, test_waypoint_abandons_stuck_cross_map_best_effort_target);
    tcase_add_test(tc_core, test_no_path_is_distinct_from_budget_exhaustion);
    tcase_add_test(tc_core, test_tiled_border_uses_alternate_open_crossing);
    tcase_add_test(tc_core, test_resident_tiled_crossings_spend_no_map_load_budget);
    tcase_add_test(tc_core, test_non_resident_tiled_maps_respect_map_load_budget);
    tcase_add_loop_test(tc_core, test_distance_measurement_loads_no_extra_maps, 0, 3);
    tcase_add_test(tc_core, test_exits_without_destination_spend_no_map_load_budget);
    tcase_add_loop_test(tc_core, test_repeated_partial_routes_reach_distant_target, 0, 4);
    tcase_add_test(tc_core, test_click_to_move_search_is_view_bounded);
    tcase_add_test(tc_core, test_results_remain_isolated_across_searches);
    tcase_add_test(tc_core, test_weighted_terrain_is_avoided);
    tcase_add_test(tc_core, test_representative_barrier_search_stays_bounded);
    return s;
}

void check_server_pathfinder(void) {
    check_run_suite(suite(), __FILE__);
}
