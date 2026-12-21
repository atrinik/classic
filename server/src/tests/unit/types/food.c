/*
 * Atrinik server magical food tests.
 *
 * Copyright 2026 The Atrinik Project
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 */

#include <global.h>
#include <server_main.h>
#include <object_methods.h>
#include <check.h>
#include <checkstd.h>
#include <check_utils.h>
#include <arch.h>
#include <attack.h>
#include <food.h>
#include <object.h>
#include <player.h>

static object *find_effect(object *pl, const char *title) {
    for (object *tmp = pl->inv; tmp != NULL; tmp = tmp->below) {
        if (tmp->type != FORCE || tmp->name == NULL || strcmp(tmp->name, FOOD_EFFECT_NAME) != 0) {
            continue;
        }

        if (title == NULL ? tmp->title == NULL
                          : tmp->title != NULL && strcmp(tmp->title, title) == 0) {
            return tmp;
        }
    }

    return NULL;
}

static int count_effects(object *pl) {
    int count = 0;
    for (object *tmp = pl->inv; tmp != NULL; tmp = tmp->below) {
        if (tmp->type == FORCE && tmp->name != NULL && strcmp(tmp->name, FOOD_EFFECT_NAME) == 0) {
            count++;
        }
    }

    return count;
}

static object *give_food(object *pl, const char *arch, const char *title) {
    object *food = arch_get(arch);
    ck_assert_ptr_nonnull(food);
    if (title != NULL) {
        FREE_AND_COPY_HASH(food->title, title);
    }

    return food;
}

static object *insert_food(object *pl, object *food) {
    food = object_insert_into(food, pl, INS_NO_MERGE);
    ck_assert_ptr_nonnull(food);
    return food;
}

static object *find_condition(object *pl, const char *arch) {
    return object_find_arch(pl, arch_find(arch));
}

START_TEST(test_magic_limit_grows_with_difficulty) {
    ck_assert_int_eq(food_magic_limit(1), 1);
    ck_assert_int_eq(food_magic_limit(24), 1);
    ck_assert_int_eq(food_magic_limit(25), 2);
    ck_assert_int_eq(food_magic_limit(49), 2);
    ck_assert_int_eq(food_magic_limit(50), 3);
    ck_assert_int_eq(food_magic_limit(MAXLEVEL), FOOD_MAGIC_MAX);
}
END_TEST

START_TEST(test_duration_scales_with_level_magic_and_curse) {
    object *food = arch_get("food_generic");

    ck_assert_int_eq(food_effect_seconds(food), FOOD_EFFECT_BASE_SECONDS);

    food->level = 10;
    food->magic = 2;
    ck_assert_int_eq(food_effect_seconds(food), 120);

    food->magic = -2;
    SET_FLAG(food, FLAG_CURSED);
    ck_assert_int_eq(food_effect_seconds(food), 240);

    object_destroy(food);
}
END_TEST

START_TEST(test_full_stomach_does_not_block_eating) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    pl->stats.food = 999;

    object *food = give_food(pl, "food_generic", NULL);
    food->nrof = 2;
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    ck_assert_uint_eq(food->nrof, 1);
    ck_assert_int_eq(count_effects(pl), 0);
}
END_TEST

START_TEST(test_enchanted_food_buffs_the_eater) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->stats.Str = 1;
    food->protection[ATNR_FIRE] = 20;
    food->attack[ATNR_FIRE] = 10;
    food->stats.exp = 1;
    food->magic = 2;
    food->level = 10;
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);

    object *effect = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(effect);
    ck_assert(QUERY_FLAG(effect, FLAG_APPLIED));
    ck_assert(QUERY_FLAG(effect, FLAG_IS_USED_UP));
    ck_assert_int_eq(effect->stats.Str, 3);
    ck_assert_int_eq(effect->protection[ATNR_FIRE], 30);
    ck_assert_int_eq(effect->attack[ATNR_FIRE], 20);
    ck_assert_int_eq(effect->stats.exp, 2);
    ck_assert_int_eq(effect->stats.food, 120);
}
END_TEST

START_TEST(test_same_food_refreshes_instead_of_stacking) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->stats.Dex = 1;
    food->nrof = 2;
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    object *first = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(first);
    first->stats.food = 1;

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(count_effects(pl), 1);

    object *second = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(second);
    ck_assert_int_eq(second->stats.food, FOOD_EFFECT_BASE_SECONDS);
    ck_assert_int_eq(second->stats.Dex, 1);
}
END_TEST

START_TEST(test_different_food_effects_stack) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *might = give_food(pl, "food_generic", "of might");
    might->stats.Str = 1;
    might = insert_food(pl, might);
    object *agility = give_food(pl, "food_generic", "of agility");
    agility->stats.Dex = 1;
    agility = insert_food(pl, agility);

    ck_assert_int_eq(object_apply(might, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(object_apply(agility, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(count_effects(pl), 2);
}
END_TEST

START_TEST(test_cursed_food_reverses_and_deepens_effects) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->stats.Str = 1;
    food->protection[ATNR_FIRE] = 20;
    food->attack[ATNR_FIRE] = 10;
    food->magic = -2;
    SET_FLAG(food, FLAG_CURSED);
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);

    object *effect = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->stats.Str, -4);
    ck_assert_int_eq(effect->protection[ATNR_FIRE], -50);
    ck_assert_int_eq(effect->attack[ATNR_FIRE], 0);
    ck_assert_int_eq(effect->stats.food, 180);
}
END_TEST

START_TEST(test_damned_food_is_worse_than_cursed) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->stats.Str = 1;
    food->magic = -3;
    SET_FLAG(food, FLAG_DAMNED);
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);

    object *effect = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->stats.Str, -6);
}
END_TEST

START_TEST(test_alcohol_confuses_without_a_buff) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *booze = give_food(pl, "booze_generic", NULL);
    booze->attack[ATNR_CONFUSION] = 20;
    booze = insert_food(pl, booze);

    ck_assert_int_eq(object_apply(booze, pl, 0), OBJECT_METHOD_OK);
    object *confusion = find_condition(pl, "confusion");
    ck_assert_ptr_nonnull(confusion);
    ck_assert_int_eq(confusion->stats.food, 10);
    ck_assert_int_eq(count_effects(pl), 0);
}
END_TEST

START_TEST(test_status_food_afflicts_the_eater) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->attack[ATNR_BLIND] = 10;
    food->attack[ATNR_SLOW] = 10;
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    ck_assert_ptr_nonnull(find_condition(pl, "blindness"));
    ck_assert_ptr_nonnull(find_condition(pl, "slowness"));
    ck_assert_int_eq(count_effects(pl), 0);
}
END_TEST

START_TEST(test_poison_attack_buffs_good_food_and_poisons_with_bad) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *venom = give_food(pl, "food_generic", "of venom");
    venom->attack[ATNR_POISON] = 10;
    venom = insert_food(pl, venom);
    ck_assert_int_eq(object_apply(venom, pl, 0), OBJECT_METHOD_OK);
    ck_assert_ptr_null(find_condition(pl, "poisoning"));
    object *effect = find_effect(pl, "of venom");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->attack[ATNR_POISON], 10);

    object *rotten = give_food(pl, "food_generic", "of poison");
    rotten->attack[ATNR_POISON] = 10;
    SET_FLAG(rotten, FLAG_CURSED);
    rotten = insert_food(pl, rotten);
    ck_assert_int_eq(object_apply(rotten, pl, 0), OBJECT_METHOD_OK);
    ck_assert_ptr_nonnull(find_condition(pl, "poisoning"));
}
END_TEST

START_TEST(test_purifying_drink_cures_and_wards) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    attack_perform_confusion(pl);
    attack_perform_blind(pl, pl, 5);
    attack_perform_slow(pl);
    ck_assert_ptr_nonnull(find_condition(pl, "confusion"));
    ck_assert_ptr_nonnull(find_condition(pl, "blindness"));
    ck_assert_ptr_nonnull(find_condition(pl, "slowness"));

    object *water = give_food(pl, "drink_generic", "of purity");
    water->protection[ATNR_CONFUSION] = 25;
    water->protection[ATNR_BLIND] = 25;
    water->protection[ATNR_SLOW] = 25;
    water = insert_food(pl, water);

    ck_assert_int_eq(object_apply(water, pl, 0), OBJECT_METHOD_OK);

    /* Cure confusion lets the confusion expire on its next pulse. */
    object *confusion = find_condition(pl, "confusion");
    ck_assert(confusion == NULL || confusion->stats.food <= 1);
    ck_assert_ptr_null(find_condition(pl, "blindness"));
    ck_assert_ptr_null(find_condition(pl, "slowness"));

    object *effect = find_effect(pl, "of purity");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->protection[ATNR_CONFUSION], 25);
    ck_assert_int_eq(effect->protection[ATNR_BLIND], 25);
    ck_assert_int_eq(effect->protection[ATNR_SLOW], 25);
}
END_TEST

START_TEST(test_cursed_purifying_drink_does_not_cure) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    attack_perform_slow(pl);

    object *water = give_food(pl, "drink_generic", "of purity");
    water->protection[ATNR_SLOW] = 25;
    SET_FLAG(water, FLAG_CURSED);
    water = insert_food(pl, water);

    ck_assert_int_eq(object_apply(water, pl, 0), OBJECT_METHOD_OK);
    ck_assert_ptr_nonnull(find_condition(pl, "slowness"));

    object *effect = find_effect(pl, "of purity");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->protection[ATNR_SLOW], -50);
}
END_TEST

START_TEST(test_generated_food_rolls_within_level_limits) {
    static const int difficulties[] = {1, 24, 30, 60, MAXLEVEL};

    for (size_t d = 0; d < arraysize(difficulties); d++) {
        int difficulty = difficulties[d];
        int limit = food_magic_limit(difficulty);

        for (int i = 0; i < 2000; i++) {
            object *food = arch_get("food_generic");
            object *ret = NULL;
            object_process_treasure(food, &ret, difficulty, NULL, 0);
            ck_assert_ptr_eq(ret, food);

            bool cursed = QUERY_FLAG(food, FLAG_CURSED);
            bool damned = QUERY_FLAG(food, FLAG_DAMNED);
            ck_assert(!(cursed && damned));
            ck_assert_int_le(food->magic, limit);
            ck_assert_int_ge(food->magic, -limit);

            if (cursed || damned) {
                ck_assert_int_lt(food->magic, 0);
                ck_assert_ptr_nonnull(food->title);
            }

            if (damned) {
                ck_assert_int_ge(difficulty, FOOD_DAMNED_MIN_DIFFICULTY);
                ck_assert_int_eq(food->magic, -limit);
            }

            if (food->title != NULL || cursed || damned) {
                ck_assert_int_ge(food->level, 1);
                ck_assert_int_le(food->level, MAXLEVEL);
            } else {
                ck_assert_int_eq(food->level, 0);
            }

            object_destroy(food);
        }
    }
}
END_TEST

START_TEST(test_only_good_generation_never_curses_food) {
    for (int i = 0; i < 2000; i++) {
        object *food = arch_get("food_generic");
        object *ret = NULL;
        object_process_treasure(food, &ret, MAXLEVEL, NULL, GT_ONLY_GOOD);

        ck_assert(!QUERY_FLAG(food, FLAG_CURSED));
        ck_assert(!QUERY_FLAG(food, FLAG_DAMNED));
        ck_assert_int_ge(food->magic, 0);

        object_destroy(food);
    }
}
END_TEST

START_TEST(test_duration_is_capped) {
    object *food = arch_get("food_generic");
    food->level = MAXLEVEL;
    food->magic = -FOOD_MAGIC_MAX;
    SET_FLAG(food, FLAG_DAMNED);

    ck_assert_int_eq(food_effect_seconds(food), FOOD_EFFECT_MAX_SECONDS);

    object_destroy(food);
}
END_TEST

START_TEST(test_max_hp_bonus_is_flat) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);
    living_update(pl);
    int32_t maxhp = pl->stats.maxhp;
    int16_t maxsp = pl->stats.maxsp;

    object *food = give_food(pl, "food_generic", "of vigour");
    food->stats.maxhp = 10;
    food->stats.maxsp = 5;
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(pl->stats.maxhp, maxhp + 10);
    ck_assert_int_eq(pl->stats.maxsp, maxsp + 5);
}
END_TEST

START_TEST(test_good_food_does_not_wash_away_curse) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *cursed = give_food(pl, "food_generic", "of might");
    cursed->stats.Str = 1;
    SET_FLAG(cursed, FLAG_CURSED);
    cursed = insert_food(pl, cursed);
    object *good = give_food(pl, "food_generic", "of might");
    good->stats.Str = 1;
    good = insert_food(pl, good);

    ck_assert_int_eq(object_apply(cursed, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(object_apply(good, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(count_effects(pl), 2);
}
END_TEST

START_TEST(test_stronger_earlier_meal_is_kept) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *strong = give_food(pl, "food_generic", "of might");
    strong->stats.Str = 1;
    strong->magic = 3;
    strong = insert_food(pl, strong);
    object *weak = give_food(pl, "food_generic", "of might");
    weak->stats.Str = 1;
    weak = insert_food(pl, weak);

    ck_assert_int_eq(object_apply(strong, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(object_apply(weak, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(count_effects(pl), 1);

    object *effect = find_effect(pl, "of might");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->stats.Str, 4);
    ck_assert_int_eq(effect->stats.food, 105);
}
END_TEST

START_TEST(test_untitled_food_is_keyed_by_archetype) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", NULL);
    food->stats.Str = 1;
    food = insert_food(pl, food);
    object *drink = give_food(pl, "drink_generic", NULL);
    drink->stats.Dex = 1;
    drink = insert_food(pl, drink);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(object_apply(drink, pl, 0), OBJECT_METHOD_OK);
    ck_assert_ptr_nonnull(find_effect(pl, "food_generic"));
    ck_assert_ptr_nonnull(find_effect(pl, "drink_generic"));
}
END_TEST

START_TEST(test_paralysis_and_drain_afflict_the_eater) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->attack[ATNR_PARALYZE] = 10;
    food->attack[ATNR_DRAIN] = 25;
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);
    ck_assert(QUERY_FLAG(pl, FLAG_PARALYZED));
    ck_assert_ptr_nonnull(find_condition(pl, "depletion"));
}
END_TEST

START_TEST(test_combat_and_sight_buffs) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->stats.wc = 2;
    food->stats.dam = 1;
    food->stats.ac = 3;
    food->magic = 1;
    SET_FLAG(food, FLAG_SEE_INVISIBLE);
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);

    object *effect = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->stats.wc, 3);
    ck_assert_int_eq(effect->stats.dam, 2);
    ck_assert_int_eq(effect->stats.ac, 4);
    ck_assert(QUERY_FLAG(effect, FLAG_SEE_INVISIBLE));
    ck_assert(QUERY_FLAG(pl, FLAG_SEE_INVISIBLE));
}
END_TEST

START_TEST(test_cursed_food_grants_no_sight) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *food = give_food(pl, "food_generic", "of testing");
    food->stats.wc = 2;
    SET_FLAG(food, FLAG_SEE_INVISIBLE);
    SET_FLAG(food, FLAG_CURSED);
    food = insert_food(pl, food);

    ck_assert_int_eq(object_apply(food, pl, 0), OBJECT_METHOD_OK);

    object *effect = find_effect(pl, "of testing");
    ck_assert_ptr_nonnull(effect);
    ck_assert_int_eq(effect->stats.wc, -4);
    ck_assert(!QUERY_FLAG(effect, FLAG_SEE_INVISIBLE));
}
END_TEST

START_TEST(test_food_restores_and_rotten_food_drains) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    pl->stats.hp = 1;
    pl->stats.sp = 0;
    object *good = give_food(pl, "food_generic", "of testing");
    good->stats.hp = 2;
    good->stats.sp = 2;
    good = insert_food(pl, good);
    ck_assert_int_eq(object_apply(good, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_ge(pl->stats.hp, MIN(3, pl->stats.maxhp));
    ck_assert_int_eq(pl->stats.sp, MIN(2, pl->stats.maxsp));

    pl->stats.hp = pl->stats.maxhp;
    pl->stats.sp = pl->stats.maxsp;
    object *rotten = give_food(pl, "food_generic", "of poison");
    rotten->stats.hp = 1;
    rotten->stats.sp = 1;
    SET_FLAG(rotten, FLAG_CURSED);
    rotten = insert_food(pl, rotten);
    ck_assert_int_eq(object_apply(rotten, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(pl->stats.hp, pl->stats.maxhp - 2);
    ck_assert_int_eq(pl->stats.sp, MAX(0, pl->stats.maxsp - 2));
}
END_TEST

START_TEST(test_purifying_drink_cures_poison) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *hitter = arch_get("kobold");
    attack_perform_poison(pl, hitter, 2);
    ck_assert_ptr_nonnull(find_condition(pl, "poisoning"));

    object *water = give_food(pl, "drink_generic", "of purity");
    water->protection[ATNR_POISON] = 25;
    water = insert_food(pl, water);

    ck_assert_int_eq(object_apply(water, pl, 0), OBJECT_METHOD_OK);
    ck_assert_ptr_null(find_condition(pl, "poisoning"));
    object_destroy(hitter);
}
END_TEST

START_TEST(test_cursed_drinks_only_confuse) {
    for (int i = 0; i < 2000; i++) {
        object *drink = arch_get("drink_generic");
        object *ret = NULL;
        object_process_treasure(drink, &ret, MAXLEVEL, NULL, 0);

        for (int atnr = 0; atnr < NROFATTACKS; atnr++) {
            if (atnr != ATNR_CONFUSION) {
                ck_assert_int_eq(drink->attack[atnr], 0);
            }
        }

        object_destroy(drink);
    }
}
END_TEST

START_TEST(test_cursed_food_does_not_replace_damned_effect) {
    mapstruct *map;
    object *pl;

    check_setup_env_pl(&map, &pl);

    object *damned = give_food(pl, "food_generic", "of poison");
    damned->stats.Str = 1;
    SET_FLAG(damned, FLAG_DAMNED);
    damned = insert_food(pl, damned);
    object *cursed = give_food(pl, "food_generic", "of poison");
    cursed->stats.Str = 1;
    SET_FLAG(cursed, FLAG_CURSED);
    cursed = insert_food(pl, cursed);

    ck_assert_int_eq(object_apply(damned, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(object_apply(cursed, pl, 0), OBJECT_METHOD_OK);
    ck_assert_int_eq(count_effects(pl), 2);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("food");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_magic_limit_grows_with_difficulty);
    tcase_add_test(tc_core, test_duration_scales_with_level_magic_and_curse);
    tcase_add_test(tc_core, test_full_stomach_does_not_block_eating);
    tcase_add_test(tc_core, test_enchanted_food_buffs_the_eater);
    tcase_add_test(tc_core, test_same_food_refreshes_instead_of_stacking);
    tcase_add_test(tc_core, test_different_food_effects_stack);
    tcase_add_test(tc_core, test_cursed_food_reverses_and_deepens_effects);
    tcase_add_test(tc_core, test_damned_food_is_worse_than_cursed);
    tcase_add_test(tc_core, test_alcohol_confuses_without_a_buff);
    tcase_add_test(tc_core, test_status_food_afflicts_the_eater);
    tcase_add_test(tc_core, test_poison_attack_buffs_good_food_and_poisons_with_bad);
    tcase_add_test(tc_core, test_purifying_drink_cures_and_wards);
    tcase_add_test(tc_core, test_cursed_purifying_drink_does_not_cure);
    tcase_add_test(tc_core, test_generated_food_rolls_within_level_limits);
    tcase_add_test(tc_core, test_only_good_generation_never_curses_food);
    tcase_add_test(tc_core, test_duration_is_capped);
    tcase_add_test(tc_core, test_max_hp_bonus_is_flat);
    tcase_add_test(tc_core, test_good_food_does_not_wash_away_curse);
    tcase_add_test(tc_core, test_stronger_earlier_meal_is_kept);
    tcase_add_test(tc_core, test_untitled_food_is_keyed_by_archetype);
    tcase_add_test(tc_core, test_paralysis_and_drain_afflict_the_eater);
    tcase_add_test(tc_core, test_combat_and_sight_buffs);
    tcase_add_test(tc_core, test_cursed_food_grants_no_sight);
    tcase_add_test(tc_core, test_food_restores_and_rotten_food_drains);
    tcase_add_test(tc_core, test_purifying_drink_cures_poison);
    tcase_add_test(tc_core, test_cursed_drinks_only_confuse);
    tcase_add_test(tc_core, test_cursed_food_does_not_replace_damned_effect);

    return s;
}

void check_types_food(void) {
    check_run_suite(suite(), __FILE__);
}
