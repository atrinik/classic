/*************************************************************************
 * Atrinik server living-system regression tests.
 ************************************************************************/

#include <global.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <arch.h>
#include <attack.h>
#include <commands.h>
#include <disease.h>
#include <metrics.h>
#include <object.h>
#include <player.h>
#include <poisoning.h>
#include <server_main.h>

static void configure_speed_player(object *pl, int str, int dex, double speed) {
    set_attr_value(&pl->arch->clone.stats, STR, str);
    set_attr_value(&pl->arch->clone.stats, DEX, dex);
    pl->arch->clone.speed = speed;
}

static double player_speed_at_weight(object *pl, uint32_t carrying) {
    pl->carrying = carrying;
    living_update_player(pl);
    return pl->speed;
}

static object *insert_speed_disease(object *pl, int reduction_percent) {
    object *disease = arch_get("smallpox");

    for (int stat = 0; stat < NUM_STATS; stat++) {
        set_attr_value(&disease->stats, stat, 0);
    }
    disease->last_sp = reduction_percent;
    SET_FLAG(disease, FLAG_APPLIED);
    return object_insert_into(disease, pl, 0);
}

START_TEST(test_depletion_tooltip_lists_current_stats) {
    object *depletion = arch_get("depletion");
    set_attr_value(&depletion->stats, 0, -1);
    set_attr_value(&depletion->stats, 2, -3);

    char *tooltip = stringbuffer_finish(depletion_get_tooltip(depletion, NULL));
    ck_assert_ptr_nonnull(strstr(tooltip, "use the remove depletion spell"));
    ck_assert_ptr_null(strstr(tooltip, "restoration"));
    ck_assert_ptr_nonnull(strstr(tooltip, "or see a priest"));
    ck_assert_ptr_nonnull(strstr(tooltip, "Currently depleted: strength (1), constitution (3)."));

    free(tooltip);
    object_destroy(depletion);
}
END_TEST

START_TEST(test_player_encumbrance_curve_has_one_final_floor) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);

    const uint32_t threshold = weight_limit[13] * 65 / 100;
    double speeds[] = {
        player_speed_at_weight(pl, threshold - 1),
        player_speed_at_weight(pl, threshold),
        player_speed_at_weight(pl, threshold + 1),
        player_speed_at_weight(pl, weight_limit[13] - 1),
        player_speed_at_weight(pl, weight_limit[13]),
        player_speed_at_weight(pl, weight_limit[13] + 1),
    };

    ck_assert(fabs(speeds[0] - speeds[1]) < 0.000001);
    for (size_t i = 0; i < arraysize(speeds); i++) {
        ck_assert_double_ge(speeds[i], PLAYER_MIN_SPEED);
        if (i > 0) {
            ck_assert_double_le(speeds[i], speeds[i - 1]);
        }
    }
    ck_assert(fabs(speeds[3] - PLAYER_MIN_SPEED) < 0.000001);
    ck_assert(fabs(speeds[4] - PLAYER_MIN_SPEED) < 0.000001);
    ck_assert(fabs(speeds[5] - PLAYER_MIN_SPEED) < 0.000001);
}
END_TEST

START_TEST(test_player_speed_floor_follows_all_ordinary_modifiers) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);

    object *force = arch_get("force");
    force->stats.exp = -9;
    SET_FLAG(force, FLAG_APPLIED);
    force = object_insert_into(force, pl, 0);

    insert_speed_disease(pl, 10);

    object *poison = arch_get("poisoning");
    poison->stats.Str = -3;
    poison->stats.Dex = -3;
    SET_FLAG(poison, FLAG_APPLIED);
    poison = object_insert_into(poison, pl, 0);

    pl->carrying = weight_limit[13] * 65 / 100;
    living_update_player(pl);

    ck_assert(fabs(pl->speed - PLAYER_MIN_SPEED) < 0.000001);
    ck_assert_int_eq((int)ceil(1.0 / PLAYER_MIN_SPEED), 10);
    ck_assert_int_eq((int)(ceil(1.0 / PLAYER_MIN_SPEED) * MAX_TIME / 1000), 1250);
}
END_TEST

START_TEST(test_disease_reduction_precedes_player_floor) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);

    object *disease = insert_speed_disease(pl, 50);
    living_update_player(pl);
    ck_assert(fabs(pl->speed - 0.5) < 0.000001);

    disease->last_sp = 10;
    living_update_player(pl);
    ck_assert(fabs(pl->speed - PLAYER_MIN_SPEED) < 0.000001);

    disease->last_sp = 9;
    living_update_player(pl);
    ck_assert(fabs(pl->speed - PLAYER_MIN_SPEED) < 0.000001);
}
END_TEST

START_TEST(test_negative_force_reduction_precedes_player_floor) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);

    object *force = arch_get("force");
    force->stats.exp = -1;
    SET_FLAG(force, FLAG_APPLIED);
    force = object_insert_into(force, pl, 0);
    living_update_player(pl);
    ck_assert(fabs(pl->speed - 0.5) < 0.000001);

    force->stats.exp = -9;
    living_update_player(pl);
    ck_assert(fabs(pl->speed - PLAYER_MIN_SPEED) < 0.000001);

    force->stats.exp = -10;
    living_update_player(pl);
    ck_assert(fabs(pl->speed - PLAYER_MIN_SPEED) < 0.000001);
}
END_TEST

START_TEST(test_dexterity_loss_reduces_speed_before_encumbrance) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);
    living_update_player(pl);
    double base_speed = pl->speed;

    object *poison = arch_get("poisoning");
    poison->stats.Dex = -POISON_MAX_STAT_DEPLETION;
    SET_FLAG(poison, FLAG_APPLIED);
    poison = object_insert_into(poison, pl, 0);
    living_update_player(pl);

    ck_assert_int_eq(pl->stats.Dex, 10);
    ck_assert(fabs(pl->speed - (base_speed + speed_bonus[10] - speed_bonus[13])) < 0.000001);

    pl->carrying = weight_limit[pl->stats.Str] * 65 / 100 + 1;
    living_update_player(pl);
    ck_assert_double_lt(pl->speed, base_speed + speed_bonus[10] - speed_bonus[13]);
    ck_assert_double_ge(pl->speed, PLAYER_MIN_SPEED);
}
END_TEST

START_TEST(test_poison_encumbrance_regression_uses_recoverable_floor) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);

    pl->carrying = 100000;
    living_update_player(pl);
    ck_assert_double_gt(pl->speed, PLAYER_MIN_SPEED);

    object *poison = arch_get("poisoning");
    poison->stats.Str = -POISON_MAX_STAT_DEPLETION;
    poison->stats.Dex = -POISON_MAX_STAT_DEPLETION;
    SET_FLAG(poison, FLAG_APPLIED);
    poison = object_insert_into(poison, pl, 0);

    living_update_player(pl);
    ck_assert(fabs(pl->speed - PLAYER_MIN_SPEED) < 0.000001);

    /* A load at the pre-poison 65% boundary remains above the floor even at
     * the maximum ordinary poison depletion. */
    pl->carrying = weight_limit[13] * 65 / 100;
    living_update_player(pl);
    ck_assert_double_gt(pl->speed, PLAYER_MIN_SPEED);
}
END_TEST

START_TEST(test_paralysis_timing_remains_in_speed_credit) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);
    pl->carrying = weight_limit[13];
    living_update_player(pl);
    pl->speed_left = 0.0;

    /* Unprotected paralysis is capped at 50 ticks. */
    attack_peform_paralyze(pl, 100.0);
    double paralyzed_until = pl->speed_left;
    ck_assert(fabs(paralyzed_until - -(PLAYER_MIN_SPEED * 50.0)) < 0.000001);

    living_update_player(pl);
    ck_assert_double_eq(pl->speed_left, paralyzed_until);

    for (int tick = 0; tick < 49; tick++) {
        process_events();
    }
    ck_assert_double_lt(pl->speed_left, 0.0);
    ck_assert(QUERY_FLAG(pl, FLAG_PARALYZED));
    process_events();
    ck_assert_double_eq(pl->speed_left, 0.0);
    ck_assert(!QUERY_FLAG(pl, FLAG_PARALYZED));
}
END_TEST

START_TEST(test_administrative_freeze_keeps_requested_tick_duration) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);
    pl->carrying = weight_limit[13];
    living_update_player(pl);

    char params[MAX_BUF];
    snprintf(params, sizeof(params), "%s", pl->name);
    command_freeze(pl, "freeze", params);
    ck_assert(fabs(pl->speed_left - -(PLAYER_MIN_SPEED * 100.0)) < 0.000001);

    living_update_player(pl);
    for (int tick = 0; tick < 99; tick++) {
        process_events();
    }
    ck_assert_double_lt(pl->speed_left, 0.0);
    process_events();
    ck_assert_double_eq(pl->speed_left, 0.0);
}
END_TEST

START_TEST(test_long_administrative_freeze_does_not_gain_roundoff_tick) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_speed_player(pl, 13, 13, 1.0);
    pl->carrying = weight_limit[13];
    living_update_player(pl);

    char params[MAX_BUF];
    snprintf(params, sizeof(params), "%s 13146", pl->name);
    command_freeze(pl, "freeze", params);

    for (int tick = 0; tick < 13145; tick++) {
        process_events();
    }
    ck_assert_double_lt(pl->speed_left, 0.0);
    process_events();
    ck_assert_double_eq(pl->speed_left, 0.0);
}
END_TEST

START_TEST(test_non_player_speed_is_not_clamped) {
    object *poison = arch_get("poisoning");
    poison->speed = -0.015;

    object_update_speed(poison);

    ck_assert(fabs(poison->speed - -0.015) < 0.000001);
    object_destroy(poison);
}
END_TEST

START_TEST(test_monster_living_speed_is_not_player_clamped) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    FREE_AND_COPY_HASH(map->path, "/unit/slow-monster");

    object *monster = arch_get("kobold");
    monster->speed = 0.04;
    monster->x = pl->x + 1;
    monster->y = pl->y;
    monster = object_insert_map(monster, map, NULL, 0);

    living_update(monster);
    ck_assert(fabs(monster->speed - 0.08) < 0.000001);
    ck_assert_double_lt(monster->speed, PLAYER_MIN_SPEED);

    object_remove(monster, 0);
    object_destroy(monster);
}
END_TEST

/* Take off every armour piece the player wears, such as the dummy player's
 * starting armour, sandals and pants, so each test starts from bare slots. */
static void take_off_armour(object *pl) {
    for (object *tmp = pl->inv; tmp != NULL; tmp = tmp->below) {
        if (IS_ARMOR(tmp)) {
            CLEAR_FLAG(tmp, FLAG_APPLIED);
        }
    }

    living_update_player(pl);
}

static object *wear_magic_item(object *wearer, const char *archname, int8_t magic) {
    object *item = arch_get(archname);
    item->magic = magic;

    if (magic < 0) {
        SET_FLAG(item, FLAG_CURSED);
    }

    SET_FLAG(item, FLAG_APPLIED);
    return object_insert_into(item, wearer, 0);
}

START_TEST(test_armour_magic_counts_as_ac_without_base_ac) {
    static const struct {
        const char *archname;
        uint8_t type;
        int slot;
    } pieces[] = {
        {"cape", CLOAK, PLAYER_EQUIP_CLOAK},
        {"gloves", GLOVES, PLAYER_EQUIP_GAUNTLETS},
        {"sandals", BOOTS, PLAYER_EQUIP_BOOTS},
        {"girdle", GIRDLE, PLAYER_EQUIP_BELT},
        {"hat_feather", HELMET, PLAYER_EQUIP_HELM},
        {"pants_blue", PANTS, PLAYER_EQUIP_PANTS},
    };
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    take_off_armour(pl);
    int16_t expected_ac = pl->stats.ac;

    for (size_t i = 0; i < arraysize(pieces); i++) {
        object *piece = wear_magic_item(pl, pieces[i].archname, 2);
        ck_assert_msg(piece->type == pieces[i].type,
                      "%s has type %d",
                      pieces[i].archname,
                      piece->type);
        ck_assert_msg(piece->stats.ac == 0,
                      "%s has base AC %d",
                      pieces[i].archname,
                      piece->stats.ac);

        living_update_player(pl);
        ck_assert_ptr_eq(CONTR(pl)->equipment[pieces[i].slot], piece);
        expected_ac += 2;
        ck_assert_msg(pl->stats.ac == expected_ac,
                      "+2 %s: AC %d, expected %d",
                      pieces[i].archname,
                      pl->stats.ac,
                      expected_ac);
    }
}
END_TEST

START_TEST(test_armour_magic_still_adds_to_base_ac) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    take_off_armour(pl);
    int16_t base_ac = pl->stats.ac;

    object *helm = wear_magic_item(pl, "helm_iron", 3);
    ck_assert_int_gt(helm->stats.ac, 0);
    living_update_player(pl);
    ck_assert_ptr_eq(CONTR(pl)->equipment[PLAYER_EQUIP_HELM], helm);
    ck_assert_int_eq(pl->stats.ac, base_ac + helm->stats.ac + 3);
}
END_TEST

START_TEST(test_cursed_armour_magic_lowers_ac_without_base_ac) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    take_off_armour(pl);
    int16_t base_ac = pl->stats.ac;

    object *robe = wear_magic_item(pl, "robe", -2);
    ck_assert_int_eq(robe->stats.ac, 0);
    ck_assert(QUERY_FLAG(robe, FLAG_CURSED));
    living_update_player(pl);
    ck_assert_ptr_eq(CONTR(pl)->equipment[PLAYER_EQUIP_CLOAK], robe);
    ck_assert_int_eq(pl->stats.ac, base_ac - 2);
}
END_TEST

START_TEST(test_non_armour_magic_does_not_become_ac) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    /* A weapon's magic keeps improving only the stats it already has. */
    object *sword = wear_magic_item(pl, "sword", 0);
    ck_assert_int_eq(sword->stats.ac, 0);
    ck_assert_int_ne(sword->stats.wc, 0);
    living_update_player(pl);
    int16_t plain_ac = pl->stats.ac;
    int16_t plain_wc = pl->stats.wc;

    ck_assert_ptr_eq(CONTR(pl)->equipment[PLAYER_EQUIP_WEAPON], sword);

    sword->magic = 2;
    living_update_player(pl);
    ck_assert_int_eq(pl->stats.ac, plain_ac);
    ck_assert_int_eq(pl->stats.wc, plain_wc + 2);
}
END_TEST

START_TEST(test_monster_armour_magic_counts_as_ac_without_base_ac) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *monster = arch_get("kobold");
    SET_FLAG(monster, FLAG_USE_ARMOUR);
    monster->x = pl->x + 1;
    monster->y = pl->y;
    monster = object_insert_map(monster, map, NULL, 0);

    living_update(monster);
    int16_t base_ac = monster->stats.ac;

    object *cape = arch_get("cape");
    cape->magic = 3;
    cape = object_insert_into(cape, monster, 0);
    ck_assert_int_eq(cape->stats.ac, 0);

    living_update(monster);
    ck_assert(QUERY_FLAG(cape, FLAG_APPLIED));
    ck_assert_int_eq(monster->stats.ac, base_ac + 3);

    object_remove(monster, 0);
    object_destroy(monster);
}
END_TEST

START_TEST(test_depletion_force_is_applied_before_stat_updates) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    drain_specific_stat(pl, 0);

    object *depletion = object_find_arch(pl, arch_find("depletion"));
    ck_assert_ptr_nonnull(depletion);
    ck_assert(QUERY_FLAG(depletion, FLAG_APPLIED));
    ck_assert_int_eq(get_attr_value(&depletion->stats, 0), -1);
}
END_TEST

START_TEST(test_reduce_symptoms_ignores_non_progressive_symptoms) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    object *symptom = arch_get("symptom");
    symptom->value = 0;
    symptom->speed_left = 7.0;
    symptom = object_insert_into(symptom, pl, 0);

    ck_assert(!disease_reduce_symptoms(pl, 5));
    ck_assert_int_eq(symptom->value, 0);
    ck_assert_double_eq(symptom->speed_left, 7.0);
}
END_TEST

START_TEST(test_reduce_symptoms_reduces_and_reschedules_progressive_symptoms) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    object *symptom = arch_get("symptom");
    symptom->value = 30;
    symptom->speed_left = 7.0;
    symptom = object_insert_into(symptom, pl, 0);

    ck_assert(disease_reduce_symptoms(pl, 5));
    ck_assert_int_eq(symptom->value, 20);
    ck_assert_double_eq(symptom->speed_left, 0.0);
}
END_TEST

/* Enough player ticks for the removed digestion counter to have drained
 * food hundreds of times and for regeneration to run repeatedly. */
#define HUNGER_TEST_TICKS 20000

static void configure_regen_player(object *pl, int16_t food) {
    pl->stats.maxhp = 200;
    pl->stats.maxsp = 200;
    pl->stats.food = food;
    pl->last_eat = 0;
    CONTR(pl)->tgm = 0;
    CONTR(pl)->digestion = -10;
}

START_TEST(test_food_does_not_drain_over_many_ticks) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_regen_player(pl, 500);

    long saved_pticks = pticks;
    int hp_regenerated = 0, sp_regenerated = 0;
    for (int i = 0; i < HUNGER_TEST_TICKS; i++) {
        /* Keep both pools below maximum so every regeneration path runs. */
        pl->stats.hp = 1;
        pl->stats.sp = 0;
        pticks++;
        player_do_some_living(pl);
        hp_regenerated += pl->stats.hp > 1;
        sp_regenerated += pl->stats.sp > 0;
        ck_assert_int_eq(pl->stats.food, 500);
    }
    pticks = saved_pticks;

    ck_assert_int_gt(hp_regenerated, 0);
    ck_assert_int_gt(sp_regenerated, 0);
    ck_assert_ptr_eq(pl->map, map);
}
END_TEST

START_TEST(test_empty_stomach_keeps_hp_and_regeneration) {
    static const int16_t empty_values[] = {0, -1};

    for (size_t v = 0; v < arraysize(empty_values); v++) {
        mapstruct *map;
        object *pl;

        check_setup_env_pl(&map, &pl);
        configure_regen_player(pl, empty_values[v]);
        pl->stats.hp = 50;
        pl->stats.sp = 0;

        long saved_pticks = pticks;
        int16_t previous_hp = pl->stats.hp;
        for (int i = 0; i < HUNGER_TEST_TICKS; i++) {
            pticks++;
            player_do_some_living(pl);
            /* No starvation damage: hit points never decrease. */
            ck_assert_int_ge(pl->stats.hp, previous_hp);
            ck_assert_int_eq(pl->stats.food, empty_values[v]);
            previous_hp = pl->stats.hp;
        }
        pticks = saved_pticks;

        /* Regeneration was not stopped and the player was not killed. */
        ck_assert_int_eq(pl->stats.hp, pl->stats.maxhp);
        ck_assert_int_eq(pl->stats.sp, pl->stats.maxsp);
        ck_assert_ptr_null(player_get_killer(CONTR(pl)));
        ck_assert_ptr_eq(pl->map, map);
    }
}
END_TEST

static const char *find_trophy_msg(mapstruct *map, int x, int y) {
    for (object *tmp = GET_MAP_OB(map, x, y); tmp != NULL; tmp = tmp->above) {
        if (tmp->msg != NULL && strstr(tmp->msg, "This finger has been cut off") != NULL) {
            return tmp->msg;
        }
    }
    return NULL;
}

START_TEST(test_non_attack_hp_loss_kills_before_regeneration) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    configure_regen_player(pl, 0);
    /* A PvP-area defeat restores the player in place without loading a
     * savebed map, and leaves a trophy whose text names the killer. */
    map->map_flags |= MAP_FLAG_PVP;
    player_set_killer(CONTR(pl), "rotten apple");
    pl->stats.hp = 0;
    /* Enough pending regeneration to restore the player on this tick if
     * regeneration ran before the death check. */
    CONTR(pl)->gen_hp_remainder = UINT16_MAX;
    int x = pl->x, y = pl->y;

    uint64_t deaths = metrics_get(&CONTR(pl)->metrics, METRIC_CHARACTER_DEATHS);
    player_do_some_living(pl);

    ck_assert_uint_eq(metrics_get(&CONTR(pl)->metrics, METRIC_CHARACTER_DEATHS), deaths + 1);
    ck_assert_int_eq(pl->stats.hp, pl->stats.maxhp);
    const char *msg = find_trophy_msg(map, x, y);
    ck_assert_ptr_nonnull(msg);
    ck_assert_ptr_nonnull(strstr(msg, "by rotten apple."));
    ck_assert_ptr_null(strstr(msg, "starvation"));
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("living");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_depletion_tooltip_lists_current_stats);
    tcase_add_test(tc_core, test_depletion_force_is_applied_before_stat_updates);
    tcase_add_test(tc_core, test_reduce_symptoms_ignores_non_progressive_symptoms);
    tcase_add_test(tc_core, test_reduce_symptoms_reduces_and_reschedules_progressive_symptoms);
    tcase_add_test(tc_core, test_player_encumbrance_curve_has_one_final_floor);
    tcase_add_test(tc_core, test_player_speed_floor_follows_all_ordinary_modifiers);
    tcase_add_test(tc_core, test_disease_reduction_precedes_player_floor);
    tcase_add_test(tc_core, test_negative_force_reduction_precedes_player_floor);
    tcase_add_test(tc_core, test_dexterity_loss_reduces_speed_before_encumbrance);
    tcase_add_test(tc_core, test_poison_encumbrance_regression_uses_recoverable_floor);
    tcase_add_test(tc_core, test_paralysis_timing_remains_in_speed_credit);
    tcase_add_test(tc_core, test_administrative_freeze_keeps_requested_tick_duration);
    tcase_add_test(tc_core, test_non_player_speed_is_not_clamped);
    tcase_add_test(tc_core, test_monster_living_speed_is_not_player_clamped);
    tcase_add_test(tc_core, test_armour_magic_counts_as_ac_without_base_ac);
    tcase_add_test(tc_core, test_armour_magic_still_adds_to_base_ac);
    tcase_add_test(tc_core, test_cursed_armour_magic_lowers_ac_without_base_ac);
    tcase_add_test(tc_core, test_non_armour_magic_does_not_become_ac);
    tcase_add_test(tc_core, test_monster_armour_magic_counts_as_ac_without_base_ac);
    tcase_add_test(tc_core, test_food_does_not_drain_over_many_ticks);
    tcase_add_test(tc_core, test_empty_stomach_keeps_hp_and_regeneration);
    tcase_add_test(tc_core, test_non_attack_hp_loss_kills_before_regeneration);

    /* Keep all 13,146 real event ticks: shorter runs do not exercise the
     * accumulated roundoff regression. Atomic LLVM coverage counters make
     * this case exceed Check's default five-second per-test budget. */
    TCase *tc_long_freeze = tcase_create("Long freeze");
    tcase_set_timeout(tc_long_freeze, 30);
    tcase_add_unchecked_fixture(tc_long_freeze, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_long_freeze, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_long_freeze);
    tcase_add_test(tc_long_freeze, test_long_administrative_freeze_does_not_gain_roundoff_tick);

    return s;
}

void check_server_living(void) {
    check_run_suite(suite(), __FILE__);
}
