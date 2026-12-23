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
#include <disease.h>
#include <exp.h>
#include <skills.h>
#include <toolkit/string.h>

static object *insert_disease(object *victim, const char *arch, int speed_left, int worsening) {
    object *disease = arch_get(arch);
    FREE_AND_COPY_HASH(disease->race, "*");
    disease->last_sp = speed_left;
    disease->stats.ac = worsening;
    disease->stats.food = -1;
    disease->magic = 0;
    return object_insert_into(disease, victim, 0);
}

static object *find_symptom(object *victim) {
    FOR_INV_PREPARE(victim, tmp) {
        if (tmp->type == SYMPTOM) {
            return tmp;
        }
    }
    FOR_INV_FINISH();
    return NULL;
}

START_TEST(test_worsening_disease_slows_more_and_more) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    living_update(pl);
    double healthy = pl->speed;

    /* The first run brings out the symptom, and later ones let it work. */
    object *disease = insert_disease(pl, "flu", 50, 0);
    OBJECT_METHODS(DISEASE)->process_func(disease);
    OBJECT_METHODS(DISEASE)->process_func(disease);
    object *symptom = find_symptom(pl);
    ck_assert_ptr_nonnull(symptom);
    ck_assert_int_eq(symptom->last_sp, 50);
    ck_assert_double_eq_tol(pl->speed, healthy * 0.5, 0.0001);

    disease->stats.ac = 50;
    OBJECT_METHODS(DISEASE)->process_func(disease);
    ck_assert_int_eq(symptom->last_sp, 33);
    ck_assert_double_eq_tol(pl->speed, healthy * 0.33, 0.0001);

    for (int i = 0; i < 20; i++) {
        OBJECT_METHODS(DISEASE)->process_func(disease);
    }
    ck_assert_int_eq(symptom->last_sp, 10);
    ck_assert(pl->speed > 0.0);
}
END_TEST

START_TEST(test_worsening_disease_never_turns_into_a_bonus) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);

    /* The one disease in the game that gets worse. */
    object *disease = object_insert_into(arch_get("leprosy"), pl, 0);
    ck_assert_int_gt(disease->stats.ac, 0);
    disease->last_eat = -1;
    OBJECT_METHODS(DISEASE)->process_func(disease);
    object *symptom = NULL;
    FOR_INV_PREPARE(pl, tmp) {
        if (tmp->type == SYMPTOM) {
            symptom = tmp;
        }
    }
    FOR_INV_FINISH();
    ck_assert_ptr_nonnull(symptom);
    symptom->stats.Str = -1;

    int strength = -1, food = 0;
    for (int i = 0; i < 100; i++) {
        OBJECT_METHODS(DISEASE)->process_func(disease);
        ck_assert_int_le(symptom->stats.Str, strength);
        ck_assert_int_le(symptom->stats.food, food);
        strength = symptom->stats.Str;
        food = symptom->stats.food;
        if (i == 0) {
            symptom->stats.Str = strength = -20;
        }
    }
    ck_assert_int_eq(strength, -127);
}
END_TEST

START_TEST(test_harmless_disease_does_not_hide_a_slowdown) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    living_update(pl);
    double healthy = pl->speed;

    object *diseases[] = {
        insert_disease(pl, "warts", 0, 0),
        insert_disease(pl, "flu", 50, 0),
        insert_disease(pl, "tapeworms", 0, 0),
    };
    for (size_t i = 0; i < arraysize(diseases) * 2; i++) {
        OBJECT_METHODS(DISEASE)->process_func(diseases[i % arraysize(diseases)]);
    }
    ck_assert_double_eq_tol(pl->speed, healthy * 0.5, 0.0001);
}
END_TEST

START_TEST(test_only_a_player_casting_the_cure_earns_experience) {
    mapstruct *map;
    object *pl;
    check_setup_env_pl(&map, &pl);
    object *skill = CONTR(pl)->skill_ptr[SK_WIZARDRY_SPELLS];
    ck_assert_ptr_nonnull(skill);
    skill->level = 5;
    skill->stats.exp = (int64_t)level_exp(5, 1.0);
    int64_t before = skill->stats.exp;

    /* Dying or a priest cures without a caster, a potion with itself. */
    insert_disease(pl, "warts", 0, 0);
    ck_assert(disease_cure(pl, NULL));
    ck_assert_int_eq(skill->stats.exp, before);

    object *potion = arch_get("potion_generic");
    potion->level = 100;
    insert_disease(pl, "warts", 0, 0);
    ck_assert(disease_cure(pl, potion));
    ck_assert_int_eq(skill->stats.exp, before);
    object_destroy(potion);

    object *disease = insert_disease(pl, "warts", 0, 0);
    int64_t reward = calc_skill_exp(pl, disease, skill->level);
    ck_assert_int_gt(reward, 0);
    /* The disease can resist a caster of a lower level. */
    while (!disease_cure(pl, pl)) {
        ck_assert_int_eq(skill->stats.exp, before);
    }
    ck_assert_int_eq(skill->stats.exp, before + reward);

    /* A disease far below the caster's skill is worth nothing. */
    skill->level = 60;
    skill->stats.exp = before = (int64_t)level_exp(60, 1.0);
    insert_disease(pl, "warts", 0, 0);
    while (!disease_cure(pl, pl)) {
    }
    ck_assert_int_eq(skill->stats.exp, before);
}
END_TEST

static Suite *suite(void) {
    Suite *s = suite_create("disease");
    TCase *tc_core = tcase_create("Core");

    tcase_add_unchecked_fixture(tc_core, check_setup, check_teardown);
    tcase_add_checked_fixture(tc_core, check_test_setup, check_test_teardown);
    suite_add_tcase(s, tc_core);
    tcase_add_test(tc_core, test_worsening_disease_slows_more_and_more);
    tcase_add_test(tc_core, test_worsening_disease_never_turns_into_a_bonus);
    tcase_add_test(tc_core, test_harmless_disease_does_not_hide_a_slowdown);
    tcase_add_test(tc_core, test_only_a_player_casting_the_cure_earns_experience);

    return s;
}

void check_types_disease(void) {
    check_run_suite(suite(), __FILE__);
}
